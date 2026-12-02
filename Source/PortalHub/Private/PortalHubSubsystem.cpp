#include "PortalHubSubsystem.h"

#include "Engine/World.h"
#include "PortalHub.h"

namespace
{
	/** Seconds between syncs. Opening a satellite this long after its main is not noticeable. */
	constexpr float SyncInterval = 0.25f;
}

void UPortalHubSubsystem::Tick(float deltaTime)
{
	Super::Tick(deltaTime);

	UWorld* world = GetWorld();
	if (world == nullptr || world->GetNetMode() == NM_Client)
		return;

	mTimeUntilSync -= deltaTime;
	if (mTimeUntilSync > 0.0f)
		return;

	mTimeUntilSync = SyncInterval;
	FPortalHubModule::SyncWorld(world);
}

TStatId UPortalHubSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UPortalHubSubsystem, STATGROUP_Tickables);
}

bool UPortalHubSubsystem::DoesSupportWorldType(const EWorldType::Type worldType) const
{
	return worldType == EWorldType::Game || worldType == EWorldType::PIE;
}
