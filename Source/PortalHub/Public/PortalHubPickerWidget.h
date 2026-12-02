#pragma once

#include "CoreMinimal.h"
#include "PortalHubRemoteCallObject.h"
#include "UI/FGInteractWidget.h"
#include "PortalHubPickerWidget.generated.h"

class UPortalHubPickerWidget;

/** One per button, so a click knows which row it was. */
UCLASS()
class PORTALHUB_API UPortalHubPickerAction : public UObject
{
	GENERATED_BODY()

public:
	TWeakObjectPtr<UPortalHubPickerWidget> Owner;
	/** INDEX_NONE = the Cancel button. */
	int32 Index = INDEX_NONE;

	UFUNCTION()
	void Fire();
};

/**
 * "Choose a destination" window shown when walking into a main portal with several open satellites. A native
 * UFGInteractWidget that builds its tree from the game's own window and button Blueprints (the CargoTubeNetwork
 * station window pattern), with plain UMG fallbacks if those fail to load.
 */
UCLASS()
class PORTALHUB_API UPortalHubPickerWidget : public UFGInteractWidget
{
	GENERATED_BODY()

public:
	UPortalHubPickerWidget(const FObjectInitializer& ObjectInitializer);

	/** AFGHUD::OpenInteractUI creates the widget itself, so the rows are handed over through here just before. */
	static void SetPendingDestinations(const TArray<FPortalHubDestination>& destinations);

	void Answer(int32 index);

	UFUNCTION()
	void CloseWindow();

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;
	virtual FReply NativeOnKeyDown(const FGeometry& geometry, const FKeyEvent& keyEvent) override;

private:
	void BuildTree();
	UWidget* MakeButton(const FText& text, int32 index, bool enabled);
	UWidget* MakeText(const FText& text, float size, const FLinearColor& color);
	void AfterConstruct(TFunction<void()> fn);

	static TArray<FPortalHubDestination> sPendingDestinations;

	TArray<FPortalHubDestination> mDestinations;

	UPROPERTY()
	TObjectPtr<UUserWidget> mWindow;

	UPROPERTY()
	TArray<TObjectPtr<UPortalHubPickerAction>> mActions;

	/** The destination list; set only when it has more rows than fit, for arrow key scrolling. */
	UPROPERTY()
	TObjectPtr<class UScrollBox> mScroll;

	TArray<TFunction<void()>> mAfterConstruct;
	bool mBuilt = false;
	bool mConstructed = false;
	/** The server has had its answer (a row or cancel); closing must not send another. */
	bool mAnswered = false;
	double mOpenedAt = 0.0;
};
