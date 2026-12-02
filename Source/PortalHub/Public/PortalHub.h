#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"

DECLARE_LOG_CATEGORY_EXTERN(LogPortalHub, Log, All)

class AFGBuildablePortal;
class AFGBuildablePortalBase;
class AFGBuildablePortalSatellite;
struct FFGPortalLinkCandidate;

/**
 * Lets one Main Portal link to many Satellite Portals, and removes the Singularity Cell cost.
 *
 * Vanilla keeps exactly one partner per portal in mLinkedPortal, and every link is mutual. This
 * mod keeps that pair intact for the main and its "active" satellite, so all vanilla logic
 * (heat-up, power, teleport out of the main) keeps working on it unchanged. Extra satellites
 * point at the main without the main pointing back. Walking into one of them teleports to the
 * main, because the teleport destination is the source's mLinkedPortal. UPortalHubSubsystem
 * opens and closes them together with the main.
 */
class FPortalHubModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;

	/** Server only. Repairs links and mirrors the main's open state onto its extra satellites. */
	static void SyncWorld(UWorld* world);

private:
	static void HookFuel();
	static void HookLinking();

	/** Returns true when it handled the link itself and vanilla must not run. */
	static bool HandleMakeLink(AFGBuildablePortalBase* self, AFGBuildablePortalBase* other);
	/** Returns true when it handled the disconnect itself and vanilla must not run. */
	static bool HandleDisconnect(AFGBuildablePortalBase* self);
	/** Satellites may pick a main that already has a satellite. */
	static void FixCandidates(const AFGBuildablePortalBase* self, TArray<FFGPortalLinkCandidate>& candidates);
	/** Keeps the old satellite when the menu unlinks and relinks in one go to switch exits. */
	static void ReattachRecentlyDropped(AFGBuildablePortal* main);

	/** Valid satellites whose mLinkedPortal is the main, powered ones first. */
	static void GetSatellites(AFGBuildablePortal* main, TArray<AFGBuildablePortalSatellite*>& out, const AFGBuildablePortalBase* except);
	static void AttachSecondary(AFGBuildablePortal* main, AFGBuildablePortalSatellite* satellite);
	static void MakeActive(AFGBuildablePortal* main, AFGBuildablePortalSatellite* satellite);
	static void DetachSatellite(AFGBuildablePortalSatellite* satellite);
	static void ClearMainLink(AFGBuildablePortal* main);
	static void SetLink(AFGBuildablePortalBase* portal, AFGBuildablePortalBase* target);
	static void SetTraversable(AFGBuildablePortalBase* portal, bool traversable);
	/** mLinkedPortal, or null when it is unset or points at a destroyed portal. */
	static AFGBuildablePortalBase* LinkOf(const AFGBuildablePortalBase* portal);
};
