#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "PortalHubSubsystem.generated.h"

/**
 * Runs FPortalHubModule::SyncWorld a few times a second on the server. UE creates one per game
 * world on its own, so nothing has to register it.
 */
UCLASS()
class PORTALHUB_API UPortalHubSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	virtual void Tick(float deltaTime) override;
	virtual TStatId GetStatId() const override;

protected:
	virtual bool DoesSupportWorldType(const EWorldType::Type worldType) const override;

private:
	float mTimeUntilSync = 0.0f;
};
