#pragma once

#include "CoreMinimal.h"
#include "Configuration/ModConfiguration.h"
#include "PortalHubConfiguration.generated.h"

/** The mod's settings, built in C++ (no Blueprint asset). */
UCLASS()
class PORTALHUB_API UPortalHubConfiguration : public UModConfiguration
{
	GENERATED_BODY()
public:
	UPortalHubConfiguration();

	/** Key of the travel time setting, a percent of the vanilla trip time. */
	static const TCHAR* TravelTimePercentKey;
	static constexpr float DefaultTravelTimePercent = 25.0f;
};
