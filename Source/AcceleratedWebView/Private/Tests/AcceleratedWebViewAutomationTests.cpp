// Copyright Epic Games, Inc. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#include "AcceleratedWebViewIPCProtocol.h"
#include "AcceleratedWebViewHostClient.h"
#include "AcceleratedWebViewRHIBridge.h"
#include "AcceleratedWebViewSubsystem.h"
#include "AcceleratedWebViewTexture.h"
#include "SAcceleratedWebView.h"

#include "Engine/Engine.h"
#include "RenderingThread.h"
#include "HAL/PlatformProcess.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAwvProtocolAndHitTestAutomationTest,
	"AcceleratedWebView.Core.ProtocolAlphaMaskAndCoalescing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

bool FAwvProtocolAndHitTestAutomationTest::RunTest(const FString& /*Parameters*/)
{
	// 1. Validate 1-bit Alpha bitmask sampling boundaries
	constexpr uint32 MaskW = 480; // 4K / 8
	constexpr uint32 MaskH = 270;
	constexpr uint32 Stride = (MaskW + 7) / 8;
	TArray<uint8> Bitmask;
	Bitmask.Init(0, Stride * MaskH);

	// Paint an opaque UI button at normalized rect [0.75..0.95, 0.10..0.30]
	for (uint32 Y = 27; Y < 81; ++Y)
	{
		for (uint32 X = 360; X < 456; ++X)
		{
			Bitmask[Y * Stride + (X >> 3)] |= static_cast<uint8>(1u << (X & 7u));
		}
	}

	TestFalse(TEXT("Center (0.5, 0.5) should be transparent passthrough"),
		AWVProtocol::SampleAlphaMaskBit(Bitmask.GetData(), MaskW, MaskH, Stride, 0.5f, 0.5f));
	TestTrue(TEXT("Top-right button (0.85, 0.20) should be opaque UI"),
		AWVProtocol::SampleAlphaMaskBit(Bitmask.GetData(), MaskW, MaskH, Stride, 0.85f, 0.20f));
	TestFalse(TEXT("Out-of-bounds (-0.1, 0.5) should safely return false"),
		AWVProtocol::SampleAlphaMaskBit(Bitmask.GetData(), MaskW, MaskH, Stride, -0.1f, 0.5f));

	// 2. Validate hybrid Alpha + CSS pointer-events fusion rules
	TestFalse(TEXT("AlphaAndCssHybrid: translucent vignette with CSS pointer-events:none MUST pass through"),
		FAcceleratedWebViewSession::CombineAlphaAndCssHitTest(EWebViewHitTestMode::AlphaAndCssHybrid, true, true, AWVProtocol::ECssHitState::Passthrough));
	TestTrue(TEXT("AlphaAndCssHybrid: opaque interactive button blocks click"),
		FAcceleratedWebViewSession::CombineAlphaAndCssHitTest(EWebViewHitTestMode::AlphaAndCssHybrid, true, true, AWVProtocol::ECssHitState::Interactive));
	TestFalse(TEXT("AlphaAndCssHybrid: transparent pixel with unknown CSS passes through"),
		FAcceleratedWebViewSession::CombineAlphaAndCssHitTest(EWebViewHitTestMode::AlphaAndCssHybrid, true, false, AWVProtocol::ECssHitState::Unknown));
	TestTrue(TEXT("AlphaMaskOnly: opaque pixel blocks even if CSS says passthrough"),
		FAcceleratedWebViewSession::CombineAlphaAndCssHitTest(EWebViewHitTestMode::AlphaMaskOnly, true, true, AWVProtocol::ECssHitState::Passthrough));
	TestTrue(TEXT("OpaqueBlockAll: always blocks"),
		FAcceleratedWebViewSession::CombineAlphaAndCssHitTest(EWebViewHitTestMode::OpaqueBlockAll, true, false, AWVProtocol::ECssHitState::Passthrough));

	// 3. Validate per-frame MouseMove coalescing
	bool bPending = false;
	FIntPoint Pos = FIntPoint::ZeroValue;
	uint32 Mods = 0;
	TestTrue(TEXT("First MouseMove sets pending"), SAcceleratedWebView::CoalesceMouseMove(bPending, Pos, Mods, FIntPoint(100, 200), 0));
	TestTrue(TEXT("Second MouseMove overrides position"), SAcceleratedWebView::CoalesceMouseMove(bPending, Pos, Mods, FIntPoint(350, 420), 4));
	TestEqual(TEXT("Coalesced X matches latest"), Pos.X, 350);
	TestEqual(TEXT("Coalesced Y matches latest"), Pos.Y, 420);
	TestEqual(TEXT("Coalesced modifiers match latest"), Mods, 4u);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAwvEndToEndGpuSharedTextureTest,
	"AcceleratedWebView.GPU.HostSharedTextureAndAlphaMask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

bool FAwvEndToEndGpuSharedTextureTest::RunTest(const FString& /*Parameters*/)
{
	if (!FApp::CanEverRender() || !GDynamicRHI || GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::Null)
	{
		AddInfo(TEXT("Skipping GPU shared-texture live test because NullRHI/headless rendering is active."));
		return true;
	}

	UAcceleratedWebViewSubsystem* Subsystem = GEngine ? GEngine->GetEngineSubsystem<UAcceleratedWebViewSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("UAcceleratedWebViewSubsystem must exist"), Subsystem))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Active UE RHI: %s | AdapterLUID: 0x%016llX | SupportsSharedTextureImport: %d"),
		*FAcceleratedWebViewRHIBridge::GetActiveRHIName(),
		FAcceleratedWebViewRHIBridge::GetActiveAdapterLuid(),
		FAcceleratedWebViewRHIBridge::SupportsSharedTextureImport() ? 1 : 0));

	UAcceleratedWebViewTexture* TestTex = NewObject<UAcceleratedWebViewTexture>(GetTransientPackage(), NAME_None, RF_Transient);
	TestTex->AddToRoot();
	TestTex->UpdateResource();
	FlushRenderingCommands();

	// Inline transparent page: left half fully transparent, right half solid opaque cyan panel + auto JS ping
	const FString TestHtml = TEXT(
		"<!DOCTYPE html><html><body style='margin:0;width:100vw;height:100vh;background:transparent;'>"
		"<div style='position:fixed;right:0;top:0;width:50vw;height:100vh;background:#00e5ff;'></div>"
		"<script>if(window.ue5){window.ue5('AutoTestPing',{ok:true});}</script>"
		"</body></html>");

	FAcceleratedWebViewCreateOptions Opts;
	Opts.Width = 640;
	Opts.Height = 360;
	Opts.DeviceScaleFactor = 1.0f;
	Opts.TargetFrameRate = 60;
	Opts.bTransparentBackground = true;
	Opts.bUseGpuSharedTexture = true;
	Opts.AlphaThreshold = 10;
	Opts.InitialHtml = TestHtml;

	TSharedPtr<FAcceleratedWebViewSession> Session = Subsystem->CreateWebViewSession(Opts, TestTex);
	if (!TestTrue(TEXT("WebView session created"), Session.IsValid()))
	{
		TestTex->RemoveFromRoot();
		return false;
	}

	bool bReceivedJsPing = false;
	Session->OnJsMessage.BindLambda([&bReceivedJsPing](const FString& EventName, const FString& /*Json*/)
	{
		if (EventName == TEXT("AutoTestPing"))
		{
			bReceivedJsPing = true;
		}
	});

	// Pump up to 8 seconds for CEF 128 Host startup, GPU shared texture import, and alpha mask readback
	const double StartSec = FPlatformTime::Seconds();
	FAcceleratedWebViewStats Stats;
	bool bGotAlphaMask = false;
	bool bLeftTransparent = false;
	bool bRightOpaque = false;

	while (FPlatformTime::Seconds() - StartSec < 8.0)
	{
		Subsystem->PumpMessagesNow();
		Session->SyncLatestFrameToTexture();
		FlushRenderingCommands();

		Stats = Session->GetRuntimeStats(false);
		if (Stats.AlphaMaskResolution.X > 0 && Stats.AlphaMaskResolution.Y > 0 &&
			(Stats.TotalAcceleratedFrames >= 1 || Stats.TotalSoftwareFrames >= 1))
		{
			bLeftTransparent = !Session->EvaluateHitTest(0.20f, 0.50f, EWebViewHitTestMode::AlphaMaskOnly, 128, 180, false);
			bRightOpaque = Session->EvaluateHitTest(0.80f, 0.50f, EWebViewHitTestMode::AlphaMaskOnly, 512, 180, false);
			if (bLeftTransparent && bRightOpaque && bReceivedJsPing)
			{
				bGotAlphaMask = true;
				break;
			}
		}

		FPlatformProcess::Sleep(0.05f);
	}

	int64 AlphaSeq = 0;
	int32 OpaqueBits = 0, TotalBits = 0;
	uint32 HostErr = 0;
	Session->GetAlphaMaskDiagnostics(AlphaSeq, OpaqueBits, TotalBits, HostErr);

	AddInfo(FString::Printf(
		TEXT("Live Host Stats -> RHI=%s | GpuSharedActive=%d | Res=%dx%d | AccelFrames=%lld | SwFrames=%lld | CopyUs=%d | AlphaUs=%d | AlphaRes=%dx%d | AlphaSeq=%lld | OpaqueBits=%d/%d | LeftTrans=%d | RightOpaque=%d | JsPing=%d | HostErr=0x%08X | Err=%s"),
		*Stats.ActiveRHI,
		Stats.bGpuSharedTextureActive ? 1 : 0,
		Stats.TextureResolution.X, Stats.TextureResolution.Y,
		Stats.TotalAcceleratedFrames,
		Stats.TotalSoftwareFrames,
		Stats.GpuCopyMicros,
		Stats.AlphaDownsampleMicros,
		Stats.AlphaMaskResolution.X, Stats.AlphaMaskResolution.Y,
		AlphaSeq, OpaqueBits, TotalBits,
		bLeftTransparent ? 1 : 0, bRightOpaque ? 1 : 0,
		bReceivedJsPing ? 1 : 0,
		HostErr,
		*Stats.LastError));

	TestTrue(TEXT("CEF 128 Host should become ready"), Subsystem->IsHostReady());
	TestTrue(TEXT("Should receive GPU accelerated frames from CEF 128 OnAcceleratedPaint"), Stats.TotalAcceleratedFrames > 0);
	TestTrue(TEXT("Active RHI should import GPU shared texture successfully"), Stats.bGpuSharedTextureActive);
	TestTrue(TEXT("Should receive JS -> UE window.ue5('AutoTestPing') message"), bReceivedJsPing);
	TestTrue(TEXT("Left half (transparent) should pass through & right half (opaque cyan) should block"), bGotAlphaMask && bLeftTransparent && bRightOpaque);

	Session->Close();
	Session.Reset();
	FlushRenderingCommands();
	TestTex->RemoveFromRoot();
	Subsystem->ShutdownHostProcess();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAwvLocalDashboardLiveUrlTest,
	"AcceleratedWebView.GPU.LocalDashboardUrlAndThreeColumnPassthrough",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

bool FAwvLocalDashboardLiveUrlTest::RunTest(const FString& /*Parameters*/)
{
	if (!FApp::CanEverRender() || !GDynamicRHI || GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::Null)
	{
		AddInfo(TEXT("Skipping LocalDashboard live URL test in headless mode."));
		return true;
	}

	UAcceleratedWebViewSubsystem* Subsystem = GEngine ? GEngine->GetEngineSubsystem<UAcceleratedWebViewSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("UAcceleratedWebViewSubsystem must exist"), Subsystem))
	{
		return false;
	}

	UAcceleratedWebViewTexture* TestTex = NewObject<UAcceleratedWebViewTexture>(GetTransientPackage(), NAME_None, RF_Transient);
	TestTex->AddToRoot();
	TestTex->UpdateResource();
	FlushRenderingCommands();

	// Create session initially at about:blank, then IMMEDIATELY invoke LoadUrl("http://127.0.0.1:8088/")
	// to verify first-frame Blueprint LoadURL race-condition protection (PendingUrl)!
	FAcceleratedWebViewCreateOptions Opts;
	Opts.Width = 1920;
	Opts.Height = 1080;
	Opts.DeviceScaleFactor = 1.0f;
	Opts.TargetFrameRate = 60;
	Opts.bTransparentBackground = true;
	Opts.bUseGpuSharedTexture = true;
	Opts.AlphaThreshold = 10;
	Opts.InitialUrl = TEXT("about:blank");

	TSharedPtr<FAcceleratedWebViewSession> Session = Subsystem->CreateWebViewSession(Opts, TestTex);
	if (!TestTrue(TEXT("WebView session created"), Session.IsValid()))
	{
		TestTex->RemoveFromRoot();
		return false;
	}

	// Simulate Blueprint calling LoadURL immediately after widget creation
	Session->LoadUrl(TEXT("http://127.0.0.1:8088/"));

	bool bDashboardReady = false;
	FString LastUrl;
	Session->OnUrlChanged.BindLambda([&LastUrl](const FString& NewUrl) { LastUrl = NewUrl; });
	Session->OnJsMessage.BindLambda([&bDashboardReady](const FString& EventName, const FString& /*Json*/)
	{
		if (EventName == TEXT("DashboardReady"))
		{
			bDashboardReady = true;
		}
	});

	const double StartSec = FPlatformTime::Seconds();
	FAcceleratedWebViewStats Stats;
	bool bLeftOpaque = false;
	bool bCenterTransparent = false;
	bool bRightOpaque = false;

	while (FPlatformTime::Seconds() - StartSec < 8.0)
	{
		Subsystem->PumpMessagesNow();
		Session->SyncLatestFrameToTexture();
		FlushRenderingCommands();

		Stats = Session->GetRuntimeStats(false);
		if (bDashboardReady && Stats.AlphaMaskResolution.X > 0 && Stats.TotalAcceleratedFrames >= 2)
		{
			bLeftOpaque = Session->EvaluateHitTest(0.10f, 0.50f, EWebViewHitTestMode::AlphaMaskOnly, 192, 540, false);
			bCenterTransparent = !Session->EvaluateHitTest(0.50f, 0.50f, EWebViewHitTestMode::AlphaMaskOnly, 960, 540, false);
			bRightOpaque = Session->EvaluateHitTest(0.90f, 0.50f, EWebViewHitTestMode::AlphaMaskOnly, 1728, 540, false);
			if (bLeftOpaque && bCenterTransparent && bRightOpaque)
			{
				break;
			}
		}
		FPlatformProcess::Sleep(0.05f);
	}

	AddInfo(FString::Printf(
		TEXT("Dashboard Live Test -> URL=%s | RHI=%s | GpuShared=%d | Res=%dx%d | AccelFrames=%lld | CopyUs=%d | AlphaUs=%d | DashboardReady=%d | LeftOpaque=%d | CenterTransparent=%d | RightOpaque=%d"),
		*LastUrl,
		*Stats.ActiveRHI,
		Stats.bGpuSharedTextureActive ? 1 : 0,
		Stats.TextureResolution.X, Stats.TextureResolution.Y,
		Stats.TotalAcceleratedFrames,
		Stats.GpuCopyMicros,
		Stats.AlphaDownsampleMicros,
		bDashboardReady ? 1 : 0,
		bLeftOpaque ? 1 : 0,
		bCenterTransparent ? 1 : 0,
		bRightOpaque ? 1 : 0));

	TestTrue(TEXT("Local dashboard http://127.0.0.1:8088/ should load and emit DashboardReady"), bDashboardReady);
	TestTrue(TEXT("GPU shared texture should be active at 1920x1080"), Stats.bGpuSharedTextureActive && Stats.TotalAcceleratedFrames >= 2);
	TestTrue(TEXT("Left data panel (0.10, 0.50) should intercept mouse"), bLeftOpaque);
	TestTrue(TEXT("Center UE viewport (0.50, 0.50) should be transparent passthrough"), bCenterTransparent);
	TestTrue(TEXT("Right control panel (0.90, 0.50) should intercept mouse"), bRightOpaque);

	// Verify live AlphaAndCssHybrid mode with real MouseMove CSS probes!
	// Ensures CSS pointer-events:auto cards inside pointer-events:none containers ALWAYS block UE scene drag.
	auto ProbeHybridAt = [&](float U, float V, int32 CssX, int32 CssY, bool bExpectedHit) -> bool
	{
		Session->SendMouseMove(CssX, CssY, 0, true);
		const double ProbeStart = FPlatformTime::Seconds();
		bool bMatched = false;
		while (FPlatformTime::Seconds() - ProbeStart < 0.6)
		{
			Subsystem->PumpMessagesNow();
			Session->SyncLatestFrameToTexture();
			const bool bHit = Session->EvaluateHitTest(U, V, EWebViewHitTestMode::AlphaAndCssHybrid, CssX, CssY, true);
			if (bHit == bExpectedHit)
			{
				bMatched = true;
			}
			FPlatformProcess::Sleep(0.03f);
		}
		return Session->EvaluateHitTest(U, V, EWebViewHitTestMode::AlphaAndCssHybrid, CssX, CssY, true) == bExpectedHit && bMatched;
	};

	const bool bHybridLeftBlocks = ProbeHybridAt(0.10f, 0.50f, 192, 540, true);
	const bool bHybridCenterPasses = ProbeHybridAt(0.50f, 0.50f, 960, 540, false);
	const bool bHybridRightBlocks = ProbeHybridAt(0.90f, 0.50f, 1728, 540, true);
	TestTrue(TEXT("AlphaAndCssHybrid: Left interactive card MUST block UE scene drag after MouseMove CSS probe"), bHybridLeftBlocks);
	TestTrue(TEXT("AlphaAndCssHybrid: Center transparent zone MUST pass through to UE 3D scene"), bHybridCenterPasses);
	TestTrue(TEXT("AlphaAndCssHybrid: Right interactive card MUST block UE scene drag after MouseMove CSS probe"), bHybridRightBlocks);

	// Stress-test rapid PIE-style Resize cycles (1920x1080 -> 2560x1440 -> 3840x2160 -> 1280x720)
	// to verify Vulkan/D3D12 RHIThread image layout transition & deferred native slot destruction never crash!
	const FIntPoint ResizeTargets[] = {
		FIntPoint(2560, 1440),
		FIntPoint(3840, 2160),
		FIntPoint(1280, 720)
	};
	for (const FIntPoint& TargetSize : ResizeTargets)
	{
		Session->Resize(static_cast<uint32>(TargetSize.X), static_cast<uint32>(TargetSize.Y), 1.0f);
		const double ResizeStart = FPlatformTime::Seconds();
		while (FPlatformTime::Seconds() - ResizeStart < 2.5)
		{
			Subsystem->PumpMessagesNow();
			Session->SyncLatestFrameToTexture();
			FlushRenderingCommands();
			const FAcceleratedWebViewStats CurStats = Session->GetRuntimeStats(false);
			if (CurStats.bGpuSharedTextureActive && CurStats.TextureResolution == TargetSize)
			{
				AddInfo(FString::Printf(TEXT("Resize Stress OK -> %dx%d | RHI=%s | CopyUs=%d | AlphaUs=%d"),
					CurStats.TextureResolution.X, CurStats.TextureResolution.Y,
					*CurStats.ActiveRHI, CurStats.GpuCopyMicros, CurStats.AlphaDownsampleMicros));
				break;
			}
			FPlatformProcess::Sleep(0.03f);
		}
	}

	const FAcceleratedWebViewStats PostResizeStats = Session->GetRuntimeStats(false);
	TestTrue(TEXT("After 4K & multi-resize stress test, GPU shared texture must remain active"), PostResizeStats.bGpuSharedTextureActive);
	TestEqual(TEXT("Final resolution matches last resize (1280x720)"), PostResizeStats.TextureResolution, FIntPoint(1280, 720));

	Session->Close();
	Session.Reset();
	FlushRenderingCommands();
	TestTex->RemoveFromRoot();
	Subsystem->ShutdownHostProcess();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
