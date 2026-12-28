// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewImeHandler.h"
#include "AcceleratedWebViewHostClient.h"

#include "Framework/Application/SlateApplication.h"
#include "Widgets/SWidget.h"
#include "Widgets/SWindow.h"

// ---------------------------------------------------------------------------
// FAcceleratedWebViewTextInputMethodContext
// ---------------------------------------------------------------------------

TSharedRef<FAcceleratedWebViewTextInputMethodContext> FAcceleratedWebViewTextInputMethodContext::Create(
	const TSharedRef<FAcceleratedWebViewImeHandler>& InOwner)
{
	return MakeShareable(new FAcceleratedWebViewTextInputMethodContext(InOwner));
}

FAcceleratedWebViewTextInputMethodContext::FAcceleratedWebViewTextInputMethodContext(
	const TSharedRef<FAcceleratedWebViewImeHandler>& InOwner)
	: OwnerWeak(InOwner)
{
}

void FAcceleratedWebViewTextInputMethodContext::AbortComposition()
{
	bIsComposing = false;
	if (TSharedPtr<FAcceleratedWebViewImeHandler> Owner = OwnerWeak.Pin())
	{
		if (TSharedPtr<FAcceleratedWebViewSession> Session = Owner->GetSession())
		{
			Session->SendImeCancelComposition();
		}
	}
	ResetComposition();
}

bool FAcceleratedWebViewTextInputMethodContext::UpdateCachedGeometry(const FGeometry& AllottedGeometry)
{
	if (!bHasCachedGeometry || CachedGeometry != AllottedGeometry)
	{
		CachedGeometry = AllottedGeometry;
		bHasCachedGeometry = true;
		return true;
	}
	return false;
}

bool FAcceleratedWebViewTextInputMethodContext::UpdateCachedSlateWindow()
{
	if (!FSlateApplication::IsInitialized())
	{
		return false;
	}

	TSharedPtr<FAcceleratedWebViewImeHandler> Owner = OwnerWeak.Pin();
	TSharedPtr<SWidget> Widget = Owner.IsValid() ? Owner->GetOwnerWidget() : nullptr;
	if (!Widget.IsValid())
	{
		return false;
	}

	TWeakPtr<SWindow> OldWindow = CachedSlateWindow;
	CachedSlateWindow = FSlateApplication::Get().FindWidgetWindow(Widget.ToSharedRef());
	return OldWindow != CachedSlateWindow;
}

bool FAcceleratedWebViewTextInputMethodContext::UpdateFocusedElementBounds(const FIntRect& InElementBounds)
{
	if (FocusedElementBounds != InElementBounds)
	{
		FocusedElementBounds = InElementBounds;
		return true;
	}
	return false;
}

bool FAcceleratedWebViewTextInputMethodContext::HandleCefCompositionRangeChanged(
	uint32 /*SelectionFrom*/,
	uint32 /*SelectionTo*/,
	const TArray<FIntRect>& CharacterBounds)
{
	if (bIsComposing && CefCompositionBounds != CharacterBounds)
	{
		CefCompositionBounds = CharacterBounds;
		return true;
	}
	return false;
}

bool FAcceleratedWebViewTextInputMethodContext::HandleCefTextSelectionChanged(uint32 SelectionFrom, uint32 SelectionTo)
{
	// Ignore caret movement triggered by ongoing composition itself; reset sequence when user clicks elsewhere.
	if (bIsComposing &&
		(SelectionRangeBeginIndex == SelectionFrom ||
		 SelectionRangeBeginIndex == (SelectionFrom + static_cast<uint32>(CompositionString.Len()))))
	{
		return false;
	}

	SelectionRangeBeginIndex = SelectionFrom;
	SelectionRangeLength = (SelectionTo >= SelectionFrom) ? (SelectionTo - SelectionFrom) : 0u;
	CompositionBeginIndex = SelectionRangeBeginIndex;
	CompositionSequence.Empty();
	return bIsComposing;
}

uint32 FAcceleratedWebViewTextInputMethodContext::GetTextLength()
{
	return static_cast<uint32>(CompositionSequence.Len());
}

void FAcceleratedWebViewTextInputMethodContext::GetSelectionRange(uint32& BeginIndex, uint32& Length, ECaretPosition& CaretPosition)
{
	BeginIndex = (SelectionRangeBeginIndex >= CompositionBeginIndex) ? (SelectionRangeBeginIndex - CompositionBeginIndex) : 0u;
	Length = SelectionRangeLength;
	CaretPosition = SelectionCaretPosition;
}

void FAcceleratedWebViewTextInputMethodContext::SetSelectionRange(const uint32 BeginIndex, const uint32 Length, const ECaretPosition CaretPosition)
{
	SelectionRangeBeginIndex = BeginIndex + CompositionBeginIndex;
	SelectionRangeLength = Length;
	SelectionCaretPosition = CaretPosition;
}

void FAcceleratedWebViewTextInputMethodContext::GetTextInRange(const uint32 BeginIndex, const uint32 Length, FString& OutString)
{
	const int32 SafeBegin = FMath::Clamp(static_cast<int32>(BeginIndex), 0, CompositionSequence.Len());
	const int32 SafeLen = FMath::Clamp(static_cast<int32>(Length), 0, CompositionSequence.Len() - SafeBegin);
	OutString = CompositionSequence.Mid(SafeBegin, SafeLen);
}

void FAcceleratedWebViewTextInputMethodContext::SetTextInRange(const uint32 BeginIndex, const uint32 Length, const FString& InString)
{
	const int32 SafeBegin = FMath::Clamp(static_cast<int32>(BeginIndex), 0, CompositionSequence.Len());
	const int32 SafeEnd = FMath::Clamp(static_cast<int32>(BeginIndex + Length), SafeBegin, CompositionSequence.Len());

	FString NewSequence;
	NewSequence.Reserve(SafeBegin + InString.Len() + (CompositionSequence.Len() - SafeEnd));
	if (SafeBegin > 0)
	{
		NewSequence.Append(CompositionSequence.Left(SafeBegin));
	}
	NewSequence.Append(InString);
	if (SafeEnd < CompositionSequence.Len())
	{
		NewSequence.Append(CompositionSequence.Mid(SafeEnd));
	}

	CompositionSequence = MoveTemp(NewSequence);
	CompositionString = InString;

	if (TSharedPtr<FAcceleratedWebViewImeHandler> Owner = OwnerWeak.Pin())
	{
		if (TSharedPtr<FAcceleratedWebViewSession> Session = Owner->GetSession())
		{
			Session->SendImeSetComposition(CompositionString, 0u, static_cast<uint32>(CompositionString.Len()));
		}
	}
}

int32 FAcceleratedWebViewTextInputMethodContext::GetCharacterIndexFromPoint(const FVector2D& Point)
{
	if (!bHasCachedGeometry)
	{
		return INDEX_NONE;
	}

	const FVector2D LocalPoint = CachedGeometry.AbsoluteToLocal(Point);
	const FIntPoint CssPoint(FMath::RoundToInt(LocalPoint.X), FMath::RoundToInt(LocalPoint.Y));

	for (int32 CharIdx = 0; CharIdx < CefCompositionBounds.Num(); ++CharIdx)
	{
		if (CefCompositionBounds[CharIdx].Contains(CssPoint))
		{
			return CharIdx;
		}
	}
	return INDEX_NONE;
}

bool FAcceleratedWebViewTextInputMethodContext::GetTextBounds(const uint32 BeginIndex, const uint32 Length, FVector2D& Position, FVector2D& Size)
{
	if (!bHasCachedGeometry)
	{
		Position = FVector2D::ZeroVector;
		Size = FVector2D::ZeroVector;
		return true;
	}

	const int32 StartIdx = static_cast<int32>(BeginIndex);
	const int32 EndIdx = static_cast<int32>(BeginIndex + Length);
	if (CefCompositionBounds.Num() > 0 && StartIdx >= 0 && EndIdx <= CefCompositionBounds.Num() && EndIdx > StartIdx)
	{
		FVector2D LocalMin(FLT_MAX, FLT_MAX);
		FVector2D LocalMax(-FLT_MAX, -FLT_MAX);
		for (int32 i = StartIdx; i < EndIdx; ++i)
		{
			const FIntRect& R = CefCompositionBounds[i];
			LocalMin.X = FMath::Min(LocalMin.X, static_cast<double>(R.Min.X));
			LocalMin.Y = FMath::Min(LocalMin.Y, static_cast<double>(R.Min.Y));
			LocalMax.X = FMath::Max(LocalMax.X, static_cast<double>(R.Max.X));
			LocalMax.Y = FMath::Max(LocalMax.Y, static_cast<double>(R.Max.Y));
		}

		Position = CachedGeometry.LocalToAbsolute(LocalMin);
		const FVector2D AbsMax = CachedGeometry.LocalToAbsolute(LocalMax);
		Size = AbsMax - Position;
		return false; // Not clipped
	}

	if (CefCompositionBounds.Num() > 0)
	{
		const FIntRect& First = CefCompositionBounds[0];
		Position = CachedGeometry.LocalToAbsolute(FVector2D(First.Min.X, First.Min.Y));
		const FVector2D AbsMax = CachedGeometry.LocalToAbsolute(FVector2D(First.Max.X, First.Max.Y));
		Size = AbsMax - Position;
		return false;
	}

	// Fallback before first CEF composition bounds arrive: anchor IME candidate list directly at the focused DOM input!
	if (FocusedElementBounds.Width() > 0 && FocusedElementBounds.Height() > 0)
	{
		Position = CachedGeometry.LocalToAbsolute(FVector2D(FocusedElementBounds.Min.X, FocusedElementBounds.Min.Y));
		const FVector2D AbsMax = CachedGeometry.LocalToAbsolute(FVector2D(FocusedElementBounds.Max.X, FocusedElementBounds.Max.Y));
		Size = AbsMax - Position;
		return false;
	}

	GetScreenBounds(Position, Size);
	return true;
}

void FAcceleratedWebViewTextInputMethodContext::GetScreenBounds(FVector2D& Position, FVector2D& Size)
{
	if (!bHasCachedGeometry)
	{
		Position = FVector2D::ZeroVector;
		Size = FVector2D::ZeroVector;
		return;
	}
	Position = CachedGeometry.GetAccumulatedRenderTransform().GetTranslation();
	Size = TransformVector(CachedGeometry.GetAccumulatedRenderTransform(), CachedGeometry.GetLocalSize());
}

TSharedPtr<FGenericWindow> FAcceleratedWebViewTextInputMethodContext::GetWindow()
{
	if (!CachedSlateWindow.IsValid())
	{
		UpdateCachedSlateWindow();
	}
	const TSharedPtr<SWindow> SlateWindow = CachedSlateWindow.Pin();
	return SlateWindow.IsValid() ? SlateWindow->GetNativeWindow() : nullptr;
}

void FAcceleratedWebViewTextInputMethodContext::BeginComposition()
{
	bIsComposing = true;
}

void FAcceleratedWebViewTextInputMethodContext::UpdateCompositionRange(const int32 /*InBeginIndex*/, const uint32 /*InLength*/)
{
}

void FAcceleratedWebViewTextInputMethodContext::EndComposition()
{
	if (bIsComposing)
	{
		bIsComposing = false;
		if (TSharedPtr<FAcceleratedWebViewImeHandler> Owner = OwnerWeak.Pin())
		{
			if (TSharedPtr<FAcceleratedWebViewSession> Session = Owner->GetSession())
			{
				if (!CompositionString.IsEmpty())
				{
					Session->SendImeCommitText(CompositionString);
				}
				else
				{
					Session->SendImeCancelComposition();
				}
			}
		}
		ResetComposition();
	}
}

void FAcceleratedWebViewTextInputMethodContext::ResetComposition()
{
	CompositionString.Empty();
	CefCompositionBounds.Reset();
}

// ---------------------------------------------------------------------------
// FAcceleratedWebViewImeHandler
// ---------------------------------------------------------------------------

FAcceleratedWebViewImeHandler::FAcceleratedWebViewImeHandler(const TSharedRef<SWidget>& InOwnerWidget)
	: OwnerWidgetWeak(InOwnerWidget)
{
}

FAcceleratedWebViewImeHandler::~FAcceleratedWebViewImeHandler()
{
	UnbindInputMethodSystem();
}

void FAcceleratedWebViewImeHandler::BindInputMethodSystem(ITextInputMethodSystem* InTextInputMethodSystem)
{
	if (TextInputMethodSystem == InTextInputMethodSystem)
	{
		return;
	}

	UnbindInputMethodSystem();
	TextInputMethodSystem = InTextInputMethodSystem;
	if (TextInputMethodSystem && bHasFocus && bEditableElementFocused)
	{
		ActivateContext();
	}
}

void FAcceleratedWebViewImeHandler::UnbindInputMethodSystem()
{
	if (TextInputMethodContext.IsValid())
	{
		DestroyContext();
	}
	TextInputMethodSystem = nullptr;
}

void FAcceleratedWebViewImeHandler::SetSession(TSharedPtr<FAcceleratedWebViewSession> InSession)
{
	if (TextInputMethodContext.IsValid() && TextInputMethodContext->IsComposing())
	{
		TextInputMethodContext->AbortComposition();
	}
	SessionWeak = InSession;
	bEditableElementFocused = false;
	DeactivateContext();
}

void FAcceleratedWebViewImeHandler::SetFocus(bool bInHasFocus)
{
	if (bHasFocus == bInHasFocus)
	{
		return;
	}

	bHasFocus = bInHasFocus;
	if (!bHasFocus)
	{
		DeactivateContext();
	}
	else if (bEditableElementFocused)
	{
		ActivateContext();
	}
}

void FAcceleratedWebViewImeHandler::UpdateCachedGeometry(const FGeometry& AllottedGeometry)
{
	LastAllottedGeometry = AllottedGeometry;
	bHasLastGeometry = true;

	if (TextInputMethodContext.IsValid())
	{
		const bool bGeomChanged = TextInputMethodContext->UpdateCachedGeometry(AllottedGeometry);
		const bool bWinChanged = TextInputMethodContext->UpdateCachedSlateWindow();
		if ((bGeomChanged || bWinChanged) && TextInputMethodChangeNotifier.IsValid())
		{
			TextInputMethodChangeNotifier->NotifyLayoutChanged(ITextInputMethodChangeNotifier::ELayoutChangeType::Changed);
		}
	}
}

void FAcceleratedWebViewImeHandler::HandleImeFocusChanged(bool bIsEditable, const FIntRect& ElementBounds)
{
	bEditableElementFocused = bIsEditable;
	if (bIsEditable)
	{
		EnsureContextRegistered();
		if (TextInputMethodContext.IsValid())
		{
			const bool bBoundsChanged = TextInputMethodContext->UpdateFocusedElementBounds(ElementBounds);
			if (bBoundsChanged && TextInputMethodChangeNotifier.IsValid())
			{
				TextInputMethodChangeNotifier->NotifyLayoutChanged(ITextInputMethodChangeNotifier::ELayoutChangeType::Changed);
			}
		}
		if (bHasFocus)
		{
			ActivateContext();
		}
	}
	else
	{
		DeactivateContext();
	}
}

void FAcceleratedWebViewImeHandler::HandleImeCompositionRangeChanged(
	uint32 SelectionFrom,
	uint32 SelectionTo,
	const TArray<FIntRect>& CharacterBounds)
{
	if (TextInputMethodContext.IsValid() &&
		TextInputMethodContext->HandleCefCompositionRangeChanged(SelectionFrom, SelectionTo, CharacterBounds))
	{
		if (TextInputMethodChangeNotifier.IsValid())
		{
			TextInputMethodChangeNotifier->NotifyLayoutChanged(ITextInputMethodChangeNotifier::ELayoutChangeType::Changed);
		}
	}
}

void FAcceleratedWebViewImeHandler::HandleImeTextSelectionChanged(uint32 SelectionFrom, uint32 SelectionTo)
{
	if (TextInputMethodContext.IsValid() &&
		TextInputMethodContext->HandleCefTextSelectionChanged(SelectionFrom, SelectionTo))
	{
		if (TextInputMethodChangeNotifier.IsValid())
		{
			TextInputMethodChangeNotifier->NotifySelectionChanged();
		}
	}
}

bool FAcceleratedWebViewImeHandler::IsComposing() const
{
	return TextInputMethodContext.IsValid() && TextInputMethodContext->IsComposing();
}

bool FAcceleratedWebViewImeHandler::IsContextActive() const
{
	return TextInputMethodSystem != nullptr &&
		TextInputMethodContext.IsValid() &&
		TextInputMethodSystem->IsActiveContext(TextInputMethodContext.ToSharedRef());
}

TSharedPtr<FAcceleratedWebViewTextInputMethodContext> FAcceleratedWebViewImeHandler::GetOrCreateContextForTest()
{
	if (!TextInputMethodContext.IsValid())
	{
		TextInputMethodContext = FAcceleratedWebViewTextInputMethodContext::Create(SharedThis(this));
		if (bHasLastGeometry)
		{
			TextInputMethodContext->UpdateCachedGeometry(LastAllottedGeometry);
		}
	}
	return TextInputMethodContext;
}

void FAcceleratedWebViewImeHandler::EnsureContextRegistered()
{
	if (!TextInputMethodSystem)
	{
		return;
	}
	if (!TextInputMethodContext.IsValid())
	{
		TextInputMethodContext = FAcceleratedWebViewTextInputMethodContext::Create(SharedThis(this));
		if (bHasLastGeometry)
		{
			TextInputMethodContext->UpdateCachedGeometry(LastAllottedGeometry);
		}
		TextInputMethodContext->UpdateCachedSlateWindow();
		TextInputMethodChangeNotifier = TextInputMethodSystem->RegisterContext(TextInputMethodContext.ToSharedRef());
		if (TextInputMethodChangeNotifier.IsValid())
		{
			TextInputMethodChangeNotifier->NotifyLayoutChanged(ITextInputMethodChangeNotifier::ELayoutChangeType::Created);
		}
	}
}

void FAcceleratedWebViewImeHandler::ActivateContext()
{
	if (!TextInputMethodSystem)
	{
		return;
	}
	EnsureContextRegistered();
	if (!TextInputMethodContext.IsValid())
	{
		return;
	}
	TextInputMethodContext->UpdateCachedSlateWindow();
	TSharedRef<FAcceleratedWebViewTextInputMethodContext> CtxRef = TextInputMethodContext.ToSharedRef();
	if (!TextInputMethodSystem->IsActiveContext(CtxRef))
	{
		TextInputMethodSystem->ActivateContext(CtxRef);
	}
}

void FAcceleratedWebViewImeHandler::DeactivateContext()
{
	if (!TextInputMethodSystem || !TextInputMethodContext.IsValid())
	{
		return;
	}
	TSharedRef<FAcceleratedWebViewTextInputMethodContext> CtxRef = TextInputMethodContext.ToSharedRef();
	if (TextInputMethodSystem->IsActiveContext(CtxRef))
	{
		if (CtxRef->IsComposing())
		{
			CtxRef->AbortComposition();
			if (TextInputMethodChangeNotifier.IsValid())
			{
				TextInputMethodChangeNotifier->CancelComposition();
			}
		}
		TextInputMethodSystem->DeactivateContext(CtxRef);
	}
}

void FAcceleratedWebViewImeHandler::DestroyContext()
{
	if (!TextInputMethodContext.IsValid())
	{
		return;
	}
	if (TextInputMethodSystem)
	{
		DeactivateContext();
		TextInputMethodSystem->UnregisterContext(TextInputMethodContext.ToSharedRef());
	}
	TextInputMethodChangeNotifier.Reset();
	TextInputMethodContext.Reset();
}
