#include "PortalHubGameInstanceModule.h"

#include "Configuration/ConfigManager.h"
#include "Configuration/Properties/ConfigPropertyFloat.h"
#include "Configuration/Properties/ConfigPropertySection.h"
#include "Engine/GameInstance.h"
#include "PortalHub.h"
#include "PortalHubConfiguration.h"
#include "PortalHubRemoteCallObject.h"

namespace
{
	UConfigProperty* FindTravelTimeProperty(UGameInstance* gameInstance)
	{
		UConfigManager* configManager = gameInstance != nullptr ? gameInstance->GetSubsystem<UConfigManager>() : nullptr;
		if (configManager == nullptr)
			return nullptr;

		FConfigId configId;
		configId.ModReference = TEXT("PortalHub");
		UConfigPropertySection* root = configManager->GetConfigurationRootSection(configId);
		return root != nullptr ? root->SectionProperties.FindRef(UPortalHubConfiguration::TravelTimePercentKey) : nullptr;
	}
}

UPortalHubGameInstanceModule::UPortalHubGameInstanceModule()
{
	// Without this SML never instantiates a native module, and silently so.
	bRootModule = true;
	RemoteCallObjects.Add(UPortalHubRemoteCallObject::StaticClass());
	ModConfigurations.Add(UPortalHubConfiguration::StaticClass());
}

void UPortalHubGameInstanceModule::DispatchLifecycleEvent(ELifecyclePhase phase)
{
	Super::DispatchLifecycleEvent(phase);
	UE_LOG(LogPortalHub, Log, TEXT("Game instance module: phase %d, %d remote call object(s)"),
		static_cast<int32>(phase), RemoteCallObjects.Num());

	if (phase == ELifecyclePhase::POST_INITIALIZATION)
	{
		if (UConfigProperty* property = FindTravelTimeProperty(GetGameInstance()))
			property->OnPropertyValueChanged.AddDynamic(this, &UPortalHubGameInstanceModule::ReadSettings);
		else
			UE_LOG(LogPortalHub, Warning, TEXT("Travel time setting not found; trips use %.0f%% of vanilla"), UPortalHubConfiguration::DefaultTravelTimePercent);
		ReadSettings();
	}
}

void UPortalHubGameInstanceModule::ReadSettings()
{
	float percent = UPortalHubConfiguration::DefaultTravelTimePercent;
	if (const UConfigPropertyFloat* property = Cast<UConfigPropertyFloat>(FindTravelTimeProperty(GetGameInstance())))
		percent = property->Value;

	FPortalHubModule::TravelTimeScale = FMath::Clamp(percent, 1.0f, 100.0f) / 100.0f;
	UE_LOG(LogPortalHub, Log, TEXT("Portal travel time: %.0f%% of vanilla"), FPortalHubModule::TravelTimeScale * 100.0f);
}
