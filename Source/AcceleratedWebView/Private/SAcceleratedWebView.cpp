// Copyright Epic Games, Inc. All Rights Reserved.

#include "SAcceleratedWebView.h"
#include "AcceleratedWebViewHostClient.h"
#include "AcceleratedWebViewImeHandler.h"
#include "AcceleratedWebViewSubsystem.h"
#include "AcceleratedWebViewTexture.h"

#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/WidgetPath.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Types/PaintArgs.h"
#include "Widgets/SWindow.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace
{
	// CEF event flags (matching include/internal/cef_types.h cef_event_flags_t)
	constexpr uint32 kCefFlagCapsLockOn      = 1u << 0;
	constexpr uint32 kCefFlagShiftDown       = 1u << 1;
	constexpr uint32 kCefFlagControlDown     = 1u << 2;
	constexpr uint32 kCefFlagAltDown         = 1u << 3;
	constexpr uint32 kCefFlagLeftMouseDown   = 1u << 4;
	constexpr uint32 kCefFlagMiddleMouseDown = 1u << 5;
	constexpr uint32 kCefFlagRightMouseDown  = 1u << 6;
	constexpr uint32 kCefFlagCommandDown     = 1u << 7;
	constexpr uint32 kCefFlagIsRepeat        = 1u << 13;

	bool MapSlateMouseButton(const FKey& Key, AWVProtocol::EMouseButtonKind& OutBtn)
	{
		if (Key == EKeys::LeftMouseButton)
		{
			OutBtn = AWVProtocol::MouseBtn_Left;
			return true;
		}
		if (Key == EKeys::MiddleMouseButton)
		{
			OutBtn = AWVProtocol::MouseBtn_Middle;
			return true;
		}
		if (Key == EKeys::RightMouseButton)
		{
			OutBtn = AWVProtocol::MouseBtn_Right;
			return true;
		}
		return false;
	}
}

/**
 * Lightweight Slate InputPreProcessor that toggles SAcceleratedWebView between HitTestInvisible (transparent)
 * and Visible (opaque UI) ahead of HitTest routing, allowing clicks/drags/hovers to fall through seamlessly
 * to BOTH underlying UE 3D viewports AND sibling UMG widgets inside a global HUD Blueprint.
 */
class FAwvInputPreProcessor final : public IInputProcessor
{
public:
	explicit FAwvInputPreProcessor(TWeakPtr<SAcceleratedWebView> InOwner)
		: OwnerWeak(InOwner)
	{
	}

	virtual void Tick(const float /*DeltaTime*/, FSlateApplication& /*SlateApp*/, TSharedRef<ICursor> /*Cursor*/) override {}

	virtual bool HandleMouseMoveEvent(FSlateApplication& /*SlateApp*/, const FPointerEvent& MouseEvent) override
	{
		if (TSharedPtr<SAcceleratedWebView> Owner = OwnerWeak.Pin())
		{
			return Owner->HandlePreProcessMouseMove(MouseEvent);
		}
		return false;
	}

	virtual bool HandleMouseButtonDownEvent(FSlateApplication& /*SlateApp*/, const FPointerEvent& MouseEvent) override
	{
		if (TSharedPtr<SAcceleratedWebView> Owner = OwnerWeak.Pin())
		{
			return Owner->HandlePreProcessMouseDown(MouseEvent);
		}
		return false;
	}

	virtual bool HandleMouseButtonUpEvent(FSlateApplication& /*SlateApp*/, const FPointerEvent& MouseEvent) override
	{
		if (TSharedPtr<SAcceleratedWebView> Owner = OwnerWeak.Pin())
		{
			return Owner->HandlePreProcessMouseUp(MouseEvent);
		}
		return false;
	}

	virtual bool HandleMouseWheelOrGestureEvent(FSlateApplication& /*SlateApp*/, const FPointerEvent& InWheelEvent, const FPointerEvent* /*InGestureEvent*/) override
	{
		if (TSharedPtr<SAcceleratedWebView> Owner = OwnerWeak.Pin())
		{
			return Owner->HandlePreProcessMouseWheel(InWheelEvent);
		}
		return false;
	}

private:
	TWeakPtr<SAcceleratedWebView> OwnerWeak;
};

void SAcceleratedWebView::Construct(const FArguments& InArgs)
{
	Session = InArgs._Session;
	HitTestMode = InArgs._HitTestMode;
	WebRenderScale = FMath::Clamp(InArgs._WebRenderScale, 0.25f, 2.0f);
	bTransparentBackground = InArgs._bTransparentBackground;
	bEnableMouseTransparency = InArgs._bEnableMouseTransparency;
	bEnableKeyboardInput = InArgs._bEnableKeyboardInput;
	bEnableMouseWheel = InArgs._bEnableMouseWheel;
	bAllowDevToolsShortcut = InArgs._bAllowDevToolsShortcut;
	bDesignTimePreview = InArgs._bDesignTimePreview;
	OnHitTestStateChanged = InArgs._OnHitTestStateChanged;

	SetTexture(InArgs._Texture);

	if (!bDesignTimePreview && FSlateApplication::IsInitialized())
	{
		InputPreProcessor = MakeShared<FAwvInputPreProcessor>(SharedThis(this));
		FSlateApplication::Get().RegisterInputPreProcessor(InputPreProcessor, 0);

		ImeHandler = MakeShared<FAcceleratedWebViewImeHandler>(SharedThis(this));
		ImeHandler->SetSession(Session);
		ImeHandler->BindInputMethodSystem(FSlateApplication::Get().GetTextInputMethodSystem());
		BindSessionImeDelegates();
	}
}

SAcceleratedWebView::~SAcceleratedWebView()
{
	UnbindSessionImeDelegates();
	if (ImeHandler.IsValid())
	{
		ImeHandler->UnbindInputMethodSystem();
		ImeHandler.Reset();
	}
	if (InputPreProcessor.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().UnregisterInputPreProcessor(InputPreProcessor);
	}
	InputPreProcessor.Reset();
	Session.Reset();
}

void SAcceleratedWebView::BindSessionImeDelegates()
{
	if (!Session.IsValid() || !ImeHandler.IsValid())
	{
		return;
	}
	TWeakPtr<FAcceleratedWebViewImeHandler> ImeWeak = ImeHandler;
	Session->OnImeFocusChanged.BindLambda([ImeWeak](bool bIsEditable, const FIntRect& ElementBounds)
	{
		if (TSharedPtr<FAcceleratedWebViewImeHandler> Ime = ImeWeak.Pin())
		{
			Ime->HandleImeFocusChanged(bIsEditable, ElementBounds);
		}
	});
	Session->OnImeCompositionRangeChanged.BindLambda([ImeWeak](uint32 SelectionFrom, uint32 SelectionTo, const TArray<FIntRect>& CharacterBounds)
	{
		if (TSharedPtr<FAcceleratedWebViewImeHandler> Ime = ImeWeak.Pin())
		{
			Ime->HandleImeCompositionRangeChanged(SelectionFrom, SelectionTo, CharacterBounds);
		}
	});
	Session->OnImeTextSelectionChanged.BindLambda([ImeWeak](uint32 SelectionFrom, uint32 SelectionTo)
	{
		if (TSharedPtr<FAcceleratedWebViewImeHandler> Ime = ImeWeak.Pin())
		{
			Ime->HandleImeTextSelectionChanged(SelectionFrom, SelectionTo);
		}
	});
	TWeakPtr<SAcceleratedWebView> SelfWeak = SharedThis(this);
	Session->OnTooltipChanged.BindLambda([SelfWeak](const FString& TooltipText)
	{
		if (TSharedPtr<SAcceleratedWebView> Self = SelfWeak.Pin())
		{
			if (TooltipText.IsEmpty())
			{
				Self->SetToolTip(nullptr);
			}
			else
			{
				Self->SetToolTipText(FText::FromString(TooltipText));
			}
		}
	});
}

void SAcceleratedWebView::UnbindSessionImeDelegates()
{
	if (Session.IsValid())
	{
		Session->OnImeFocusChanged.Unbind();
		Session->OnImeCompositionRangeChanged.Unbind();
		Session->OnImeTextSelectionChanged.Unbind();
		Session->OnTooltipChanged.Unbind();
	}
}

void SAcceleratedWebView::SetSession(TSharedPtr<FAcceleratedWebViewSession> InSession)
{
	UnbindSessionImeDelegates();
	Session = MoveTemp(InSession);
	LastSentPhysicalSize = FIntPoint::ZeroValue;
	if (ImeHandler.IsValid())
	{
		ImeHandler->SetSession(Session);
		BindSessionImeDelegates();
	}
}

void SAcceleratedWebView::SetTexture(UAcceleratedWebViewTexture* InTexture)
{
	TextureWeak = InTexture;
	WebBrush = FSlateBrush();
	WebBrush.DrawAs = ESlateBrushDrawType::Image;
	WebBrush.Tiling = ESlateBrushTileType::NoTile;
	WebBrush.SetResourceObject(InTexture);
}

void SAcceleratedWebView::SetMouseTransparencyEnabled(bool bInEnable)
{
	bEnableMouseTransparency = bInEnable;
	if (!bEnableMouseTransparency && GetVisibility().IsVisible() && GetVisibility() != EVisibility::Visible)
	{
		SetVisibility(EVisibility::Visible);
	}
}

EWebViewHitTestMode SAcceleratedWebView::GetEffectiveHitTestMode() const
{
	return bEnableMouseTransparency ? HitTestMode : EWebViewHitTestMode::OpaqueBlockAll;
}

void SAcceleratedWebView::SetWebRenderScale(float NewScale)
{
	const float Clamped = FMath::Clamp(NewScale, 0.25f, 2.0f);
	if (!FMath::IsNearlyEqual(WebRenderScale, Clamped, 0.001f))
	{
		WebRenderScale = Clamped;
		LastSentPhysicalSize = FIntPoint::ZeroValue; // Force resize on next Tick
	}
}

bool SAcceleratedWebView::CoalesceMouseMove(bool& bInOutHasPending, FIntPoint& InOutPos, uint32& InOutMods, FIntPoint NewPos, uint32 NewMods)
{
	const bool bChanged = !bInOutHasPending || InOutPos != NewPos || InOutMods != NewMods;
	InOutPos = NewPos;
	InOutMods = NewMods;
	bInOutHasPending = true;
	return bChanged;
}

FGeometry SAcceleratedWebView::ConvertPaintGeometryToDesktop(const FGeometry& PaintGeometry, const FVector2D& WindowToDesktopOffset)
{
	FGeometry DesktopGeometry = PaintGeometry;
	DesktopGeometry.AppendTransform(FSlateLayoutTransform(FVector2f(
		static_cast<float>(WindowToDesktopOffset.X),
		static_cast<float>(WindowToDesktopOffset.Y))));
	return DesktopGeometry;
}

void SAcceleratedWebView::SubmitOrCoalesceMouseMove(const FIntPoint& CssPos, uint32 CefMods)
{
	if (!Session.IsValid())
	{
		return;
	}

	// Skip exact duplicates (e.g., when both HandlePreProcessMouseMove and OnMouseMove fire for the same OS event)
	if (!bHasPendingMouseMove && CssPos == LastSentMouseCssPos && CefMods == LastSentMouseModifiers)
	{
		return;
	}

	// Leading-edge immediate dispatch: send right away if >= 4ms elapsed since previous send (<= 250Hz cap, 0ms queue delay!).
	// Extra high-polling-rate events within the 4ms window coalesce cleanly and flush on Tick.
	constexpr double kMinMouseMoveIntervalSec = 0.004;
	const double NowSec = FPlatformTime::Seconds();
	if ((NowSec - LastMouseMoveSentTimeSec) >= kMinMouseMoveIntervalSec)
	{
		bHasPendingMouseMove = false;
		LastSentMouseCssPos = CssPos;
		LastSentMouseModifiers = CefMods;
		LastMouseMoveSentTimeSec = NowSec;
		const EWebViewHitTestMode EffectiveMode = GetEffectiveHitTestMode();
		const bool bNeedCssProbe = (EffectiveMode == EWebViewHitTestMode::AlphaAndCssHybrid || EffectiveMode == EWebViewHitTestMode::CssPointerEventsOnly);
		Session->SendMouseMove(CssPos.X, CssPos.Y, CefMods, bNeedCssProbe);
	}
	else
	{
		CoalesceMouseMove(bHasPendingMouseMove, PendingMouseCssPos, PendingMouseModifiers, CssPos, CefMods);
	}
}

void SAcceleratedWebView::FlushPendingMouseMoveIfNeeded()
{
	if (!bHasPendingMouseMove || !Session.IsValid())
	{
		return;
	}
	bHasPendingMouseMove = false;
	if (PendingMouseCssPos == LastSentMouseCssPos && PendingMouseModifiers == LastSentMouseModifiers)
	{
		return;
	}
	LastSentMouseCssPos = PendingMouseCssPos;
	LastSentMouseModifiers = PendingMouseModifiers;
	LastMouseMoveSentTimeSec = FPlatformTime::Seconds();
	const EWebViewHitTestMode EffectiveMode = GetEffectiveHitTestMode();
	const bool bNeedCssProbe = (EffectiveMode == EWebViewHitTestMode::AlphaAndCssHybrid || EffectiveMode == EWebViewHitTestMode::CssPointerEventsOnly);
	Session->SendMouseMove(PendingMouseCssPos.X, PendingMouseCssPos.Y, PendingMouseModifiers, bNeedCssProbe);
}

FVector2D SAcceleratedWebView::ComputeDesiredSize(float /*LayoutScaleMultiplier*/) const
{
	return FVector2D(1280.0f, 720.0f);
}

void SAcceleratedWebView::Tick(const FGeometry& AllottedGeometry, const double /*InCurrentTime*/, const float /*InDeltaTime*/)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AWV_TickView);

	if (bDesignTimePreview || !Session.IsValid())
	{
		return;
	}

	// 0. Tick's AllottedGeometry is already in virtual-desktop (screen) space (PersistentState.DesktopGeometry),
	//    even when dragging windows across monitors under Slate Global Invalidation without triggering OnPaint.
	CachedDesktopGeometry = AllottedGeometry;
	LastActiveFrameCounter = GFrameCounter;
	bHasCachedDesktopGeometry = true;
	if (!CachedOwnerWindow.IsValid() && FSlateApplication::IsInitialized())
	{
		CachedOwnerWindow = FSlateApplication::Get().FindWidgetWindow(SharedThis(this));
	}
	if (ImeHandler.IsValid())
	{
		ImeHandler->UpdateCachedGeometry(AllottedGeometry);
	}

	// 1. Check global CVar override for WebRenderScale
	const float ScaleOverride = UAcceleratedWebViewSubsystem::GetRenderScaleCVarOverride();
	const float EffectiveRenderScale = (ScaleOverride > 0.01f) ? FMath::Clamp(ScaleOverride, 0.25f, 2.0f) : WebRenderScale;

	// 2. Compute exact physical pixel size and logical DPI scale for Chromium 4K clarity
	const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
	const float LayoutScale = FMath::Max(0.25f, AllottedGeometry.Scale);
	const int32 PhysW = FMath::Clamp(FMath::RoundToInt(LocalSize.X * LayoutScale * EffectiveRenderScale), 16, 7680);
	const int32 PhysH = FMath::Clamp(FMath::RoundToInt(LocalSize.Y * LayoutScale * EffectiveRenderScale), 16, 4320);
	const float DeviceScale = FMath::Clamp(LayoutScale * EffectiveRenderScale, 0.25f, 4.0f);

	if (PhysW != LastSentPhysicalSize.X || PhysH != LastSentPhysicalSize.Y || !FMath::IsNearlyEqual(DeviceScale, LastSentDeviceScale, 0.01f))
	{
		LastSentPhysicalSize = FIntPoint(PhysW, PhysH);
		LastSentDeviceScale = DeviceScale;
		Session->Resize(static_cast<uint32>(PhysW), static_cast<uint32>(PhysH), DeviceScale);
	}

	// 3. Flush any trailing coalesced MouseMove that arrived inside the 4ms window
	FlushPendingMouseMoveIfNeeded();

	// 4. Sync latest GPU shared slot (zero-copy atomic slot switch) and trigger Paint invalidation for Global Invalidation projects
	if (Session->SyncLatestFrameToTexture())
	{
		Invalidate(EInvalidateWidgetReason::Paint);
	}

	// 5. Keep dynamic HitTestInvisible/Visible synced with current cursor position even when cursor rests over animated UI
	if (bHasCachedDesktopGeometry && FSlateApplication::IsInitialized())
	{
		UpdateDynamicPassthroughVisibility(FSlateApplication::Get().GetCursorPos(), nullptr, false);
	}

	// Keep brush resource object synced
	if (UAcceleratedWebViewTexture* Tex = TextureWeak.Get())
	{
		if (WebBrush.GetResourceObject() != Tex)
		{
			WebBrush.SetResourceObject(Tex);
		}
	}
}

int32 SAcceleratedWebView::OnPaint(
	const FPaintArgs& Args,
	const FGeometry& AllottedGeometry,
	const FSlateRect& /*MyCullingRect*/,
	FSlateWindowElementList& OutDrawElements,
	int32 LayerId,
	const FWidgetStyle& InWidgetStyle,
	bool bParentEnabled) const
{
	// CRITICAL: OnPaint's AllottedGeometry is in Window-Local space (origin 0,0 at top-left of SWindow),
	// whereas FPointerEvent::GetScreenSpacePosition() and Slate IME bounds are in Virtual-Desktop space!
	// Convert via Args.GetWindowToDesktopTransform() so windowed mode & secondary monitors (including negative X/Y) match exactly.
	const FVector2f WindowToDesktopOffset = FVector2f(Args.GetWindowToDesktopTransform());
	const FGeometry DesktopGeometry = ConvertPaintGeometryToDesktop(AllottedGeometry, FVector2D(WindowToDesktopOffset));
	CachedDesktopGeometry = DesktopGeometry;
	LastActiveFrameCounter = GFrameCounter;
	if (SWindow* PaintWin = OutDrawElements.GetPaintWindow())
	{
		CachedOwnerWindow = StaticCastSharedRef<SWindow>(PaintWin->AsShared());
	}
	bHasCachedDesktopGeometry = true;
	if (ImeHandler.IsValid())
	{
		ImeHandler->UpdateCachedGeometry(DesktopGeometry);
	}

	if (bDesignTimePreview)
	{
		const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));
		FSlateDrawElement::MakeBox(
			OutDrawElements,
			LayerId,
			AllottedGeometry.ToPaintGeometry(),
			WhiteBrush,
			ESlateDrawEffect::None,
			FLinearColor(0.05f, 0.14f, 0.24f, 0.35f));

		const FSlateFontInfo Font = FCoreStyle::GetDefaultFontStyle("Bold", 14);
		FSlateDrawElement::MakeText(
			OutDrawElements,
			LayerId + 1,
			AllottedGeometry.ToPaintGeometry(FVector2D(24.0f, 24.0f), FSlateLayoutTransform(FVector2D(24.0f, 24.0f))),
			TEXT("Accelerated WebView (CEF 128 GPU Shared Texture - Design Preview)"),
			Font,
			ESlateDrawEffect::None,
			FLinearColor(0.75f, 0.92f, 1.0f, 0.95f));
		return LayerId + 2;
	}

	if (WebBrush.GetResourceObject() != nullptr)
	{
		// Lock-free 1ns check right before drawing: if CEF published a fresher frame between Tick and Paint, present it THIS frame!
		if (Session.IsValid())
		{
			Session->SyncLatestFrameToTexture();
		}

		// Chromium OSR accelerated textures use premultiplied BGRA alpha; use PreMultipliedAlpha to avoid dark fringes!
		ESlateDrawEffect DrawEffects = bTransparentBackground
			? ESlateDrawEffect::PreMultipliedAlpha
			: ESlateDrawEffect::NoBlending;
		if (!ShouldBeEnabled(bParentEnabled))
		{
			DrawEffects |= ESlateDrawEffect::DisabledEffect;
		}

		const FLinearColor FinalTint = InWidgetStyle.GetColorAndOpacityTint();
		FSlateDrawElement::MakeBox(
			OutDrawElements,
			LayerId,
			AllottedGeometry.ToPaintGeometry(),
			&WebBrush,
			DrawEffects,
			FinalTint);
	}

	if (UAcceleratedWebViewSubsystem::IsHitTestDebugOverlayEnabled() && Session.IsValid())
	{
		const FAcceleratedWebViewStats Stats = Session->GetRuntimeStats(bCursorOverOpaqueUi);
		const FString HudLine = FString::Printf(
			TEXT("AWV [%s | %s] %dx%d | Host %.1f FPS | Copy %d us | Alpha %d us | Hit: %s"),
			*Stats.ActiveRHI,
			Stats.bGpuSharedTextureActive ? TEXT("GPU-SHARED") : TEXT("CPU-FALLBACK"),
			Stats.TextureResolution.X,
			Stats.TextureResolution.Y,
			Stats.HostFps,
			Stats.GpuCopyMicros,
			Stats.AlphaDownsampleMicros,
			bCursorOverOpaqueUi ? TEXT("UI BLOCK") : TEXT("PASSTHROUGH -> UE"));

		const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));
		const FVector2D BoxSize(680.0f, 28.0f);
		FSlateDrawElement::MakeBox(
			OutDrawElements,
			LayerId + 1,
			AllottedGeometry.ToPaintGeometry(BoxSize, FSlateLayoutTransform(FVector2D(12.0f, 12.0f))),
			WhiteBrush,
			ESlateDrawEffect::None,
			bCursorOverOpaqueUi ? FLinearColor(0.55f, 0.12f, 0.12f, 0.80f) : FLinearColor(0.06f, 0.35f, 0.18f, 0.80f));

		const FSlateFontInfo Font = FCoreStyle::GetDefaultFontStyle("Regular", 11);
		FSlateDrawElement::MakeText(
			OutDrawElements,
			LayerId + 2,
			AllottedGeometry.ToPaintGeometry(BoxSize, FSlateLayoutTransform(FVector2D(20.0f, 17.0f))),
			HudLine,
			Font,
			ESlateDrawEffect::None,
			FLinearColor::White);
		return LayerId + 3;
	}

	return LayerId + 1;
}

void SAcceleratedWebView::ComputeWebCoordinates(
	const FGeometry& DesktopGeometry,
	const FVector2D& ScreenSpacePos,
	float& OutNormU,
	float& OutNormV,
	int32& OutCssX,
	int32& OutCssY)
{
	const FVector2D LocalPos = DesktopGeometry.AbsoluteToLocal(ScreenSpacePos);
	const FVector2D LocalSize = DesktopGeometry.GetLocalSize();
	OutNormU = (LocalSize.X > KINDA_SMALL_NUMBER) ? static_cast<float>(LocalPos.X / LocalSize.X) : 0.0f;
	OutNormV = (LocalSize.Y > KINDA_SMALL_NUMBER) ? static_cast<float>(LocalPos.Y / LocalSize.Y) : 0.0f;

	// Logical CSS size matches LocalSize because Host sets Physical = LocalSize * DeviceScale and GetViewRect = Physical / DeviceScale!
	OutCssX = FMath::RoundToInt(LocalPos.X);
	OutCssY = FMath::RoundToInt(LocalPos.Y);
}

uint32 SAcceleratedWebView::BuildCefInputModifiers(const FInputEvent& InputEvent) const
{
	uint32 Mods = 0;
	if (InputEvent.IsShiftDown())      Mods |= kCefFlagShiftDown;
	if (InputEvent.IsControlDown())    Mods |= kCefFlagControlDown;
	if (InputEvent.IsAltDown())        Mods |= kCefFlagAltDown;
	if (InputEvent.IsCommandDown())    Mods |= kCefFlagCommandDown;
	if (InputEvent.AreCapsLocked())    Mods |= kCefFlagCapsLockOn;
	return Mods;
}

uint32 SAcceleratedWebView::BuildCefMouseModifiers(const FPointerEvent& MouseEvent) const
{
	uint32 Mods = BuildCefInputModifiers(MouseEvent);
	if (MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton))   Mods |= kCefFlagLeftMouseDown;
	if (MouseEvent.IsMouseButtonDown(EKeys::MiddleMouseButton)) Mods |= kCefFlagMiddleMouseDown;
	if (MouseEvent.IsMouseButtonDown(EKeys::RightMouseButton))  Mods |= kCefFlagRightMouseDown;
	return Mods;
}

void SAcceleratedWebView::UpdateCursorOverUiState(bool bNewOverUi)
{
	if (bCursorOverOpaqueUi != bNewOverUi)
	{
		bCursorOverOpaqueUi = bNewOverUi;
		OnHitTestStateChanged.ExecuteIfBound(bCursorOverOpaqueUi);
	}
}

bool SAcceleratedWebView::IsPointerTargetingThisWebViewWindow(const FVector2D& ScreenSpacePos) const
{
	if (!bHasCachedDesktopGeometry || !FSlateApplication::IsInitialized())
	{
		return false;
	}

	// Ignore stale geometry if this WebView widget was hidden or covered by an inactive editor tab.
	// Using LastActiveFrameCounter (updated in both Tick and OnPaint) stays valid under Slate Global Invalidation
	// when a static webpage or dragged window updates DesktopGeometry without triggering OnPaint.
	if (GFrameCounter > LastActiveFrameCounter + 2)
	{
		return false;
	}

	FSlateApplication& SlateApp = FSlateApplication::Get();
	// Never interfere while Slate (e.g., UMG Designer / Blueprint Editor) is executing a DragDrop operation!
	if (SlateApp.IsDragDropping())
	{
		return false;
	}

	TSharedPtr<SWindow> OwnerWindow = CachedOwnerWindow.Pin();
	if (!OwnerWindow.IsValid())
	{
		return false;
	}

	// Verify the topmost interactive window directly under the mouse cursor is THIS widget's window
	// (prevents background PIE WebView from stealing input from foreground UMG Designer / popup menus!)
	const FWidgetPath WindowPath = SlateApp.LocateWindowUnderMouse(ScreenSpacePos, SlateApp.GetInteractiveTopLevelWindows(), false);
	if (!WindowPath.IsValid() || WindowPath.GetWindow() != OwnerWindow.ToSharedRef())
	{
		return false;
	}

	return true;
}

void SAcceleratedWebView::UpdateDynamicPassthroughVisibility(const FVector2D& ScreenSpacePos, const FPointerEvent* OptionalMouseEvent, bool bAllowSceneDragLatch)
{
	if (bDesignTimePreview || !Session.IsValid() || !bHasCachedDesktopGeometry)
	{
		return;
	}

	// Respect explicit Hidden / Collapsed set by user Blueprints
	const EVisibility CurrentVis = GetVisibility();
	if (!CurrentVis.IsVisible())
	{
		return;
	}

	if (!IsPointerTargetingThisWebViewWindow(ScreenSpacePos))
	{
		return;
	}

	if (GetEffectiveHitTestMode() == EWebViewHitTestMode::OpaqueBlockAll || bMouseCapturedByUi || bFastFlickHandledDown)
	{
		if (CurrentVis != EVisibility::Visible)
		{
			SetVisibility(EVisibility::Visible);
		}
		return;
	}

	// Bidirectional drag latch: if the user started dragging in the transparent UE 3D scene (not captured by UI)
	// and sweeps the cursor across a web panel while still holding a mouse button, stay HitTestInvisible so 3D camera drag never stutters!
	if (bAllowSceneDragLatch && OptionalMouseEvent)
	{
		const bool bAnyMouseBtnPressed =
			OptionalMouseEvent->IsMouseButtonDown(EKeys::LeftMouseButton) ||
			OptionalMouseEvent->IsMouseButtonDown(EKeys::MiddleMouseButton) ||
			OptionalMouseEvent->IsMouseButtonDown(EKeys::RightMouseButton);
		if (bAnyMouseBtnPressed)
		{
			if (CurrentVis != EVisibility::HitTestInvisible)
			{
				SetVisibility(EVisibility::HitTestInvisible);
			}
			return;
		}
	}

	const bool bInsideRect = CachedDesktopGeometry.IsUnderLocation(ScreenSpacePos);
	if (!bInsideRect)
	{
		UpdateCursorOverUiState(false);
		if (CurrentVis != EVisibility::HitTestInvisible)
		{
			SetVisibility(EVisibility::HitTestInvisible);
		}
		return;
	}

	float NormU = 0.0f, NormV = 0.0f;
	int32 CssX = 0, CssY = 0;
	ComputeWebCoordinates(CachedDesktopGeometry, ScreenSpacePos, NormU, NormV, CssX, CssY);

	// Even when HitTestInvisible, dispatch passive MouseMove via leading-edge throttle so hover tooltips & CSS probes stay instant!
	if (OptionalMouseEvent)
	{
		SubmitOrCoalesceMouseMove(FIntPoint(CssX, CssY), BuildCefMouseModifiers(*OptionalMouseEvent));
	}

	const bool bHitUi = Session->EvaluateHitTest(NormU, NormV, GetEffectiveHitTestMode(), CssX, CssY);
	UpdateCursorOverUiState(bHitUi);

	const EVisibility TargetVis = bHitUi ? EVisibility::Visible : EVisibility::HitTestInvisible;
	if (CurrentVis != TargetVis)
	{
		SetVisibility(TargetVis);
	}
}

bool SAcceleratedWebView::HandlePreProcessMouseMove(const FPointerEvent& MouseEvent)
{
	if (bFastFlickHandledDown && Session.IsValid() && bHasCachedDesktopGeometry)
	{
		// Fast-flick drag latch: swallow all drag mouse moves so underlying UE 3D scene NEVER receives drag input!
		float NormU = 0.0f, NormV = 0.0f;
		int32 CssX = 0, CssY = 0;
		ComputeWebCoordinates(CachedDesktopGeometry, MouseEvent.GetScreenSpacePosition(), NormU, NormV, CssX, CssY);
		SubmitOrCoalesceMouseMove(FIntPoint(CssX, CssY), BuildCefMouseModifiers(MouseEvent));
		return true;
	}

	UpdateDynamicPassthroughVisibility(MouseEvent.GetScreenSpacePosition(), &MouseEvent, true);
	return false; // Never swallow normal non-fast-flick mouse moves (Slate capture handles bMouseCapturedByUi)
}

bool SAcceleratedWebView::HandlePreProcessMouseDown(const FPointerEvent& MouseEvent)
{
	if (bDesignTimePreview || !Session.IsValid() || !bHasCachedDesktopGeometry || !GetVisibility().IsVisible())
	{
		return false;
	}

	const FVector2D ScreenPos = MouseEvent.GetScreenSpacePosition();
	if (!IsPointerTargetingThisWebViewWindow(ScreenPos))
	{
		return false;
	}

	const bool bWasHitTestInvisible = !GetVisibility().IsHitTestVisible();
	UpdateDynamicPassthroughVisibility(ScreenPos, &MouseEvent, false);

	// Fast-flick protection: if user flicked from transparent space onto an opaque web button and clicked
	// within the same frame before FHittestGrid rebuilt, handle the click immediately so zero clicks leak to UE scene!
	if ((bWasHitTestInvisible || bFastFlickHandledDown) && bCursorOverOpaqueUi && CachedDesktopGeometry.IsUnderLocation(ScreenPos))
	{
		const FReply Reply = OnMouseButtonDown(CachedDesktopGeometry, MouseEvent);
		if (Reply.IsEventHandled())
		{
			bFastFlickHandledDown = true;
			if (FSlateApplication::IsInitialized() && bEnableKeyboardInput)
			{
				FSlateApplication::Get().SetUserFocus(MouseEvent.GetUserIndex(), SharedThis(this), EFocusCause::Mouse);
			}
			return true;
		}
	}

	return false;
}

bool SAcceleratedWebView::HandlePreProcessMouseUp(const FPointerEvent& MouseEvent)
{
	if (!bFastFlickHandledDown)
	{
		return false;
	}

	OnMouseButtonUp(CachedDesktopGeometry, MouseEvent);

	const bool bAnyButtonStillPressed =
		MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton) ||
		MouseEvent.IsMouseButtonDown(EKeys::MiddleMouseButton) ||
		MouseEvent.IsMouseButtonDown(EKeys::RightMouseButton);
	if (!bAnyButtonStillPressed)
	{
		bFastFlickHandledDown = false;
	}
	return true;
}

bool SAcceleratedWebView::HandlePreProcessMouseWheel(const FPointerEvent& WheelEvent)
{
	if (bDesignTimePreview || !Session.IsValid() || !bHasCachedDesktopGeometry || !GetVisibility().IsVisible())
	{
		return false;
	}

	const FVector2D ScreenPos = WheelEvent.GetScreenSpacePosition();
	if (!IsPointerTargetingThisWebViewWindow(ScreenPos))
	{
		return false;
	}

	const bool bWasHitTestInvisible = !GetVisibility().IsHitTestVisible();
	UpdateDynamicPassthroughVisibility(ScreenPos, nullptr, false);

	// If pointer is over opaque UI (especially on fast-flick or during UI drag), block UE 3D camera zoom!
	if ((bWasHitTestInvisible || bFastFlickHandledDown || bMouseCapturedByUi) && bCursorOverOpaqueUi && CachedDesktopGeometry.IsUnderLocation(ScreenPos))
	{
		if (bEnableMouseWheel)
		{
			OnMouseWheel(CachedDesktopGeometry, WheelEvent);
		}
		return true;
	}

	return false;
}

FReply SAcceleratedWebView::OnFocusReceived(const FGeometry& /*MyGeometry*/, const FFocusEvent& /*InFocusEvent*/)
{
	bHasKeyboardFocus = true;
	if (Session.IsValid())
	{
		Session->SendFocusChange(true);
	}
	if (ImeHandler.IsValid())
	{
		ImeHandler->SetFocus(true);
	}
	return FReply::Handled();
}

void SAcceleratedWebView::OnFocusLost(const FFocusEvent& /*InFocusEvent*/)
{
	bHasKeyboardFocus = false;
	if (ImeHandler.IsValid())
	{
		ImeHandler->SetFocus(false);
	}
	if (Session.IsValid())
	{
		Session->SendFocusChange(false);
	}
}

FReply SAcceleratedWebView::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (!Session.IsValid())
	{
		return FReply::Unhandled();
	}

	float NormU = 0.0f, NormV = 0.0f;
	int32 CssX = 0, CssY = 0;
	ComputeWebCoordinates(MyGeometry, MouseEvent.GetScreenSpacePosition(), NormU, NormV, CssX, CssY);

	// Zero-latency synchronous O(1) transparent hit-test!
	const bool bHitUi = Session->EvaluateHitTest(NormU, NormV, GetEffectiveHitTestMode(), CssX, CssY);
	UpdateCursorOverUiState(bHitUi);
	if (!bHitUi)
	{
		// Transparent area -> do NOT capture mouse or consume event! Let UE 3D viewport receive click/drag immediately.
		if (bHasKeyboardFocus)
		{
			bHasKeyboardFocus = false;
			Session->SendFocusChange(false);
		}
		return FReply::Unhandled();
	}

	AWVProtocol::EMouseButtonKind Btn;
	if (MapSlateMouseButton(MouseEvent.GetEffectingButton(), Btn))
	{
		Session->SendMouseButton(CssX, CssY, Btn, false, 1, BuildCefMouseModifiers(MouseEvent));
	}

	// Capture mouse on ANY button down over opaque UI (left/right/middle/thumb) so dragging over UI never leaks to UE 3D scene!
	bMouseCapturedByUi = true;
	FReply Reply = FReply::Handled().CaptureMouse(SharedThis(this));
	if (bEnableKeyboardInput)
	{
		Reply.SetUserFocus(SharedThis(this), EFocusCause::Mouse);
	}
	return Reply;
}

FReply SAcceleratedWebView::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (!Session.IsValid() || !bMouseCapturedByUi)
	{
		return FReply::Unhandled();
	}

	float NormU = 0.0f, NormV = 0.0f;
	int32 CssX = 0, CssY = 0;
	ComputeWebCoordinates(MyGeometry, MouseEvent.GetScreenSpacePosition(), NormU, NormV, CssX, CssY);

	AWVProtocol::EMouseButtonKind Btn;
	if (MapSlateMouseButton(MouseEvent.GetEffectingButton(), Btn))
	{
		Session->SendMouseButton(CssX, CssY, Btn, true, 1, BuildCefMouseModifiers(MouseEvent));
	}

	const bool bAnyButtonStillPressed =
		MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton) ||
		MouseEvent.IsMouseButtonDown(EKeys::MiddleMouseButton) ||
		MouseEvent.IsMouseButtonDown(EKeys::RightMouseButton);

	if (!bAnyButtonStillPressed)
	{
		bMouseCapturedByUi = false;
		return FReply::Handled().ReleaseMouseCapture();
	}
	return FReply::Handled();
}

FReply SAcceleratedWebView::OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (!Session.IsValid())
	{
		return FReply::Unhandled();
	}

	float NormU = 0.0f, NormV = 0.0f;
	int32 CssX = 0, CssY = 0;
	ComputeWebCoordinates(MyGeometry, MouseEvent.GetScreenSpacePosition(), NormU, NormV, CssX, CssY);

	const bool bHitUi = Session->EvaluateHitTest(NormU, NormV, GetEffectiveHitTestMode(), CssX, CssY);
	UpdateCursorOverUiState(bHitUi);
	if (!bHitUi)
	{
		return FReply::Unhandled();
	}

	AWVProtocol::EMouseButtonKind Btn;
	if (MapSlateMouseButton(MouseEvent.GetEffectingButton(), Btn))
	{
		Session->SendMouseButton(CssX, CssY, Btn, false, 2, BuildCefMouseModifiers(MouseEvent));
		bMouseCapturedByUi = true;
		return FReply::Handled().CaptureMouse(SharedThis(this));
	}
	return FReply::Handled();
}

FReply SAcceleratedWebView::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (!Session.IsValid())
	{
		return FReply::Unhandled();
	}

	float NormU = 0.0f, NormV = 0.0f;
	int32 CssX = 0, CssY = 0;
	ComputeWebCoordinates(MyGeometry, MouseEvent.GetScreenSpacePosition(), NormU, NormV, CssX, CssY);

	// Dispatch MouseMove immediately via leading-edge throttle (deduplicated against HandlePreProcessMouseMove)
	SubmitOrCoalesceMouseMove(FIntPoint(CssX, CssY), BuildCefMouseModifiers(MouseEvent));

	if (bMouseCapturedByUi)
	{
		return FReply::Handled();
	}

	const bool bHitUi = Session->EvaluateHitTest(NormU, NormV, GetEffectiveHitTestMode(), CssX, CssY);
	UpdateCursorOverUiState(bHitUi);

	// Transparent region -> Unhandled so UE 3D viewport continues receiving hover traces & camera orbit drags!
	return bHitUi ? FReply::Handled() : FReply::Unhandled();
}

void SAcceleratedWebView::OnMouseLeave(const FPointerEvent& /*MouseEvent*/)
{
	bHasPendingMouseMove = false;
	LastSentMouseCssPos = FIntPoint(INT32_MIN, INT32_MIN);
	UpdateCursorOverUiState(false);
	if (Session.IsValid())
	{
		Session->SendMouseLeave();
	}
}

FReply SAcceleratedWebView::OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (!Session.IsValid())
	{
		return FReply::Unhandled();
	}

	float NormU = 0.0f, NormV = 0.0f;
	int32 CssX = 0, CssY = 0;
	ComputeWebCoordinates(MyGeometry, MouseEvent.GetScreenSpacePosition(), NormU, NormV, CssX, CssY);

	const bool bHitUi = Session->EvaluateHitTest(NormU, NormV, GetEffectiveHitTestMode(), CssX, CssY);
	UpdateCursorOverUiState(bHitUi);
	if (!bHitUi)
	{
		// Transparent region -> Unhandled so UE 3D camera zoom works seamlessly!
		return FReply::Unhandled();
	}

	if (bEnableMouseWheel)
	{
		const int32 DeltaY = FMath::RoundToInt(MouseEvent.GetWheelDelta() * 120.0f);
		Session->SendMouseWheel(CssX, CssY, 0, DeltaY, BuildCefMouseModifiers(MouseEvent));
	}
	// Always consume wheel over opaque UI so scrolling over a web panel never zooms the 3D scene!
	return FReply::Handled();
}

FCursorReply SAcceleratedWebView::OnCursorQuery(const FGeometry& MyGeometry, const FPointerEvent& CursorEvent) const
{
	if (!Session.IsValid())
	{
		return FCursorReply::Unhandled();
	}

	if (!bMouseCapturedByUi)
	{
		float NormU = 0.0f, NormV = 0.0f;
		int32 CssX = 0, CssY = 0;
		ComputeWebCoordinates(MyGeometry, CursorEvent.GetScreenSpacePosition(), NormU, NormV, CssX, CssY);
		if (!Session->EvaluateHitTest(NormU, NormV, GetEffectiveHitTestMode(), CssX, CssY))
		{
			return FCursorReply::Unhandled();
		}
	}

	return FCursorReply::Cursor(Session->GetCurrentSlateCursor());
}

FReply SAcceleratedWebView::OnKeyDown(const FGeometry& /*MyGeometry*/, const FKeyEvent& InKeyEvent)
{
	if (!Session.IsValid() || !bEnableKeyboardInput || !bHasKeyboardFocus)
	{
		return FReply::Unhandled();
	}

	if (bAllowDevToolsShortcut && InKeyEvent.GetKey() == EKeys::F12)
	{
		Session->OpenDevTools();
		return FReply::Handled();
	}

	// Do not forward Windows VK_PROCESSKEY (0xE5) while OS IME is intercepting keystrokes
	constexpr uint32 kVkProcessKey = 0xE5;
	if (InKeyEvent.GetKeyCode() == kVkProcessKey)
	{
		return FReply::Handled();
	}

	uint32 Mods = BuildCefInputModifiers(InKeyEvent);
	if (InKeyEvent.IsRepeat())
	{
		Mods |= kCefFlagIsRepeat;
	}
	Session->SendKeyEvent(
		AWVProtocol::KeyEvent_RawKeyDown,
		static_cast<int32>(InKeyEvent.GetKeyCode()),
		0,
		InKeyEvent.GetCharacter(),
		Mods,
		InKeyEvent.IsAltDown());
	return FReply::Handled();
}

FReply SAcceleratedWebView::OnKeyUp(const FGeometry& /*MyGeometry*/, const FKeyEvent& InKeyEvent)
{
	if (!Session.IsValid() || !bEnableKeyboardInput || !bHasKeyboardFocus)
	{
		return FReply::Unhandled();
	}

	Session->SendKeyEvent(
		AWVProtocol::KeyEvent_KeyUp,
		static_cast<int32>(InKeyEvent.GetKeyCode()),
		0,
		InKeyEvent.GetCharacter(),
		BuildCefInputModifiers(InKeyEvent),
		InKeyEvent.IsAltDown());
	return FReply::Handled();
}

FReply SAcceleratedWebView::OnKeyChar(const FGeometry& /*MyGeometry*/, const FCharacterEvent& InCharacterEvent)
{
	if (!Session.IsValid() || !bEnableKeyboardInput || !bHasKeyboardFocus)
	{
		return FReply::Unhandled();
	}

	// While Slate IME is actively composing CJK text, ITextInputMethodContext drives ImeSetComposition / ImeCommitText;
	// suppress duplicate KeyEvent_Char forwarding to prevent double characters.
	if (ImeHandler.IsValid() && ImeHandler->IsComposing())
	{
		return FReply::Handled();
	}

	const uint32 Ch = static_cast<uint32>(InCharacterEvent.GetCharacter());
	Session->SendKeyEvent(
		AWVProtocol::KeyEvent_Char,
		static_cast<int32>(Ch),
		0,
		Ch,
		BuildCefInputModifiers(InCharacterEvent),
		InCharacterEvent.IsAltDown());
	return FReply::Handled();
}
