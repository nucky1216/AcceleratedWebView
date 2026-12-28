// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GenericPlatform/ITextInputMethodSystem.h"
#include "Layout/Geometry.h"

class FAcceleratedWebViewSession;
class SWidget;
class SWindow;
class FAcceleratedWebViewImeHandler;

/**
 * Slate ITextInputMethodContext implementation backed by out-of-process CEF 128 IME IPC.
 * Modeled on UE 5.8 FCEFTextInputMethodContext with accurate DPI-scaled candidate window positioning
 * and initial focused-element bounds fallback so CJK candidate lists never jump to screen origin.
 */
class FAcceleratedWebViewTextInputMethodContext final : public ITextInputMethodContext
{
public:
	static TSharedRef<FAcceleratedWebViewTextInputMethodContext> Create(const TSharedRef<FAcceleratedWebViewImeHandler>& InOwner);
	virtual ~FAcceleratedWebViewTextInputMethodContext() override = default;

	void AbortComposition();
	bool UpdateCachedGeometry(const FGeometry& AllottedGeometry);
	bool UpdateCachedSlateWindow();
	bool UpdateFocusedElementBounds(const FIntRect& InElementBounds);
	bool HandleCefCompositionRangeChanged(uint32 SelectionFrom, uint32 SelectionTo, const TArray<FIntRect>& CharacterBounds);
	bool HandleCefTextSelectionChanged(uint32 SelectionFrom, uint32 SelectionTo);

	//~ ITextInputMethodContext interface
	virtual bool IsComposing() override { return bIsComposing; }
	virtual bool IsReadOnly() override { return false; }
	virtual uint32 GetTextLength() override;
	virtual void GetSelectionRange(uint32& BeginIndex, uint32& Length, ECaretPosition& CaretPosition) override;
	virtual void SetSelectionRange(const uint32 BeginIndex, const uint32 Length, const ECaretPosition CaretPosition) override;
	virtual void GetTextInRange(const uint32 BeginIndex, const uint32 Length, FString& OutString) override;
	virtual void SetTextInRange(const uint32 BeginIndex, const uint32 Length, const FString& InString) override;
	virtual int32 GetCharacterIndexFromPoint(const FVector2D& Point) override;
	virtual bool GetTextBounds(const uint32 BeginIndex, const uint32 Length, FVector2D& Position, FVector2D& Size) override;
	virtual void GetScreenBounds(FVector2D& Position, FVector2D& Size) override;
	virtual TSharedPtr<FGenericWindow> GetWindow() override;
	virtual void BeginComposition() override;
	virtual void UpdateCompositionRange(const int32 InBeginIndex, const uint32 InLength) override;
	virtual void EndComposition() override;

private:
	explicit FAcceleratedWebViewTextInputMethodContext(const TSharedRef<FAcceleratedWebViewImeHandler>& InOwner);
	void ResetComposition();

private:
	TWeakPtr<FAcceleratedWebViewImeHandler> OwnerWeak;
	TWeakPtr<SWindow> CachedSlateWindow;

	FGeometry CachedGeometry;
	bool bHasCachedGeometry = false;

	bool bIsComposing = false;
	uint32 CompositionBeginIndex = 0;
	uint32 SelectionRangeBeginIndex = 0;
	uint32 SelectionRangeLength = 0;
	ECaretPosition SelectionCaretPosition = ECaretPosition::Ending;

	/** Full IME sequence since focusing / clicking inside the text field (matches UE 5.8 fix). */
	FString CompositionSequence;
	/** Active uncommitted composition text currently underlined in Chromium. */
	FString CompositionString;

	/** Per-character bounding rects in CSS/DIP coordinates reported by CEF OnImeCompositionRangeChanged. */
	TArray<FIntRect> CefCompositionBounds;
	/** Bounding rect of the focused editable DOM element in CSS/DIP coordinates for first-keystroke candidate placement. */
	FIntRect FocusedElementBounds = FIntRect(0, 0, 0, 0);
};

/**
 * Modular Slate IME lifecycle manager owned by SAcceleratedWebView.
 * Bridges Slate ITextInputMethodSystem with out-of-process CEF 128 Host sessions.
 */
class FAcceleratedWebViewImeHandler final : public TSharedFromThis<FAcceleratedWebViewImeHandler>
{
public:
	explicit FAcceleratedWebViewImeHandler(const TSharedRef<SWidget>& InOwnerWidget);
	~FAcceleratedWebViewImeHandler();

	void BindInputMethodSystem(ITextInputMethodSystem* InTextInputMethodSystem);
	void UnbindInputMethodSystem();

	void SetSession(TSharedPtr<FAcceleratedWebViewSession> InSession);
	void SetFocus(bool bInHasFocus);
	void UpdateCachedGeometry(const FGeometry& AllottedGeometry);

	void HandleImeFocusChanged(bool bIsEditable, const FIntRect& ElementBounds);
	void HandleImeCompositionRangeChanged(uint32 SelectionFrom, uint32 SelectionTo, const TArray<FIntRect>& CharacterBounds);
	void HandleImeTextSelectionChanged(uint32 SelectionFrom, uint32 SelectionTo);

	bool IsComposing() const;
	bool IsContextActive() const;

	TSharedPtr<FAcceleratedWebViewSession> GetSession() const { return SessionWeak.Pin(); }
	TSharedPtr<SWidget> GetOwnerWidget() const { return OwnerWidgetWeak.Pin(); }

	/** Exposed for unit tests inspecting Slate IME context behavior directly. */
	TSharedPtr<FAcceleratedWebViewTextInputMethodContext> GetOrCreateContextForTest();

private:
	void EnsureContextRegistered();
	void ActivateContext();
	void DeactivateContext();
	void DestroyContext();

private:
	TWeakPtr<SWidget> OwnerWidgetWeak;
	TWeakPtr<FAcceleratedWebViewSession> SessionWeak;
	ITextInputMethodSystem* TextInputMethodSystem = nullptr;

	TSharedPtr<FAcceleratedWebViewTextInputMethodContext> TextInputMethodContext;
	TSharedPtr<ITextInputMethodChangeNotifier> TextInputMethodChangeNotifier;

	FGeometry LastAllottedGeometry;
	bool bHasLastGeometry = false;
	bool bHasFocus = false;
	bool bEditableElementFocused = false;
};
