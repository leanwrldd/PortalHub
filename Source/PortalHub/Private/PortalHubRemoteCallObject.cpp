#include "PortalHubRemoteCallObject.h"

#include "Algo/Count.h"
#include "Buildables/FGBuildablePortal.h"
#include "Buildables/FGBuildablePortalSatellite.h"
#include "FGCharacterPlayer.h"
#include "FGHUD.h"
#include "FGPlayerController.h"
#include "HAL/PlatformTime.h"
#include "Net/UnrealNetwork.h"
#include "PortalHub.h"
#include "PortalHubPickerWidget.h"

#define LOCTEXT_NAMESPACE "PortalHub"

namespace
{
	/** A picker left open longer than this no longer blocks the portal. */
	constexpr double PickTimeoutSeconds = 120.0;
	/**
	 * After the picker is dismissed, teleport attempts closer together than this count as the player still standing
	 * in the portal (in case the portal retries every frame while overlapped), not as walking in again.
	 */
	constexpr double ReentryGapSeconds = 1.0;
	/** The player must still be this close to the main (cm) when the answer arrives. */
	constexpr double MaxAnswerDistance = 3000.0;
}

void UPortalHubRemoteCallObject::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(UPortalHubRemoteCallObject, mDummy);
}

UPortalHubRemoteCallObject* UPortalHubRemoteCallObject::Get(APlayerController* pc)
{
	AFGPlayerController* fgpc = Cast<AFGPlayerController>(pc);
	return fgpc ? fgpc->GetRemoteCallObjectOfClass<UPortalHubRemoteCallObject>() : nullptr;
}

bool UPortalHubRemoteCallObject::InterceptTeleport(AFGCharacterPlayer* player, AFGBuildablePortalBase* source)
{
	if (player == nullptr || !player->HasAuthority())
		return false;

	AFGBuildablePortal* main = Cast<AFGBuildablePortal>(source);
	if (main == nullptr)
		return false;

	TArray<AFGBuildablePortalSatellite*> satellites;
	FPortalHubModule::GetLinkedSatellites(main, satellites);
	const int32 open = Algo::CountIf(satellites, [](const AFGBuildablePortalSatellite* s) { return s->IsPortalTraversable(); });
	if (open < 2)
		return false; // one place to go: vanilla's exit

	UPortalHubRemoteCallObject* rco = Get(Cast<APlayerController>(player->GetController()));
	if (rco == nullptr)
	{
		UE_LOG(LogPortalHub, Warning, TEXT("Picker: %s has no remote call object, using the main's exit"), *player->GetName());
		return false;
	}
	return rco->OnEnteredMain(main, MoveTemp(satellites));
}

bool UPortalHubRemoteCallObject::OnEnteredMain(AFGBuildablePortal* main, TArray<AFGBuildablePortalSatellite*>&& satellites)
{
	const double now = FPlatformTime::Seconds();
	if (mPickMain.Get() == main)
	{
		if (mPickState == EPortalHubPickState::Picking && now - mPickOpenedAt < PickTimeoutSeconds)
		{
			mLastAttemptAt = now;
			return true;
		}
		if (mPickState == EPortalHubPickState::Dismissed && now - mLastAttemptAt < ReentryGapSeconds)
		{
			mLastAttemptAt = now;
			return true;
		}
	}

	satellites.Sort([](const AFGBuildablePortalSatellite& a, const AFGBuildablePortalSatellite& b)
	{
		return a.GetPortalName().CompareToCaseIgnored(b.GetPortalName()) < 0;
	});

	const AFGBuildablePortalBase* exit = main->GetLinkedPortal();
	TArray<FPortalHubDestination> destinations;
	mPickOptions.Reset();
	for (int32 i = 0; i < satellites.Num(); ++i)
	{
		AFGBuildablePortalSatellite* satellite = satellites[i];
		FPortalHubDestination& row = destinations.AddDefaulted_GetRef();
		row.Name = satellite->GetPortalName();
		if (row.Name.IsEmptyOrWhitespace())
			row.Name = FText::Format(LOCTEXT("UnnamedSatellite", "Satellite Portal {0}"), FText::AsNumber(i + 1));
		row.DistanceKm = FVector::Dist(main->GetActorLocation(), satellite->GetActorLocation()) / 100000.0;
		row.bAvailable = satellite->IsPortalTraversable();
		row.bCurrentExit = satellite == exit;
		mPickOptions.Add(satellite);
	}

	mPickMain = main;
	mPickState = EPortalHubPickState::Picking;
	mPickOpenedAt = now;
	mLastAttemptAt = now;

	UE_LOG(LogPortalHub, Log, TEXT("Picker: %s entered %s, offering %d satellite(s)"),
		*GetNameSafe(GetOwnerPlayerCharacter()), *main->GetName(), destinations.Num());
	Client_OpenPicker(main, destinations);
	return true;
}

void UPortalHubRemoteCallObject::Client_OpenPicker_Implementation(AFGBuildablePortal* main, const TArray<FPortalHubDestination>& destinations)
{
	AFGPlayerController* pc = GetOwnerPlayerController();
	AFGHUD* hud = pc ? pc->GetHUD<AFGHUD>() : nullptr;
	if (hud == nullptr)
	{
		UE_LOG(LogPortalHub, Warning, TEXT("Picker: no HUD to open it on"));
		Server_CancelPicker();
		return;
	}

	// The main may not be replicated to this client; the widget only needs some interact object.
	UPortalHubPickerWidget::SetPendingDestinations(destinations);
	hud->OpenInteractUI(UPortalHubPickerWidget::StaticClass(), main != nullptr ? static_cast<UObject*>(main) : pc);
}

void UPortalHubRemoteCallObject::Server_ChooseDestination_Implementation(int32 index)
{
	if (mPickState != EPortalHubPickState::Picking)
		return;
	mPickState = EPortalHubPickState::None;

	AFGBuildablePortal* main = mPickMain.Get();
	AFGBuildablePortalSatellite* satellite = mPickOptions.IsValidIndex(index) ? mPickOptions[index].Get() : nullptr;
	AFGCharacterPlayer* player = GetOwnerPlayerCharacter();
	if (main == nullptr || satellite == nullptr || player == nullptr)
	{
		UE_LOG(LogPortalHub, Log, TEXT("Picker: answer %d refused, portal or player gone"), index);
		return;
	}
	if (satellite->GetLinkedPortal() != main || !satellite->IsPortalTraversable() || !main->IsPortalTraversable())
	{
		UE_LOG(LogPortalHub, Log, TEXT("Picker: %s is no longer open from %s"), *satellite->GetName(), *main->GetName());
		return;
	}
	if (FVector::Dist(player->GetActorLocation(), main->GetActorLocation()) > MaxAnswerDistance)
	{
		UE_LOG(LogPortalHub, Log, TEXT("Picker: %s walked away from %s before choosing"), *player->GetName(), *main->GetName());
		return;
	}

	UE_LOG(LogPortalHub, Log, TEXT("Picker: %s goes %s -> %s"), *player->GetName(), *main->GetName(), *satellite->GetName());
	FPortalHubModule::TeleportPlayer(player, main, satellite);
}

void UPortalHubRemoteCallObject::Server_CancelPicker_Implementation()
{
	if (mPickState != EPortalHubPickState::Picking)
		return;
	mPickState = EPortalHubPickState::Dismissed;
	mLastAttemptAt = FPlatformTime::Seconds();
	UE_LOG(LogPortalHub, Log, TEXT("Picker: dismissed by %s"), *GetNameSafe(GetOwnerPlayerCharacter()));
}

#undef LOCTEXT_NAMESPACE
