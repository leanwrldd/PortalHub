#include "PortalHub.h"

#include "Buildables/FGBuildablePortal.h"
#include "Buildables/FGBuildablePortalBase.h"
#include "Buildables/FGBuildablePortalSatellite.h"
#include "Curves/CurveFloat.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "UObject/StrongObjectPtr.h"
#include "HAL/PlatformTime.h"
#include "Patching/NativeHookManager.h"
#include "PortalHubRemoteCallObject.h"
#include "Settings/FGUserSetting.h"
#include "Settings/FGUserSettingLibrary.h"
#include "UI/FGInteractWidget.h"
#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#else
#include <dlfcn.h>
#endif

DEFINE_LOG_CATEGORY(LogPortalHub)

float FPortalHubModule::TravelTimeScale = 0.25f;

// How vanilla 1.2 portals work, read from the shipping game's disassembly (CL 520140-era DLL; the
// SML project's FactoryGame .cpp files are empty stubs):
//
//  - Every portal holds one partner in mLinkedPortal. MakeLinkToPortal (authority only) refuses
//    unless both sides are unlinked and CanLinkToPortal says Available, then sets both pointers
//    and calls OnRep_LinkedPortal and OnMadeLinkToPortal on both. DisconnectLinkedPortal resets
//    both sides' traversable flag if set, clears both pointers and calls OnRep_LinkedPortal and
//    OnLinkedPortalDisconnected on both. Dismantle_Implementation calls DisconnectLinkedPortal.
//  - CanLinkToPortal: a main accepts only satellites and a satellite only mains. A candidate
//    whose mLinkedPortal is someone else is AlreadyLinked, before the HasNoPower check.
//  - The main burns fuel through Factory_StartProductionCycle -> Factory_TryConsumeFuel, which
//    removes one item, or returns AFGGameState's cheat flag (+0x792) when the slot is empty.
//    CanProduce also needs mCurrentProductionCycleTime != 0 or mCachedHasEnoughFuelForProduce
//    (set by Factory_UpdateCachedHasFuelForProduction), and the linked portal's cached HasPower.
//  - Heat-up progresses in Factory_TickProducing independent of fuel. On completion,
//    HeatUpCycleCompleted_MainThread calls MakePortalTraversable when the link is powered, which
//    sets mIsPortalTraversable on both sides through SetPortalTraversableInternal.
//    StopProducing_MainThread calls ResetPortalTraversable, which clears both sides.
//  - A satellite only reads its own mLinkedPortal: CanProduce and Factory_TickProducing follow
//    the main's cached IsProducing and heat-up state. So a satellite pointing at a main that does
//    not point back still powers up with it; it just needs its traversable flag mirrored.
//  - AFGCharacterPlayer::StartPortal takes source and destination from its caller and does not
//    check that the link is mutual. Its only caller in the DLL is its Blueprint exec thunk, so the
//    portal Blueprint's "player walked in" path is the only way a trip starts.

namespace
{
	// StartPortal is protected and AFGCharacterPlayer is final, so neither SUBSCRIBE_METHOD nor the
	// subclass trick can name it, and an AccessTransformers friend on FGCharacterPlayer.h would
	// recompile much of FactoryGame. Hook its exported address instead (the HypertubeAnywhere
	// pattern). A member function on x64 is a plain function taking `this` first.
	using FStartPortalFn = void (*)(AFGCharacterPlayer*, AFGBuildablePortalBase*, AFGBuildablePortalBase*);

	/** The unhooked StartPortal; set once the hook is installed. */
	FStartPortalFn GOriginalStartPortal = nullptr;

	/** StartPortal refuses a trip for this long after the player last came out of a portal (1.0 in the DLL). */
	constexpr double ExitCooldownSeconds = 1.0;

	/**
	 * StartPortal's own first checks (disassembly, 1.2): it returns at once while a trip is under way
	 * (mPortalData.Valid, +0x16f0), within a second of the last exit (World->TimeSeconds -
	 * mPortalData.PortalExitWorldTime, +0x17c4) or when the player is not alive and well. Coming out of a main
	 * leaves the player in its trigger box, and the Blueprint calls StartPortal again; the picker must not open
	 * then, nor in the middle of a trip, where opening a UI breaks the arrival and can leave the player stuck.
	 */
	bool VanillaWouldStartTrip(const AFGCharacterPlayer* player)
	{
		if (player == nullptr || player->IsInPortal() || !player->IsAliveAndWell())
			return false;
		const UWorld* world = player->GetWorld();
		return world == nullptr || world->GetTimeSeconds() - player->GetPortalData().PortalExitWorldTime >= ExitCooldownSeconds;
	}

	void StartPortalHook(AFGCharacterPlayer* player, AFGBuildablePortalBase* source, AFGBuildablePortalBase* destination)
	{
		// Vanilla refuses these itself; let it, without the picker or the travel time swap getting involved.
		if (!VanillaWouldStartTrip(player))
		{
			GOriginalStartPortal(player, source, destination);
			return;
		}
		if (UPortalHubRemoteCallObject::InterceptTeleport(player, source))
			return;
		FPortalHubModule::StartTrip(player, source, destination);
	}

	struct FScaledCurve
	{
		float Scale = 1.0f;
		TStrongObjectPtr<UCurveFloat> Curve;
	};

	/** Scaled copies of the portals' travel time curves (all portals share one asset in vanilla). */
	TMap<TWeakObjectPtr<UCurveFloat>, FScaledCurve> GScaledCurves;

	/** A transient copy of `original` with every value multiplied by `scale`, made once per curve and scale. */
	UCurveFloat* GetScaledCurve(UCurveFloat* original, float scale)
	{
		FScaledCurve& entry = GScaledCurves.FindOrAdd(original);
		if (entry.Curve.IsValid() && entry.Scale == scale)
			return entry.Curve.Get();

		UCurveFloat* scaled = DuplicateObject<UCurveFloat>(original, GetTransientPackage());
		for (FRichCurveKey& key : scaled->FloatCurve.Keys)
		{
			key.Value *= scale;
			key.ArriveTangent *= scale;
			key.LeaveTangent *= scale;
		}
		if (scaled->FloatCurve.DefaultValue != MAX_flt)
			scaled->FloatCurve.DefaultValue *= scale;

		entry.Scale = scale;
		entry.Curve.Reset(scaled);
		UE_LOG(LogPortalHub, Log, TEXT("Travel time curve %s at %.0f%%: 1 km %.2fs -> %.2fs, 5 km %.2fs -> %.2fs"),
			*original->GetName(), scale * 100.0f, original->GetFloatValue(1.0f), scaled->GetFloatValue(1.0f),
			original->GetFloatValue(5.0f), scaled->GetFloatValue(5.0f));
		return scaled;
	}

	/** StartPortal in whichever module holds AFGCharacterPlayer's vtable (Steam, EGS or server build). */
	void* FindStartPortal()
	{
		const void* vtable = *reinterpret_cast<void* const*>(GetDefault<AFGCharacterPlayer>());
#if PLATFORM_WINDOWS
		HMODULE gameModule = nullptr;
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			static_cast<LPCWSTR>(vtable), &gameModule))
		{
			return nullptr;
		}
		return reinterpret_cast<void*>(GetProcAddress(gameModule, "?StartPortal@AFGCharacterPlayer@@IEAAXPEAVAFGBuildablePortalBase@@0@Z"));
#else
		Dl_info info;
		void* gameModule = dladdr(vtable, &info) != 0 ? dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD) : nullptr;
		return gameModule != nullptr ? dlsym(gameModule, "_ZN18AFGCharacterPlayer11StartPortalEP22AFGBuildablePortalBaseS1_") : nullptr;
#endif
	}

	/** The menu's unlink-then-link must land within this many seconds to count as a switch. */
	constexpr double SwitchWindowSeconds = 0.5;

	struct FDroppedSatellite
	{
		TWeakObjectPtr<AFGBuildablePortalSatellite> Satellite;
		double Time = 0.0;
	};

	TMap<TWeakObjectPtr<AFGBuildablePortal>, FDroppedSatellite> GDroppedSatellites;

	FString NameOf(const AActor* actor)
	{
		return actor != nullptr ? actor->GetName() : TEXT("none");
	}
}

void FPortalHubModule::StartupModule()
{
	// In editor builds FactoryGame's functions are link stubs too short to patch, and a failed
	// hook is fatal: it kills the editor and Alpakit's cook step.
#if !WITH_EDITOR
	HookFuel();
	HookLinking();
	HookTeleport();
	UE_LOG(LogPortalHub, Log, TEXT("Hooks registered."));
#endif
}

void FPortalHubModule::HookFuel()
{
	// Non-virtual. Called from Factory_StartProductionCycle on the factory worker thread; it only
	// reports success here, so it touches nothing shared.
	SUBSCRIBE_METHOD(AFGBuildablePortal::Factory_TryConsumeFuel,
		[](auto& scope, AFGBuildablePortal* portal)
		{
			scope.Override(true);
		});

	// CanProduce reads this before the first production cycle starts, so an empty slot would
	// otherwise keep the portal from ever starting. SyncWorld also sets it, for portals that
	// never reach this function.
	SUBSCRIBE_METHOD_AFTER(AFGBuildablePortal::Factory_UpdateCachedHasFuelForProduction,
		[](AFGBuildablePortal* portal)
		{
			portal->mCachedHasEnoughFuelForProduce = true;
		});

	// The portal menu (BPW_Portal, read from the game's cooked asset) shows its "no fuel" warning when
	// GetFuelInventory()->IsEmpty() and the US_NoFuelCost user setting is off. With the setting on it
	// shows NoFuelCheatLabel ('"No Fuel" Setting Active') instead, which is what this mod does for
	// portals. The Blueprint call passes the widget as worldContext, so answer "on" for that one
	// caller only; gameplay reads AFGGameState::mCheatNoFuel directly and never comes through here.
	// Runs on clients too, where the menu is drawn.
	SUBSCRIBE_METHOD(UFGUserSettingLibrary::GetBoolValue,
		[](auto& scope, TScriptInterface<IFGOptionInterface> optionInterface, UFGUserSetting* setting, bool& out_displayValue, UObject* worldContext)
		{
			if (IsMainPortalMenuAskingForNoFuel(setting, worldContext))
			{
				out_displayValue = true;
				scope.Override(true);
			}
		});
}

bool FPortalHubModule::IsMainPortalMenuAskingForNoFuel(const UFGUserSetting* setting, const UObject* worldContext)
{
	if (setting == nullptr || worldContext == nullptr || setting->StrId != GAME_RULE_NO_FUEL_COST)
		return false;

	const UFGInteractWidget* widget = Cast<UFGInteractWidget>(worldContext);
	if (widget == nullptr || !widget->GetClass()->GetName().StartsWith(TEXT("BPW_Portal")))
		return false;

	// Satellites share the menu but burn no fuel; leave theirs as vanilla.
	return Cast<AFGBuildablePortal>(widget->mInteractObject.Get()) != nullptr;
}

void FPortalHubModule::HookLinking()
{
	// All three are non-virtual, and their Blueprint exec thunks call them rather than inlining
	// them, so the portal menu's calls land here.
	SUBSCRIBE_METHOD(AFGBuildablePortalBase::MakeLinkToPortal,
		[](auto& scope, AFGBuildablePortalBase* self, AFGBuildablePortalBase* other)
		{
			if (HandleMakeLink(self, other))
				scope.Cancel();
			else
				scope(self, other);

			if (AFGBuildablePortal* main = Cast<AFGBuildablePortal>(self); main != nullptr && main->HasAuthority())
				ReattachRecentlyDropped(main);
		});

	SUBSCRIBE_METHOD(AFGBuildablePortalBase::DisconnectLinkedPortal,
		[](auto& scope, AFGBuildablePortalBase* self)
		{
			if (HandleDisconnect(self))
				scope.Cancel();
		});

	// Runs on clients too, where the menu is drawn.
	SUBSCRIBE_METHOD_AFTER(AFGBuildablePortalBase::PopulatePortalLinkCandidates,
		[](const AFGBuildablePortalBase* self, TArray<FFGPortalLinkCandidate>& candidates)
		{
			FixCandidates(self, candidates);
		});
}

void FPortalHubModule::HookTeleport()
{
	void* target = FindStartPortal();
	if (target == nullptr)
	{
		UE_LOG(LogPortalHub, Error, TEXT("AFGCharacterPlayer::StartPortal not found; no destination picker, mains use their default exit"));
		return;
	}

	FNativeHookManagerInternal::RegisterHookFunction(TEXT("AFGCharacterPlayer::StartPortal"),
		target, nullptr, 0, reinterpret_cast<void*>(&StartPortalHook), reinterpret_cast<void**>(&GOriginalStartPortal));
	UE_LOG(LogPortalHub, Log, TEXT("Hooked AFGCharacterPlayer::StartPortal at %p"), target);
}

void FPortalHubModule::StartTrip(AFGCharacterPlayer* player, AFGBuildablePortalBase* source, AFGBuildablePortalBase* destination)
{
	// StartPortal reads the SOURCE portal's mPortalTravelTimeOverDistance at the trip distance (km) for the
	// minimum trip time, caps it at mMaxPortalTravelTime (left alone: the cap gives the destination time to
	// stream in) and multicasts the result. Only the server computes it, so swapping in a scaled curve for the
	// length of the call reaches every client.
	UCurveFloat* original = source != nullptr ? source->mPortalTravelTimeOverDistance.Get() : nullptr;
	UCurveFloat* scaled = original != nullptr && TravelTimeScale < 0.999f ? GetScaledCurve(original, TravelTimeScale) : nullptr;
	if (scaled != nullptr)
		source->mPortalTravelTimeOverDistance = scaled;

	GOriginalStartPortal(player, source, destination);

	if (scaled != nullptr)
		source->mPortalTravelTimeOverDistance = original;
}

void FPortalHubModule::TeleportPlayer(AFGCharacterPlayer* player, AFGBuildablePortal* main, AFGBuildablePortalSatellite* satellite)
{
	if (GOriginalStartPortal != nullptr)
	{
		StartTrip(player, main, satellite);
		return;
	}

	// No hook installed (the picker can't have opened then, but stay safe): the UFUNCTION by reflection.
	struct FStartPortalParams
	{
		AFGBuildablePortalBase* SourcePortal;
		AFGBuildablePortalBase* DestPortal;
	} params{main, satellite};
	if (UFunction* fn = player->FindFunction(TEXT("StartPortal")); fn != nullptr && fn->ParmsSize == sizeof(params))
		player->ProcessEvent(fn, &params);
}

void FPortalHubModule::GetLinkedSatellites(AFGBuildablePortal* main, TArray<AFGBuildablePortalSatellite*>& out)
{
	GetSatellites(main, out, nullptr);
}

bool FPortalHubModule::HandleMakeLink(AFGBuildablePortalBase* self, AFGBuildablePortalBase* other)
{
	if (self == nullptr || other == nullptr || self == other || !self->HasAuthority())
		return false;

	AFGBuildablePortal* main = Cast<AFGBuildablePortal>(self);
	AFGBuildablePortalSatellite* satellite = Cast<AFGBuildablePortalSatellite>(other);
	if (main == nullptr)
	{
		main = Cast<AFGBuildablePortal>(other);
		satellite = Cast<AFGBuildablePortalSatellite>(self);
	}
	if (main == nullptr || satellite == nullptr)
		return false; // main-main or satellite-satellite: vanilla refuses

	if (AFGBuildablePortalBase* satelliteLink = LinkOf(satellite); satelliteLink != nullptr && satelliteLink != main)
	{
		// A satellite belongs to one main. Moving it is fine from its own menu; from another
		// main's menu it shows as Already Linked, so leave that to vanilla, which refuses.
		if (self != satellite)
			return false;
		satellite->DisconnectLinkedPortal();
	}

	const bool mainLinked = LinkOf(main) != nullptr;
	const bool satelliteLinked = LinkOf(satellite) == main;
	if (!mainLinked && !satelliteLinked)
	{
		UE_LOG(LogPortalHub, Log, TEXT("Link %s <-> %s: plain pair, vanilla handles it"), *NameOf(main), *NameOf(satellite));
		return false;
	}

	if (!other->HasPower())
	{
		UE_LOG(LogPortalHub, Log, TEXT("Link %s -> %s refused: target has no power"), *NameOf(self), *NameOf(other));
		return true;
	}

	if (!satelliteLinked)
		AttachSecondary(main, satellite);
	if (self == main || !mainLinked)
		MakeActive(main, satellite);
	return true;
}

bool FPortalHubModule::HandleDisconnect(AFGBuildablePortalBase* self)
{
	if (self == nullptr || !self->HasAuthority())
		return false;

	AFGBuildablePortalBase* link = LinkOf(self);
	if (link == nullptr)
		return false;

	if (AFGBuildablePortalSatellite* satellite = Cast<AFGBuildablePortalSatellite>(self))
	{
		AFGBuildablePortal* main = Cast<AFGBuildablePortal>(link);
		if (main == nullptr)
			return false;

		if (LinkOf(main) != satellite)
		{
			UE_LOG(LogPortalHub, Log, TEXT("Unlink extra satellite %s from %s"), *NameOf(satellite), *NameOf(main));
			DetachSatellite(satellite);
			return true;
		}

		TArray<AFGBuildablePortalSatellite*> others;
		GetSatellites(main, others, satellite);
		if (others.IsEmpty())
		{
			UE_LOG(LogPortalHub, Log, TEXT("Unlink %s from %s: last satellite, vanilla handles it"), *NameOf(satellite), *NameOf(main));
			return false;
		}

		UE_LOG(LogPortalHub, Log, TEXT("Unlink active satellite %s from %s, %s becomes active"), *NameOf(satellite), *NameOf(main), *NameOf(others[0]));
		DetachSatellite(satellite);
		MakeActive(main, others[0]);
		return true;
	}

	if (AFGBuildablePortal* main = Cast<AFGBuildablePortal>(self))
	{
		AFGBuildablePortalSatellite* active = Cast<AFGBuildablePortalSatellite>(link);
		TArray<AFGBuildablePortalSatellite*> others;
		GetSatellites(main, others, link);

		if (!IsValid(main) || main->IsActorBeingDestroyed())
		{
			// Dismantled: vanilla unlinks the active satellite, the rest are ours.
			UE_LOG(LogPortalHub, Log, TEXT("Main %s going away, unlinking %d extra satellite(s)"), *NameOf(main), others.Num());
			for (AFGBuildablePortalSatellite* other : others)
				DetachSatellite(other);
			return false;
		}

		if (active != nullptr)
			GDroppedSatellites.Add(main, { active, FPlatformTime::Seconds() });

		if (others.IsEmpty() || active == nullptr)
		{
			UE_LOG(LogPortalHub, Log, TEXT("Unlink %s from %s: no other satellites, vanilla handles it"), *NameOf(link), *NameOf(main));
			return false;
		}

		UE_LOG(LogPortalHub, Log, TEXT("Main %s unlinks %s, %s becomes active"), *NameOf(main), *NameOf(active), *NameOf(others[0]));
		DetachSatellite(active);
		MakeActive(main, others[0]);
		return true;
	}

	return false;
}

void FPortalHubModule::ReattachRecentlyDropped(AFGBuildablePortal* main)
{
	FDroppedSatellite dropped;
	if (!GDroppedSatellites.RemoveAndCopyValue(main, dropped))
		return;

	AFGBuildablePortalSatellite* satellite = dropped.Satellite.Get();
	if (satellite == nullptr || FPlatformTime::Seconds() - dropped.Time > SwitchWindowSeconds)
		return;

	AFGBuildablePortalBase* active = LinkOf(main);
	if (active == nullptr || active == satellite || LinkOf(satellite) != nullptr)
		return;

	UE_LOG(LogPortalHub, Log, TEXT("Main %s switched exit to %s, keeping %s linked"), *NameOf(main), *NameOf(active), *NameOf(satellite));
	AttachSecondary(main, satellite);
}

void FPortalHubModule::FixCandidates(const AFGBuildablePortalBase* self, TArray<FFGPortalLinkCandidate>& candidates)
{
	if (!IsValid(self) || !self->IsA<AFGBuildablePortalSatellite>())
		return;

	for (FFGPortalLinkCandidate& candidate : candidates)
	{
		if (candidate.State != EFGPortalLinkCandidateState::AlreadyLinked)
			continue;

		const AFGBuildablePortal* main = Cast<AFGBuildablePortal>(candidate.Portal.Get());
		if (main == nullptr)
			continue;

		candidate.State = main->HasPower() ? EFGPortalLinkCandidateState::Available : EFGPortalLinkCandidateState::HasNoPower;
	}
}

void FPortalHubModule::SyncWorld(UWorld* world)
{
	for (TActorIterator<AFGBuildablePortalBase> it(world); it; ++it)
	{
		AFGBuildablePortalBase* portal = *it;
		if (!IsValid(portal) || portal->IsActorBeingDestroyed())
			continue;

		AFGBuildablePortalBase* raw = portal->mLinkedPortal.Get();
		const bool dangling = raw != nullptr && (!IsValid(raw) || raw->IsActorBeingDestroyed());

		if (AFGBuildablePortal* main = Cast<AFGBuildablePortal>(portal))
		{
			main->mCachedHasEnoughFuelForProduce = true;

			if (raw != nullptr && (dangling || LinkOf(raw) != main))
			{
				TArray<AFGBuildablePortalSatellite*> others;
				GetSatellites(main, others, raw);
				UE_LOG(LogPortalHub, Log, TEXT("Sync: main %s lost its active satellite %s, %s"), *NameOf(main), *NameOf(raw),
					others.IsEmpty() ? TEXT("no others left") : *FString::Printf(TEXT("%s becomes active"), *NameOf(others[0])));
				if (others.IsEmpty())
					ClearMainLink(main);
				else
					MakeActive(main, others[0]);
			}
		}
		else if (AFGBuildablePortalSatellite* satellite = Cast<AFGBuildablePortalSatellite>(portal))
		{
			if (dangling)
			{
				UE_LOG(LogPortalHub, Log, TEXT("Sync: satellite %s lost its main"), *NameOf(satellite));
				DetachSatellite(satellite);
				continue;
			}

			// "owner", not "main": the if above declares main for this else branch too (C4456).
			AFGBuildablePortal* owner = Cast<AFGBuildablePortal>(raw);
			if (owner == nullptr)
				continue;

			AFGBuildablePortalBase* active = LinkOf(owner);
			if (active == nullptr || LinkOf(active) != owner)
			{
				UE_LOG(LogPortalHub, Log, TEXT("Sync: main %s has no active satellite, %s becomes active"), *NameOf(owner), *NameOf(satellite));
				MakeActive(owner, satellite);
			}
			else if (active != satellite)
			{
				SetTraversable(satellite, owner->mIsPortalTraversable && satellite->HasPower());
			}
		}
	}
}

void FPortalHubModule::GetSatellites(AFGBuildablePortal* main, TArray<AFGBuildablePortalSatellite*>& out, const AFGBuildablePortalBase* except)
{
	out.Reset();
	for (TActorIterator<AFGBuildablePortalSatellite> it(main->GetWorld()); it; ++it)
	{
		AFGBuildablePortalSatellite* satellite = *it;
		if (IsValid(satellite) && satellite != except && !satellite->IsActorBeingDestroyed() && satellite->mLinkedPortal.Get() == main)
			out.Add(satellite);
	}

	// The main stops producing when its active satellite has no power, so prefer powered ones.
	out.StableSort([](const AFGBuildablePortalSatellite& a, const AFGBuildablePortalSatellite& b)
	{
		return a.HasPower() && !b.HasPower();
	});
}

void FPortalHubModule::AttachSecondary(AFGBuildablePortal* main, AFGBuildablePortalSatellite* satellite)
{
	UE_LOG(LogPortalHub, Log, TEXT("Attach %s to %s as an extra satellite"), *NameOf(satellite), *NameOf(main));
	SetLink(satellite, main);
	satellite->OnMadeLinkToPortal(main);
	SetTraversable(satellite, main->mIsPortalTraversable && satellite->HasPower());
}

void FPortalHubModule::MakeActive(AFGBuildablePortal* main, AFGBuildablePortalSatellite* satellite)
{
	if (LinkOf(satellite) != main)
	{
		SetLink(satellite, main);
		satellite->OnMadeLinkToPortal(main);
	}

	if (main->mLinkedPortal.Get() == satellite)
		return;

	UE_LOG(LogPortalHub, Log, TEXT("%s now exits at %s"), *NameOf(main), *NameOf(satellite));
	const bool mainWasLinked = LinkOf(main) != nullptr;
	SetLink(main, satellite);
	if (!mainWasLinked)
		main->OnMadeLinkToPortal(satellite);

	// Vanilla keeps the active pair's traversable flags equal; ResetPortalTraversable expects it.
	SetTraversable(satellite, main->mIsPortalTraversable);
}

void FPortalHubModule::DetachSatellite(AFGBuildablePortalSatellite* satellite)
{
	SetTraversable(satellite, false);
	SetLink(satellite, nullptr);
	satellite->OnLinkedPortalDisconnected();
}

void FPortalHubModule::ClearMainLink(AFGBuildablePortal* main)
{
	SetTraversable(main, false);
	SetLink(main, nullptr);
	main->OnLinkedPortalDisconnected();
}

void FPortalHubModule::SetLink(AFGBuildablePortalBase* portal, AFGBuildablePortalBase* target)
{
	if (portal->mLinkedPortal.Get() == target)
		return;

	// Not push-model replicated; vanilla also just writes it and forces a net update.
	portal->mLinkedPortal = target;
	portal->OnRep_LinkedPortal();
	portal->ForceNetUpdate();
}

void FPortalHubModule::SetTraversable(AFGBuildablePortalBase* portal, bool traversable)
{
	if (portal->mIsPortalTraversable == traversable)
		return;
	// SetPortalTraversableInternal ensures a link exists before opening.
	if (traversable && LinkOf(portal) == nullptr)
		return;

	// Sets the replicated flag, fires OnRep_PortalTraversable (the open/close visuals and
	// mOnPortalTraversableChanged) and forces a net update.
	portal->SetPortalTraversableInternal(traversable);
}

AFGBuildablePortalBase* FPortalHubModule::LinkOf(const AFGBuildablePortalBase* portal)
{
	AFGBuildablePortalBase* link = portal->mLinkedPortal.Get();
	return IsValid(link) && !link->IsActorBeingDestroyed() ? link : nullptr;
}

IMPLEMENT_MODULE(FPortalHubModule, PortalHub)
