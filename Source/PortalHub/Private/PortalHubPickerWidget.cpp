#include "PortalHubPickerWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/Border.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/ScrollBox.h"
#include "Components/ScrollBoxSlot.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "FGPlayerController.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "InputCoreTypes.h"
#include "PortalHub.h"
#include "UI/FGGameUI.h"

#define LOCTEXT_NAMESPACE "PortalHub"

TArray<FPortalHubDestination> UPortalHubPickerWidget::sPendingDestinations;

namespace
{
	// Widget Blueprints from the game, the same ones CargoTubeNetwork's station window uses (names checked
	// 2026-11-20 and shipped there).
	const TCHAR* WindowPath = TEXT("/Game/FactoryGame/Interface/UI/Widget_Window_DarkMode.Widget_Window_DarkMode_C");
	const TCHAR* ContentBackgroundPath = TEXT("/Game/FactoryGame/Interface/UI/InGame/Widget_Window_ContentBackground_DarkMode.Widget_Window_ContentBackground_DarkMode_C");
	const TCHAR* StandardButtonPath = TEXT("/Game/FactoryGame/Interface/UI/InGame/-Shared/Widget_StandardButton.Widget_StandardButton_C");
	const TCHAR* FontPath = TEXT("/Game/FactoryGame/Interface/Font/DescriptionText.DescriptionText");

	constexpr float BodyWidth = 480.0f;
	constexpr float RowHeight = 44.0f;
	constexpr float RowGap = 3.0f;
	/**
	 * Up to this many rows the list shows them all. Past it the list gets a fixed height of 4.5 rows, so the cut-off
	 * row shows there is more, and scrolls. A size-to-content list was clipped by the window after five rows
	 * without ever scrolling, because the scroll box itself was given its full height.
	 */
	constexpr int32 MaxRowsWithoutScrolling = 5;
	constexpr float ScrollingVisibleRows = 4.5f;
	/** Keys pressed this soon after opening are the tail of walking in, not a choice. */
	constexpr double KeyGraceSeconds = 0.25;

	const FLinearColor White(1.f, 1.f, 1.f);
	const FLinearColor Muted(0.45f, 0.45f, 0.45f);

	UClass* LoadVanilla(const TCHAR* path)
	{
		UClass* cls = LoadClass<UUserWidget>(nullptr, path);
		if (cls == nullptr)
			UE_LOG(LogPortalHub, Warning, TEXT("Picker: vanilla widget %s did not load, using a plain fallback"), path);
		return cls;
	}

	template <typename TProp>
	TProp* FindProp(UObject* obj, FName name)
	{
		TProp* prop = obj ? FindFProperty<TProp>(obj->GetClass(), name) : nullptr;
		if (prop == nullptr)
			UE_LOG(LogPortalHub, Warning, TEXT("Picker: %s has no property '%s'"), *GetNameSafe(obj ? obj->GetClass() : nullptr), *name.ToString());
		return prop;
	}

	void SetTextProp(UObject* obj, FName name, const FText& value)
	{
		if (FTextProperty* prop = FindProp<FTextProperty>(obj, name))
			prop->SetPropertyValue_InContainer(obj, value);
	}

	void SetBoolProp(UObject* obj, FName name, bool value)
	{
		if (FBoolProperty* prop = FindProp<FBoolProperty>(obj, name))
			prop->SetPropertyValue_InContainer(obj, value);
	}

	/** Calls obj.name(text): the first input parameter gets the text, the rest stay default. */
	void CallWithText(UObject* obj, FName name, const FText& value)
	{
		UFunction* fn = obj ? obj->FindFunction(name) : nullptr;
		if (fn == nullptr)
		{
			UE_LOG(LogPortalHub, Warning, TEXT("Picker: %s has no function '%s'"), *GetNameSafe(obj ? obj->GetClass() : nullptr), *name.ToString());
			return;
		}
		uint8* params = static_cast<uint8*>(FMemory_Alloca_Aligned(FMath::Max<int32>(fn->ParmsSize, 1), fn->GetMinAlignment()));
		FMemory::Memzero(params, fn->ParmsSize);
		FTextProperty* first = nullptr;
		for (TFieldIterator<FProperty> it(fn); it && it->HasAnyPropertyFlags(CPF_Parm); ++it)
		{
			it->InitializeValue_InContainer(params);
			if (first == nullptr && !it->HasAnyPropertyFlags(CPF_ReturnParm | CPF_OutParm))
				first = CastField<FTextProperty>(*it);
		}
		if (first != nullptr)
		{
			first->SetPropertyValue_InContainer(params, value);
			obj->ProcessEvent(fn, params);
		}
		for (TFieldIterator<FProperty> it(fn); it && it->HasAnyPropertyFlags(CPF_Parm); ++it)
			it->DestroyValue_InContainer(params);
	}

	/** Adds a parameterless listener to a Blueprint event dispatcher (safe for any signature). */
	void BindDispatcher(UObject* obj, FName dispatcher, UObject* listener, FName function)
	{
		if (FMulticastDelegateProperty* prop = FindProp<FMulticastDelegateProperty>(obj, dispatcher))
		{
			FScriptDelegate delegate;
			delegate.BindUFunction(listener, function);
			prop->AddDelegate(MoveTemp(delegate), obj);
		}
	}

	FText RowText(const FPortalHubDestination& row, int32 index)
	{
		FNumberFormattingOptions km;
		km.SetMinimumFractionalDigits(1);
		km.SetMaximumFractionalDigits(1);
		const FText detail = !row.bAvailable
			? LOCTEXT("RowClosed", "not open, no power")
			: FText::Format(LOCTEXT("RowDistance", "{0} km"), FText::AsNumber(row.DistanceKm, &km));
		const FText label = index < 9
			? FText::Format(LOCTEXT("RowNumbered", "{0}.  {1}  ({2})"), FText::AsNumber(index + 1), row.Name, detail)
			: FText::Format(LOCTEXT("Row", "{0}  ({1})"), row.Name, detail);
		return row.bCurrentExit ? FText::Format(LOCTEXT("RowExit", "{0}, default exit"), label) : label;
	}

	const FKey NumberKeys[] = {EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six, EKeys::Seven, EKeys::Eight, EKeys::Nine};
	const FKey NumPadKeys[] = {EKeys::NumPadOne, EKeys::NumPadTwo, EKeys::NumPadThree, EKeys::NumPadFour, EKeys::NumPadFive,
		EKeys::NumPadSix, EKeys::NumPadSeven, EKeys::NumPadEight, EKeys::NumPadNine};
}

void UPortalHubPickerAction::Fire()
{
	if (UPortalHubPickerWidget* owner = Owner.Get())
	{
		if (Index == INDEX_NONE)
			owner->CloseWindow();
		else
			owner->Answer(Index);
	}
}

UPortalHubPickerWidget::UPortalHubPickerWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// The game's storage window input settings: no walking or looking while it is open, free cursor.
	mUseKeyboard = true;
	mUseMouse = true;
	mMouseLockMode = EMouseLockMode::DoNotLock;
	mHideCursorDuringCapture = false;
	mUseGamepadCursor = false;
	mRestoreFocusWhenLost = true;
	mDisablePlayerActions = true;
	mDisableBuildGunActions = true;
	mFlushMouseKeysOnOpen = false;
	mSupportsStacking = false;
	mDesiredHorizontalAlignment = HAlign_Center;
	mDesiredVerticalAlignment = VAlign_Center;
	SetIsFocusable(true);
}

void UPortalHubPickerWidget::SetPendingDestinations(const TArray<FPortalHubDestination>& destinations)
{
	sPendingDestinations = destinations;
}

TSharedRef<SWidget> UPortalHubPickerWidget::RebuildWidget()
{
	if (WidgetTree && !mBuilt)
		BuildTree();
	return Super::RebuildWidget();
}

void UPortalHubPickerWidget::AfterConstruct(TFunction<void()> fn)
{
	if (mConstructed)
		fn();
	else
		mAfterConstruct.Add(MoveTemp(fn));
}

UWidget* UPortalHubPickerWidget::MakeText(const FText& text, float size, const FLinearColor& color)
{
	UTextBlock* block = WidgetTree->ConstructWidget<UTextBlock>();
	block->SetText(text);
	block->SetColorAndOpacity(FSlateColor(color));
	FSlateFontInfo font = block->GetFont();
	if (UObject* fontObject = LoadObject<UObject>(nullptr, FontPath))
		font = FSlateFontInfo(fontObject, size, TEXT("Regular"));
	else
		font.Size = size;
	block->SetFont(font);
	block->SetAutoWrapText(true);
	return block;
}

UWidget* UPortalHubPickerWidget::MakeButton(const FText& text, int32 index, bool enabled)
{
	UPortalHubPickerAction* action = NewObject<UPortalHubPickerAction>(this);
	action->Owner = this;
	action->Index = index;
	mActions.Add(action);

	if (UClass* cls = LoadVanilla(StandardButtonPath))
	{
		UUserWidget* button = WidgetTree->ConstructWidget<UUserWidget>(cls);
		SetTextProp(button, TEXT("mText"), text);
		SetBoolProp(button, TEXT("mHideIcon"), true);
		AfterConstruct([button, text] { CallWithText(button, TEXT("SetText"), text); });
		// The inner UMG button fires whatever the Blueprint graph does; the dispatcher is the fallback.
		if (UButton* inner = Cast<UButton>(button->GetWidgetFromName(TEXT("mButton"))))
			inner->OnClicked.AddDynamic(action, &UPortalHubPickerAction::Fire);
		else
			BindDispatcher(button, TEXT("OnClicked"), action, GET_FUNCTION_NAME_CHECKED(UPortalHubPickerAction, Fire));
		button->SetIsEnabled(enabled);
		button->SetToolTipText(text);
		return button;
	}

	UButton* button = WidgetTree->ConstructWidget<UButton>();
	button->SetContent(MakeText(text, 11.f, FLinearColor::Black));
	button->OnClicked.AddDynamic(action, &UPortalHubPickerAction::Fire);
	button->SetIsEnabled(enabled);
	return button;
}

void UPortalHubPickerWidget::BuildTree()
{
	mBuilt = true;
	mDestinations = MoveTemp(sPendingDestinations);
	sPendingDestinations.Reset();

	// Rows, then Cancel.
	UVerticalBox* rows = WidgetTree->ConstructWidget<UVerticalBox>();
	{
		UVerticalBoxSlot* headerSlot = rows->AddChildToVerticalBox(
			MakeText(LOCTEXT("Header", "Satellite portals linked to this portal:"), 11.f, White));
		headerSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 10.f));
	}

	UScrollBox* scroll = WidgetTree->ConstructWidget<UScrollBox>();
	const bool scrolls = mDestinations.Num() > MaxRowsWithoutScrolling;
	for (int32 i = 0; i < mDestinations.Num(); ++i)
	{
		UWidget* button = MakeButton(RowText(mDestinations[i], i), i, mDestinations[i].bAvailable);
		USizeBox* rowSize = WidgetTree->ConstructWidget<USizeBox>();
		rowSize->SetHeightOverride(RowHeight);
		rowSize->SetContent(button);
		scroll->AddChild(rowSize);
		if (UPanelSlot* rowSlot = rowSize->Slot)
			if (UScrollBoxSlot* s = Cast<UScrollBoxSlot>(rowSlot))
				s->SetPadding(FMargin(0.f, RowGap, scrolls ? 12.f : 0.f, RowGap)); // room for the scroll bar
	}
	USizeBox* scrollSize = WidgetTree->ConstructWidget<USizeBox>();
	if (scrolls)
	{
		scrollSize->SetHeightOverride(ScrollingVisibleRows * (RowHeight + 2.f * RowGap));
		scroll->SetAlwaysShowScrollbar(true);
		scroll->SetConsumeMouseWheel(EConsumeMouseWheel::Always);
		mScroll = scroll;
	}
	scrollSize->SetContent(scroll);
	rows->AddChildToVerticalBox(scrollSize);

	{
		USizeBox* cancelSize = WidgetTree->ConstructWidget<USizeBox>();
		cancelSize->SetHeightOverride(40.f);
		cancelSize->SetContent(MakeButton(LOCTEXT("Cancel", "Cancel"), INDEX_NONE, true));
		UVerticalBoxSlot* cancelSlot = rows->AddChildToVerticalBox(cancelSize);
		cancelSlot->SetPadding(FMargin(0.f, 14.f, 0.f, 0.f));
	}

	// Body: the window's content background behind the rows.
	USizeBox* body = WidgetTree->ConstructWidget<USizeBox>();
	body->SetWidthOverride(BodyWidth);
	UOverlay* overlay = WidgetTree->ConstructWidget<UOverlay>();
	body->SetContent(overlay);
	if (UClass* bgClass = LoadVanilla(ContentBackgroundPath))
	{
		UOverlaySlot* bgSlot = overlay->AddChildToOverlay(WidgetTree->ConstructWidget<UUserWidget>(bgClass));
		bgSlot->SetHorizontalAlignment(HAlign_Fill);
		bgSlot->SetVerticalAlignment(VAlign_Fill);
	}
	else
	{
		UBorder* bg = WidgetTree->ConstructWidget<UBorder>();
		bg->SetBrushColor(FLinearColor(0.02f, 0.02f, 0.02f, 0.95f));
		UOverlaySlot* bgSlot = overlay->AddChildToOverlay(bg);
		bgSlot->SetHorizontalAlignment(HAlign_Fill);
		bgSlot->SetVerticalAlignment(VAlign_Fill);
	}
	UOverlaySlot* rowsSlot = overlay->AddChildToOverlay(rows);
	rowsSlot->SetPadding(FMargin(24.f));
	rowsSlot->SetHorizontalAlignment(HAlign_Fill);
	rowsSlot->SetVerticalAlignment(VAlign_Fill);

	const FText title = LOCTEXT("Title", "Choose a destination");
	if (UClass* windowClass = LoadVanilla(WindowPath))
	{
		mWindow = WidgetTree->ConstructWidget<UUserWidget>(windowClass);
		SetBoolProp(mWindow, TEXT("mCanShowInventory"), false);
		SetBoolProp(mWindow, TEXT("mCreateInventoryAddonOnConstruction"), false);
		BindDispatcher(mWindow, TEXT("OnClose"), this, GET_FUNCTION_NAME_CHECKED(UPortalHubPickerWidget, CloseWindow));
		// After ConstructWidget initialized the window, so its named slot exists.
		mWindow->SetContentForSlot(TEXT("WindowBody"), body);
		AfterConstruct([this, title] { if (mWindow) CallWithText(mWindow, TEXT("SetTitle"), title); });
		WidgetTree->RootWidget = mWindow;
	}
	else
	{
		UVerticalBox* frame = WidgetTree->ConstructWidget<UVerticalBox>();
		frame->AddChildToVerticalBox(MakeText(title, 16.f, White));
		frame->AddChildToVerticalBox(body);
		WidgetTree->RootWidget = frame;
	}
}

void UPortalHubPickerWidget::NativeConstruct()
{
	Super::NativeConstruct(); // UFGInteractWidget: input mode, then Init()
	mConstructed = true;
	mOpenedAt = FPlatformTime::Seconds();
	for (TFunction<void()>& fn : mAfterConstruct)
		fn();
	mAfterConstruct.Reset();

	if (!HasUserFocus(GetOwningPlayer()))
		SetFocus();
}

void UPortalHubPickerWidget::NativeDestruct()
{
	// Closed any other way (Esc pops every widget, the close button, the game taking the UI down): tell the
	// server, so the portal stops waiting for an answer.
	if (!mAnswered)
	{
		mAnswered = true;
		if (UPortalHubRemoteCallObject* rco = UPortalHubRemoteCallObject::Get(GetOwningPlayer()))
			rco->Server_CancelPicker();
	}
	Super::NativeDestruct();
}

FReply UPortalHubPickerWidget::NativeOnKeyDown(const FGeometry& geometry, const FKeyEvent& keyEvent)
{
	if (!keyEvent.IsRepeat() && FPlatformTime::Seconds() - mOpenedAt > KeyGraceSeconds)
	{
		const FKey key = keyEvent.GetKey();
		if (key == EKeys::Escape)
		{
			CloseWindow();
			return FReply::Handled();
		}
		if (mScroll && (key == EKeys::Up || key == EKeys::Down || key == EKeys::PageUp || key == EKeys::PageDown))
		{
			const float row = RowHeight + 2.f * RowGap;
			const float step = key == EKeys::Up ? -row : key == EKeys::Down ? row : key == EKeys::PageUp ? -4.f * row : 4.f * row;
			mScroll->SetScrollOffset(FMath::Clamp(mScroll->GetScrollOffset() + step, 0.f, mScroll->GetScrollOffsetOfEnd()));
			return FReply::Handled();
		}
		for (int32 i = 0; i < 9 && i < mDestinations.Num(); ++i)
		{
			if (key == NumberKeys[i] || key == NumPadKeys[i])
			{
				if (mDestinations[i].bAvailable)
					Answer(i);
				return FReply::Handled();
			}
		}
	}
	return Super::NativeOnKeyDown(geometry, keyEvent);
}

void UPortalHubPickerWidget::Answer(int32 index)
{
	if (mAnswered || !mDestinations.IsValidIndex(index) || !mDestinations[index].bAvailable)
		return;
	mAnswered = true;
	if (UPortalHubRemoteCallObject* rco = UPortalHubRemoteCallObject::Get(GetOwningPlayer()))
		rco->Server_ChooseDestination(index);
	CloseWindow();
}

void UPortalHubPickerWidget::CloseWindow()
{
	if (AFGPlayerController* pc = Cast<AFGPlayerController>(GetOwningPlayer()))
		if (UFGGameUI* ui = pc->GetGameUI())
			if (ui->PopWidget(this))
				return;
	RemoveFromParent();
}

#undef LOCTEXT_NAMESPACE
