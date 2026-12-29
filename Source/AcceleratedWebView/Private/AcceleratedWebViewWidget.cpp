// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewWidget.h"
#include "AcceleratedWebViewHostClient.h"
#include "AcceleratedWebViewModule.h"
#include "AcceleratedWebViewSettings.h"
#include "AcceleratedWebViewSubsystem.h"
#include "AcceleratedWebViewTexture.h"
#include "SAcceleratedWebView.h"

#include "Engine/Engine.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"

#define LOCTEXT_NAMESPACE "AcceleratedWebView"

UAcceleratedWebView::UAcceleratedWebView(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bIsVariable = true;
	SetVisibility(ESlateVisibility::Visible);
}

FString UAcceleratedWebView::GetBuiltInDemoPageURL()
{
	if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("AcceleratedWebView")))
	{
		FString FullPath = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(Plugin->GetBaseDir(), TEXT("Content/TestPages/overlay_demo.html")));
		FullPath.ReplaceInline(TEXT("\\"), TEXT("/"));
		return FString::Printf(TEXT("file:///%s"), *FullPath);
	}
	return TEXT("about:blank");
}

FString UAcceleratedWebView::MakeLocalMediaURL(const FString& LocalFilePath)
{
	FString Trimmed = LocalFilePath;
	Trimmed.TrimStartAndEndInline();
	if (Trimmed.IsEmpty())
	{
		return FString();
	}

	if (Trimmed.StartsWith(TEXT("awvlocal://"), ESearchCase::IgnoreCase) ||
		Trimmed.StartsWith(TEXT("http://"), ESearchCase::IgnoreCase) ||
		Trimmed.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
	{
		return Trimmed;
	}

	FString Normalized = Trimmed;
	Normalized.ReplaceInline(TEXT("\\"), TEXT("/"));
	const bool bIsAbsoluteDrive = (Normalized.Len() >= 2 && FChar::IsAlpha(Normalized[0]) && Normalized[1] == TEXT(':'));
	const bool bIsRelative = !bIsAbsoluteDrive && !Normalized.StartsWith(TEXT("/"));

	FString Prefix = bIsRelative ? TEXT("awvlocal://project/") : TEXT("awvlocal://local/");
	while (Normalized.StartsWith(TEXT("/")))
	{
		Normalized.RightChopInline(1);
	}

	// Percent-encode UTF-8 bytes except unreserved URL chars, '/', and ':' (for Windows drive letter)
	FTCHARToUTF8 Utf8(*Normalized);
	const char* Bytes = Utf8.Get();
	const int32 Len = Utf8.Length();
	FString Encoded;
	Encoded.Reserve(Len * 2);
	for (int32 i = 0; i < Len; ++i)
	{
		const uint8 C = static_cast<uint8>(Bytes[i]);
		const bool bSafe =
			(C >= 'A' && C <= 'Z') ||
			(C >= 'a' && C <= 'z') ||
			(C >= '0' && C <= '9') ||
			C == '-' || C == '_' || C == '.' || C == '~' || C == '/' || C == ':';
		if (bSafe)
		{
			Encoded.AppendChar(static_cast<TCHAR>(C));
		}
		else
		{
			Encoded += FString::Printf(TEXT("%%%02X"), static_cast<uint32>(C));
		}
	}

	return Prefix + Encoded;
}

FString UAcceleratedWebView::ResolveEffectiveUrl(const FString& InUrl) const
{
	if (InUrl.Equals(TEXT("awv://demo"), ESearchCase::IgnoreCase))
	{
		return GetBuiltInDemoPageURL();
	}
	return InUrl;
}

TSharedRef<SWidget> UAcceleratedWebView::RebuildWidget()
{
	if (IsDesignTime())
	{
		SlateWidget = SNew(SAcceleratedWebView)
			.bDesignTimePreview(true)
			.bTransparentBackground(bTransparentBackground);
		return SlateWidget.ToSharedRef();
	}

	EnsureSessionCreated();

	TWeakObjectPtr<UAcceleratedWebView> WeakThis(this);
	SlateWidget = SNew(SAcceleratedWebView)
		.Texture(RenderTexture.Get())
		.Session(ActiveSession)
		.HitTestMode(HitTestMode)
		.WebRenderScale(WebRenderScale)
		.bTransparentBackground(bTransparentBackground)
		.bEnableMouseTransparency(bEnableMouseTransparency)
		.bEnableKeyboardInput(bEnableKeyboardInput)
		.bEnableMouseWheel(bEnableMouseWheel)
		.bAllowDevToolsShortcut(bAllowDevToolsShortcut)
		.bDesignTimePreview(false)
		.OnHitTestStateChanged_Lambda([WeakThis](bool bOverUi)
		{
			if (UAcceleratedWebView* StrongThis = WeakThis.Get())
			{
				StrongThis->OnHitTestStateChanged.Broadcast(bOverUi);
			}
		});

	return SlateWidget.ToSharedRef();
}

void UAcceleratedWebView::EnsureSessionCreated()
{
	if (ActiveSession.IsValid() && !ActiveSession->IsClosed())
	{
		return;
	}

	if (!RenderTexture)
	{
		RenderTexture = NewObject<UAcceleratedWebViewTexture>(this, NAME_None, RF_Transient);
		RenderTexture->UpdateResource();
	}

	UAcceleratedWebViewSubsystem* Subsystem = GEngine ? GEngine->GetEngineSubsystem<UAcceleratedWebViewSubsystem>() : nullptr;
	if (!Subsystem)
	{
		UE_LOG(LogAcceleratedWebView, Error, TEXT("UAcceleratedWebView: UAcceleratedWebViewSubsystem is unavailable."));
		return;
	}

	const UAcceleratedWebViewSettings* Settings = GetDefault<UAcceleratedWebViewSettings>();
	FAcceleratedWebViewCreateOptions Options;
	Options.Width = 1280;
	Options.Height = 720;
	Options.DeviceScaleFactor = 1.0f;
	Options.TargetFrameRate = static_cast<uint32>(FMath::Clamp(TargetFrameRate > 0 ? TargetFrameRate : Settings->DefaultTargetFrameRate, 1, 240));
	Options.bTransparentBackground = bTransparentBackground;
	Options.bUseGpuSharedTexture = bUseGpuSharedTexture && Settings->bEnableGpuSharedTextureByDefault;
	Options.AlphaThreshold = static_cast<uint32>(FMath::Clamp(AlphaThreshold, 0, 255));
	Options.ZoomFactor = FMath::Clamp(ZoomFactor, 0.25f, 4.0f);
	Options.bMuteAudio = bMuteAudio;
	Options.bAllowContextMenu = bAllowContextMenu;
	Options.InitialUrl = ResolveEffectiveUrl(InitialURL);
	Options.InitialHtml = InitialHTML;

	ActiveSession = Subsystem->CreateWebViewSession(Options, RenderTexture.Get());
	if (!ActiveSession.IsValid())
	{
		return;
	}

	TWeakObjectPtr<UAcceleratedWebView> WeakThis(this);
	ActiveSession->OnUrlChanged.BindLambda([WeakThis](const FString& Url)
	{
		if (UAcceleratedWebView* Self = WeakThis.Get())
		{
			Self->OnUrlChanged.Broadcast(Url);
		}
	});
	ActiveSession->OnTitleChanged.BindLambda([WeakThis](const FString& Title)
	{
		if (UAcceleratedWebView* Self = WeakThis.Get())
		{
			Self->OnTitleChanged.Broadcast(Title);
		}
	});
	ActiveSession->OnLoadStateChanged.BindLambda([WeakThis](bool bLoading, bool bBack, bool bForward, int32 Status)
	{
		if (UAcceleratedWebView* Self = WeakThis.Get())
		{
			Self->OnLoadStateChanged.Broadcast(bLoading, bBack, bForward, Status);
		}
	});
	ActiveSession->OnConsoleMessage.BindLambda([WeakThis](int32 /*Severity*/, int32 Line, const FString& Source, const FString& Msg)
	{
		if (UAcceleratedWebView* Self = WeakThis.Get())
		{
			Self->OnConsoleMessage.Broadcast(Msg, Source, Line);
		}
	});
	ActiveSession->OnJsMessage.BindLambda([WeakThis](const FString& EventName, const FString& Json)
	{
		if (UAcceleratedWebView* Self = WeakThis.Get())
		{
			Self->OnJsMessage.Broadcast(EventName, Json);
		}
	});
}

void UAcceleratedWebView::DestroySession()
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->OnUrlChanged.Unbind();
		ActiveSession->OnTitleChanged.Unbind();
		ActiveSession->OnLoadStateChanged.Unbind();
		ActiveSession->OnConsoleMessage.Unbind();
		ActiveSession->OnJsMessage.Unbind();
		ActiveSession->Close();
		ActiveSession.Reset();
	}
}

void UAcceleratedWebView::PushRenderConfigToSession()
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->SetRenderConfig(
			bUseGpuSharedTexture,
			static_cast<uint32>(FMath::Clamp(AlphaThreshold, 0, 255)),
			static_cast<uint32>(FMath::Clamp(TargetFrameRate, 1, 240)),
			FMath::Clamp(ZoomFactor, 0.25f, 4.0f),
			bMuteAudio,
			bAllowContextMenu);
	}
}

void UAcceleratedWebView::SynchronizeProperties()
{
	Super::SynchronizeProperties();

	if (SlateWidget.IsValid())
	{
		SlateWidget->SetMouseTransparencyEnabled(bEnableMouseTransparency);
		SlateWidget->SetHitTestMode(HitTestMode);
		SlateWidget->SetKeyboardInputEnabled(bEnableKeyboardInput);
		SlateWidget->SetMouseWheelEnabled(bEnableMouseWheel);
		SlateWidget->SetAllowDevToolsShortcut(bAllowDevToolsShortcut);
		SlateWidget->SetWebRenderScale(WebRenderScale);
		SlateWidget->SetTransparentBackground(bTransparentBackground);
	}
	PushRenderConfigToSession();
}

void UAcceleratedWebView::ReleaseSlateResources(bool bReleaseChildren)
{
	Super::ReleaseSlateResources(bReleaseChildren);
	DestroySession();
	SlateWidget.Reset();
}

#if WITH_EDITOR
const FText UAcceleratedWebView::GetPaletteCategory()
{
	return LOCTEXT("WebViewPaletteCategory", "WebView");
}
#endif

void UAcceleratedWebView::LoadURL(const FString& NewURL)
{
	InitialURL = NewURL;
	InitialHTML.Empty();
	if (ActiveSession.IsValid())
	{
		ActiveSession->LoadUrl(ResolveEffectiveUrl(NewURL));
	}
}

void UAcceleratedWebView::LoadHTML(const FString& HtmlContent)
{
	InitialHTML = HtmlContent;
	if (ActiveSession.IsValid())
	{
		ActiveSession->LoadHtml(HtmlContent);
	}
}

void UAcceleratedWebView::Reload()
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->Reload();
	}
}

void UAcceleratedWebView::StopLoad()
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->StopLoad();
	}
}

void UAcceleratedWebView::GoBack()
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->GoBack();
	}
}

void UAcceleratedWebView::GoForward()
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->GoForward();
	}
}

void UAcceleratedWebView::ExecuteJavascript(const FString& ScriptText)
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->ExecuteJavascript(ScriptText);
	}
}

void UAcceleratedWebView::SendJsonMessage(const FString& EventName, const FString& JsonPayload)
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->SendJsonMessage(EventName, JsonPayload);
	}
}

void UAcceleratedWebView::SetMouseTransparency(bool bEnable)
{
	bEnableMouseTransparency = bEnable;
	if (SlateWidget.IsValid())
	{
		SlateWidget->SetMouseTransparencyEnabled(bEnableMouseTransparency);
	}
}

void UAcceleratedWebView::SetHitTestMode(EWebViewHitTestMode NewMode)
{
	HitTestMode = NewMode;
	if (SlateWidget.IsValid())
	{
		SlateWidget->SetHitTestMode(NewMode);
	}
}

void UAcceleratedWebView::SetAlphaThreshold(int32 NewThreshold)
{
	AlphaThreshold = FMath::Clamp(NewThreshold, 0, 255);
	PushRenderConfigToSession();
}

void UAcceleratedWebView::SetKeyboardInputEnabled(bool bEnable)
{
	bEnableKeyboardInput = bEnable;
	if (SlateWidget.IsValid())
	{
		SlateWidget->SetKeyboardInputEnabled(bEnableKeyboardInput);
	}
}

void UAcceleratedWebView::SetMouseWheelEnabled(bool bEnable)
{
	bEnableMouseWheel = bEnable;
	if (SlateWidget.IsValid())
	{
		SlateWidget->SetMouseWheelEnabled(bEnableMouseWheel);
	}
}

void UAcceleratedWebView::SetContextMenuEnabled(bool bEnable)
{
	bAllowContextMenu = bEnable;
	if (ActiveSession.IsValid())
	{
		ActiveSession->SetAllowContextMenu(bAllowContextMenu);
	}
}

void UAcceleratedWebView::SetTargetFrameRate(int32 NewFrameRate)
{
	TargetFrameRate = FMath::Clamp(NewFrameRate, 1, 240);
	PushRenderConfigToSession();
}

void UAcceleratedWebView::SetWebRenderScale(float NewScale)
{
	WebRenderScale = FMath::Clamp(NewScale, 0.25f, 2.0f);
	if (SlateWidget.IsValid())
	{
		SlateWidget->SetWebRenderScale(WebRenderScale);
	}
}

void UAcceleratedWebView::SetZoomFactor(float NewZoomFactor)
{
	ZoomFactor = FMath::Clamp(NewZoomFactor, 0.25f, 4.0f);
	if (ActiveSession.IsValid())
	{
		ActiveSession->SetZoomFactor(ZoomFactor);
	}
}

void UAcceleratedWebView::SetAudioMuted(bool bMuted)
{
	bMuteAudio = bMuted;
	if (ActiveSession.IsValid())
	{
		ActiveSession->SetAudioMuted(bMuteAudio);
	}
}

void UAcceleratedWebView::OpenDevTools()
{
	if (ActiveSession.IsValid())
	{
		ActiveSession->OpenDevTools();
	}
}

FString UAcceleratedWebView::GetDevToolsURL() const
{
	return ActiveSession.IsValid() ? ActiveSession->GetRemoteDevToolsIndexUrl() : FString();
}

FString UAcceleratedWebView::GetCurrentURL() const
{
	return ActiveSession.IsValid() ? ActiveSession->GetCurrentUrl() : InitialURL;
}

FString UAcceleratedWebView::GetTitleText() const
{
	return ActiveSession.IsValid() ? ActiveSession->GetCurrentTitle() : FString();
}

bool UAcceleratedWebView::IsLoading() const
{
	return ActiveSession.IsValid() && ActiveSession->IsLoading();
}

bool UAcceleratedWebView::CanGoBack() const
{
	return ActiveSession.IsValid() && ActiveSession->CanGoBack();
}

bool UAcceleratedWebView::CanGoForward() const
{
	return ActiveSession.IsValid() && ActiveSession->CanGoForward();
}

FAcceleratedWebViewStats UAcceleratedWebView::GetRuntimeStats() const
{
	if (ActiveSession.IsValid())
	{
		return ActiveSession->GetRuntimeStats(IsPointerOverWebUI());
	}
	return FAcceleratedWebViewStats();
}

bool UAcceleratedWebView::IsPointerOverWebUI() const
{
	return SlateWidget.IsValid() && SlateWidget->IsCursorOverOpaqueUi();
}

#undef LOCTEXT_NAMESPACE
