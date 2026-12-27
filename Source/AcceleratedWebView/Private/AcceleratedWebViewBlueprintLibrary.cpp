// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewBlueprintLibrary.h"
#include "AcceleratedWebViewWidget.h"
#include "AcceleratedWebViewModule.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Engine/Engine.h"
#include "Engine/World.h"

UAcceleratedWebView* UAcceleratedWebViewBlueprintLibrary::CreateFullscreenWebView(
	UObject* WorldContextObject,
	const FString& InitialURL,
	UUserWidget*& OutContainerWidget,
	int32 ZOrder,
	EWebViewHitTestMode HitTestMode,
	float WebRenderScale,
	int32 TargetFrameRate)
{
	OutContainerWidget = nullptr;
	if (!WorldContextObject || !GEngine)
	{
		UE_LOG(LogAcceleratedWebView, Warning, TEXT("CreateFullscreenWebView failed: invalid WorldContextObject."));
		return nullptr;
	}

	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	if (!World)
	{
		return nullptr;
	}

	UUserWidget* ContainerWidget = CreateWidget<UUserWidget>(World, UUserWidget::StaticClass());
	if (!ContainerWidget || !ContainerWidget->WidgetTree)
	{
		UE_LOG(LogAcceleratedWebView, Error, TEXT("CreateFullscreenWebView failed: could not allocate UUserWidget container."));
		return nullptr;
	}

	UCanvasPanel* RootCanvas = ContainerWidget->WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("AWV_FullscreenCanvas"));
	RootCanvas->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	ContainerWidget->WidgetTree->RootWidget = RootCanvas;

	UAcceleratedWebView* WebView = ContainerWidget->WidgetTree->ConstructWidget<UAcceleratedWebView>(UAcceleratedWebView::StaticClass(), TEXT("AWV_FullscreenWebView"));
	WebView->InitialURL = InitialURL.IsEmpty() ? GetDefaultLocalDashboardURL() : InitialURL;
	WebView->InitialHTML.Empty();
	WebView->bTransparentBackground = true;
	WebView->HitTestMode = HitTestMode;
	WebView->WebRenderScale = FMath::Clamp(WebRenderScale, 0.25f, 2.0f);
	WebView->TargetFrameRate = FMath::Clamp(TargetFrameRate, 15, 240);
	WebView->SetVisibility(ESlateVisibility::Visible);

	if (UCanvasPanelSlot* CanvasSlot = RootCanvas->AddChildToCanvas(WebView))
	{
		CanvasSlot->SetAnchors(FAnchors(0.0f, 0.0f, 1.0f, 1.0f));
		CanvasSlot->SetOffsets(FMargin(0.0f));
	}

	ContainerWidget->AddToViewport(ZOrder);
	OutContainerWidget = ContainerWidget;
	return WebView;
}

FString UAcceleratedWebViewBlueprintLibrary::GetDefaultLocalDashboardURL(int32 Port)
{
	return FString::Printf(TEXT("http://127.0.0.1:%d/"), FMath::Clamp(Port, 1, 65535));
}
