// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SLeafWidget.h"
#include "Styling/SlateBrush.h"
#include "AcceleratedWebViewTypes.h"

class FAcceleratedWebViewSession;
class UAcceleratedWebViewTexture;
class FAwvInputPreProcessor;
class FAcceleratedWebViewImeHandler;

DECLARE_DELEGATE_OneParam(FAwvOnHitTestStateChanged, bool /*bIsPointerOverUi*/);

/**
 * High-performance Slate widget presenting a zero-copy GPU shared-texture WebView
 * with O(1) synchronous transparent click-through (Alpha bitmask + CSS pointer-events)
 * and per-frame MouseMove coalescing for smooth 4K interaction.
 */
class ACCELERATEDWEBVIEW_API SAcceleratedWebView : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SAcceleratedWebView)
		: _Texture(nullptr)
		, _HitTestMode(EWebViewHitTestMode::AlphaAndCssHybrid)
		, _WebRenderScale(1.0f)
		, _bTransparentBackground(true)
		, _bEnableMouseTransparency(true)
		, _bEnableKeyboardInput(true)
		, _bEnableMouseWheel(true)
		, _bAllowDevToolsShortcut(true)
		, _bDesignTimePreview(false)
	{}
		SLATE_ARGUMENT(UAcceleratedWebViewTexture*, Texture)
		SLATE_ARGUMENT(TSharedPtr<FAcceleratedWebViewSession>, Session)
		SLATE_ARGUMENT(EWebViewHitTestMode, HitTestMode)
		SLATE_ARGUMENT(float, WebRenderScale)
		SLATE_ARGUMENT(bool, bTransparentBackground)
		SLATE_ARGUMENT(bool, bEnableMouseTransparency)
		SLATE_ARGUMENT(bool, bEnableKeyboardInput)
		SLATE_ARGUMENT(bool, bEnableMouseWheel)
		SLATE_ARGUMENT(bool, bAllowDevToolsShortcut)
		SLATE_ARGUMENT(bool, bDesignTimePreview)
		SLATE_EVENT(FAwvOnHitTestStateChanged, OnHitTestStateChanged)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SAcceleratedWebView() override;

	void SetSession(TSharedPtr<FAcceleratedWebViewSession> InSession);
	void SetTexture(UAcceleratedWebViewTexture* InTexture);
	void SetHitTestMode(EWebViewHitTestMode NewMode) { HitTestMode = NewMode; }
	void SetMouseTransparencyEnabled(bool bInEnable);
	void SetKeyboardInputEnabled(bool bInEnable) { bEnableKeyboardInput = bInEnable; }
	void SetMouseWheelEnabled(bool bInEnable) { bEnableMouseWheel = bInEnable; }
	void SetAllowDevToolsShortcut(bool bInAllow) { bAllowDevToolsShortcut = bInAllow; }
	void SetWebRenderScale(float NewScale);
	void SetTransparentBackground(bool bInTransparent) { bTransparentBackground = bInTransparent; }
	bool IsCursorOverOpaqueUi() const { return bCursorOverOpaqueUi; }

	/** Pure unit-testable helper for MouseMove coalescing queue. */
	static bool CoalesceMouseMove(bool& bInOutHasPending, FIntPoint& InOutPos, uint32& InOutMods, FIntPoint NewPos, uint32 NewMods);

	/** Pure unit-testable helper: converts OnPaint's window-local AllottedGeometry into virtual-desktop space. */
	static FGeometry ConvertPaintGeometryToDesktop(const FGeometry& PaintGeometry, const FVector2D& WindowToDesktopOffset);

	/** Pure unit-testable helper: maps a virtual-desktop pointer position to normalized UV and CSS logical coordinates. */
	static void ComputeWebCoordinates(const FGeometry& DesktopGeometry, const FVector2D& ScreenSpacePos, float& OutNormU, float& OutNormV, int32& OutCssX, int32& OutCssY);

	//~ SWidget interface
	virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override;
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
	virtual int32 OnPaint(
		const FPaintArgs& Args,
		const FGeometry& AllottedGeometry,
		const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements,
		int32 LayerId,
		const FWidgetStyle& InWidgetStyle,
		bool bParentEnabled) const override;

	virtual bool SupportsKeyboardFocus() const override { return bEnableKeyboardInput; }
	virtual FReply OnFocusReceived(const FGeometry& MyGeometry, const FFocusEvent& InFocusEvent) override;
	virtual void OnFocusLost(const FFocusEvent& InFocusEvent) override;

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FCursorReply OnCursorQuery(const FGeometry& MyGeometry, const FPointerEvent& CursorEvent) const override;

	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	virtual FReply OnKeyUp(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	virtual FReply OnKeyChar(const FGeometry& MyGeometry, const FCharacterEvent& InCharacterEvent) override;

private:
	EWebViewHitTestMode GetEffectiveHitTestMode() const;
	uint32 BuildCefInputModifiers(const FInputEvent& InputEvent) const;
	uint32 BuildCefMouseModifiers(const FPointerEvent& MouseEvent) const;
	void UpdateCursorOverUiState(bool bNewOverUi);
	bool IsPointerTargetingThisWebViewWindow(const FVector2D& ScreenSpacePos) const;
	void UpdateDynamicPassthroughVisibility(const FVector2D& ScreenSpacePos, const FPointerEvent* OptionalMouseEvent, bool bAllowSceneDragLatch);
	bool HandlePreProcessMouseMove(const FPointerEvent& MouseEvent);
	bool HandlePreProcessMouseDown(const FPointerEvent& MouseEvent);
	bool HandlePreProcessMouseUp(const FPointerEvent& MouseEvent);
	bool HandlePreProcessMouseWheel(const FPointerEvent& WheelEvent);

	void BindSessionImeDelegates();
	void UnbindSessionImeDelegates();
	void SubmitOrCoalesceMouseMove(const FIntPoint& CssPos, uint32 CefMods);
	void FlushPendingMouseMoveIfNeeded();

	friend class FAwvInputPreProcessor;

private:
	TSharedPtr<FAcceleratedWebViewSession> Session;
	TSharedPtr<FAwvInputPreProcessor> InputPreProcessor;
	TSharedPtr<FAcceleratedWebViewImeHandler> ImeHandler;
	TWeakObjectPtr<UAcceleratedWebViewTexture> TextureWeak;
	FSlateBrush WebBrush;
	/** Always stored in virtual-desktop (screen) space so hit-testing & IME align across secondary monitors and windowed mode. */
	mutable FGeometry CachedDesktopGeometry;
	mutable TWeakPtr<SWindow> CachedOwnerWindow;
	mutable uint64 LastActiveFrameCounter = 0;
	mutable bool bHasCachedDesktopGeometry = false;

	EWebViewHitTestMode HitTestMode = EWebViewHitTestMode::AlphaAndCssHybrid;
	float WebRenderScale = 1.0f;
	bool bTransparentBackground = true;
	bool bEnableMouseTransparency = true;
	bool bEnableKeyboardInput = true;
	bool bEnableMouseWheel = true;
	bool bAllowDevToolsShortcut = true;
	bool bDesignTimePreview = false;

	FIntPoint LastSentPhysicalSize = FIntPoint::ZeroValue;
	float LastSentDeviceScale = 1.0f;

	// Mouse hit-test & drag latch state
	bool bMouseCapturedByUi = false;
	bool bFastFlickHandledDown = false;
	bool bCursorOverOpaqueUi = false;
	bool bHasKeyboardFocus = false;

	// Leading-edge + coalescing MouseMove buffer (0ms immediate dispatch on first move; throttles 1000Hz floods to <=250Hz)
	bool bHasPendingMouseMove = false;
	FIntPoint PendingMouseCssPos = FIntPoint::ZeroValue;
	uint32 PendingMouseModifiers = 0;
	FIntPoint LastSentMouseCssPos = FIntPoint(INT32_MIN, INT32_MIN);
	uint32 LastSentMouseModifiers = 0;
	double LastMouseMoveSentTimeSec = 0.0;

	FAwvOnHitTestStateChanged OnHitTestStateChanged;
};
