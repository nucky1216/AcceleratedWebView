// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewSubsystem.h"
#include "AcceleratedWebViewHostClient.h"
#include "AcceleratedWebViewModule.h"
#include "AcceleratedWebViewRHIBridge.h"

#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

static TAutoConsoleVariable<int32> CVarAwvUseGpuSharedTexture(
	TEXT("awv.UseGpuSharedTexture"),
	1,
	TEXT("1: Use CEF 128 OnAcceleratedPaint zero-copy GPU shared textures (D3D12/D3D11/Vulkan). 0: Force CPU shared-memory fallback for A/B comparison."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarAwvWebRenderScale(
	TEXT("awv.WebRenderScale"),
	0.0f,
	TEXT("If > 0.0, overrides per-widget WebRenderScale globally (0.25..2.0) for 4K performance A/B testing."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarAwvHitTestDebugOverlay(
	TEXT("awv.HitTestDebugOverlay"),
	0,
	TEXT("1: Draw lightweight Slate HUD overlay showing RHI mode, Host FPS, GPU copy micros, and transparent hit-test status."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarAwvLogStats(
	TEXT("awv.LogStats"),
	0,
	TEXT("1: Log active WebView count and host telemetry every 2 seconds."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarAwvMirrorConsoleToUeLog(
	TEXT("awv.MirrorConsoleToUeLog"),
	1,
	TEXT("1: Mirror webpage console warnings/errors into LogAcceleratedWebView so packaged builds always preserve frontend diagnostics in Saved/Logs/."),
	ECVF_Default);

void UAcceleratedWebViewSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	HostManager = MakeShared<FAcceleratedWebViewHostManager>();
	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateUObject(this, &UAcceleratedWebViewSubsystem::HandleTick),
		0.0f);
}

void UAcceleratedWebViewSubsystem::Deinitialize()
{
	if (TickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
		TickerHandle.Reset();
	}

	if (HostManager.IsValid())
	{
		HostManager->Shutdown();
		HostManager.Reset();
	}

	Super::Deinitialize();
}

TSharedPtr<FAcceleratedWebViewSession> UAcceleratedWebViewSubsystem::CreateWebViewSession(
	const FAcceleratedWebViewCreateOptions& Options,
	UAcceleratedWebViewTexture* TargetTexture)
{
	if (!HostManager.IsValid())
	{
		HostManager = MakeShared<FAcceleratedWebViewHostManager>();
	}

	FAcceleratedWebViewCreateOptions EffectiveOptions = Options;
	if (!IsGpuSharedTextureCVarEnabled())
	{
		EffectiveOptions.bUseGpuSharedTexture = false;
	}

	return HostManager->CreateView(EffectiveOptions, TargetTexture);
}

void UAcceleratedWebViewSubsystem::PumpMessagesNow()
{
	if (HostManager.IsValid())
	{
		HostManager->PumpIncomingMessages_GameThread();
	}
}

bool UAcceleratedWebViewSubsystem::IsHostReady() const
{
	return HostManager.IsValid() && HostManager->IsHostReady();
}

FString UAcceleratedWebViewSubsystem::GetActiveRHIName() const
{
	return FAcceleratedWebViewRHIBridge::GetActiveRHIName();
}

void UAcceleratedWebViewSubsystem::ShutdownHostProcess()
{
	if (HostManager.IsValid())
	{
		HostManager->Shutdown();
	}
}

bool UAcceleratedWebViewSubsystem::IsGpuSharedTextureCVarEnabled()
{
	return CVarAwvUseGpuSharedTexture.GetValueOnGameThread() != 0;
}

float UAcceleratedWebViewSubsystem::GetRenderScaleCVarOverride()
{
	return CVarAwvWebRenderScale.GetValueOnGameThread();
}

bool UAcceleratedWebViewSubsystem::IsHitTestDebugOverlayEnabled()
{
	return CVarAwvHitTestDebugOverlay.GetValueOnGameThread() != 0;
}

bool UAcceleratedWebViewSubsystem::IsConsoleMirrorToUeLogEnabled()
{
	return CVarAwvMirrorConsoleToUeLog.GetValueOnGameThread() != 0;
}

bool UAcceleratedWebViewSubsystem::HandleTick(float DeltaTime)
{
	if (HostManager.IsValid() && (HostManager->GetActiveViewCount() > 0 || HostManager->IsHostProcessRunning()))
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(AWV_SubsystemTick);
		HostManager->PumpIncomingMessages_GameThread();

		if (CVarAwvLogStats.GetValueOnGameThread() != 0)
		{
			StatsLogAccumulator += DeltaTime;
			if (StatsLogAccumulator >= 2.0f)
			{
				StatsLogAccumulator = 0.0f;
				UE_LOG(LogAcceleratedWebView, Log, TEXT("[AWV Stats] ActiveViews=%d | HostReady=%d | RHI=%s"),
					HostManager->GetActiveViewCount(),
					HostManager->IsHostReady() ? 1 : 0,
					*FAcceleratedWebViewRHIBridge::GetActiveRHIName());
			}
		}
	}
	return true;
}
