#include "PortalHubConfiguration.h"

#include "Configuration/Properties/WidgetExtension/CP_Float.h"
#include "Configuration/Properties/WidgetExtension/CP_Section.h"

const TCHAR* UPortalHubConfiguration::TravelTimePercentKey = TEXT("TravelTimePercent");

UPortalHubConfiguration::UPortalHubConfiguration()
{
	ConfigId.ModReference = TEXT("PortalHub");
	DisplayName = INVTEXT("Portal Hub");

	// The settings menu only draws SML's Blueprint property classes; the native ones register and save but
	// show no fields. Fall back to the native class if the Blueprint one can't be loaded.
	static UClass* sectionClass = StaticLoadClass(UCP_Section::StaticClass(), nullptr,
		TEXT("/SML/Interface/UI/Menu/Mods/ConfigProperties/BP_ConfigPropertySection.BP_ConfigPropertySection_C"));
	static UClass* floatClass = StaticLoadClass(UCP_Float::StaticClass(), nullptr,
		TEXT("/SML/Interface/UI/Menu/Mods/ConfigProperties/BP_ConfigPropertyFloat.BP_ConfigPropertyFloat_C"));

	// UCP_Section and UCP_Float are abstract, so the fallback is the plain native class.
	UConfigPropertySection* root = NewObject<UConfigPropertySection>(this,
		sectionClass ? sectionClass : UConfigPropertySection::StaticClass(), TEXT("RootSection"));
	if (UCP_Section* widgetSection = Cast<UCP_Section>(root))
		widgetSection->WidgetType = ECP_SectionWidgetType::CPS_Vertical;
	RootSection = root;

	UConfigPropertyFloat* travelTime = NewObject<UConfigPropertyFloat>(root,
		floatClass ? floatClass : UConfigPropertyFloat::StaticClass(), TravelTimePercentKey);
	travelTime->DisplayName = INVTEXT("Portal travel time (%)");
	travelTime->Tooltip = INVTEXT("How long a portal trip takes, as a percent of the vanilla time. 100 is vanilla, 25 is four times faster. The trip can still last a little longer while the destination loads. In multiplayer the host's or server's setting applies.");
	travelTime->DefaultValue = DefaultTravelTimePercent;
	travelTime->Value = DefaultTravelTimePercent;
	travelTime->bRequiresWorldReload = false;
	if (UCP_Float* slider = Cast<UCP_Float>(travelTime))
	{
		slider->WidgetType = ECP_FloatWidgetType::CPF_Slider;
		slider->MinValue = 5.0f;
		slider->MaxValue = 100.0f;
	}
	root->SectionProperties.Add(TravelTimePercentKey, travelTime);
}
