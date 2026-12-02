#pragma once

#include "CoreMinimal.h"
#include "Module/GameInstanceModule.h"
#include "PortalHubGameInstanceModule.generated.h"

/**
 * Root game instance module. Registers the destination picker's remote call object, so SML gives every player
 * controller one (RCOs must be registered before the game mode starts, which a world module is too late for), and
 * the mod's settings, which it copies into FPortalHubModule whenever they change.
 */
UCLASS()
class PORTALHUB_API UPortalHubGameInstanceModule : public UGameInstanceModule
{
	GENERATED_BODY()

public:
	UPortalHubGameInstanceModule();

	virtual void DispatchLifecycleEvent(ELifecyclePhase phase) override;

private:
	UFUNCTION()
	void ReadSettings();
};
