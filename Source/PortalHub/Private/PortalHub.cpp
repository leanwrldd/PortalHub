#include "PortalHub.h"

#include "Buildables/FGBuildablePortal.h"
#include "Buildables/FGBuildablePortalBase.h"
#include "Buildables/FGBuildablePortalSatellite.h"
#include "EngineUtils.h"
#include "HAL/PlatformTime.h"
#include "Patching/NativeHookManager.h"

DEFINE_LOG_CATEGORY(LogPortalHub)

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
//    check that the link is mutual.

namespace
{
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
