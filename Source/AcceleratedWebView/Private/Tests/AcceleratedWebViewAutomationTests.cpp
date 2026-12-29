// Copyright Epic Games, Inc. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#include "AcceleratedWebViewIPCProtocol.h"
#include "AcceleratedWebViewHostClient.h"
#include "AcceleratedWebViewImeHandler.h"
#include "AcceleratedWebViewRHIBridge.h"
#include "AcceleratedWebViewSubsystem.h"
#include "AcceleratedWebViewTexture.h"
#include "AcceleratedWebViewWidget.h"
#include "SAcceleratedWebView.h"

#include "Engine/Engine.h"
#include "RenderingThread.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"
#include "Widgets/Layout/SBox.h"

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
#include "Windows/HideWindowsPlatformTypes.h"
#endif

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
	FAwvMultiMonitorAndWindowedGeometryTest,
	"AcceleratedWebView.Core.MultiMonitorAndWindowedDesktopGeometry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

bool FAwvMultiMonitorAndWindowedGeometryTest::RunTest(const FString& /*Parameters*/)
{
	// Simulate an embedded PIE viewport widget placed at window-local offset (200, 120) inside an SWindow,
	// with logical local size 1280x720, across 4 desktop window configurations:
	//   1) Primary fullscreen/maximized: WindowOffset = (0, 0), Scale = 1.0
	//   2) Primary windowed:             WindowOffset = (360, 180), Scale = 1.0
	//   3) Right secondary monitor (DPI):WindowOffset = (2560, 80), Scale = 1.25
	//   4) Left secondary monitor (-X):  WindowOffset = (-1920, -40), Scale = 1.0
	struct FMonitorScenario
	{
		const TCHAR* Name;
		FVector2D WindowOffset;
		float DpiScale;
		FVector2D LocalViewportOffset;
		FVector2D LocalViewportSize;
		FVector2D TargetCssPoint;
	};

	const FMonitorScenario Scenarios[] = {
		{ TEXT("PrimaryFullscreen"),     FVector2D(0.0, 0.0),      1.0f,  FVector2D(200.0, 120.0), FVector2D(1280.0, 720.0), FVector2D(160.0, 360.0) },
		{ TEXT("PrimaryWindowed"),       FVector2D(360.0, 180.0),  1.0f,  FVector2D(200.0, 120.0), FVector2D(1280.0, 720.0), FVector2D(160.0, 360.0) },
		{ TEXT("RightSecondaryMixedDpi"),FVector2D(2560.0, 80.0),  1.25f, FVector2D(200.0, 120.0), FVector2D(1280.0, 720.0), FVector2D(160.0, 360.0) },
		{ TEXT("LeftSecondaryNegativeX"),FVector2D(-1920.0, -40.0),1.0f,  FVector2D(200.0, 120.0), FVector2D(1280.0, 720.0), FVector2D(160.0, 360.0) },
	};

	TSharedRef<SWidget> DummyWidget = SNew(SBox);
	TSharedRef<FAcceleratedWebViewImeHandler> ImeHandler = MakeShared<FAcceleratedWebViewImeHandler>(DummyWidget);
	TSharedPtr<FAcceleratedWebViewTextInputMethodContext> ImeCtx = ImeHandler->GetOrCreateContextForTest();
	if (!TestTrue(TEXT("IME context created for multi-monitor geometry test"), ImeCtx.IsValid()))
	{
		return false;
	}

	for (const FMonitorScenario& S : Scenarios)
	{
		// Build the EXACT Window-Local FGeometry passed to OnPaint (origin at SWindow top-left = (0,0), DPI scaled)
		const FGeometry WindowLocalRoot = FGeometry::MakeRoot(
			FVector2D(1920.0, 1080.0),
			FSlateLayoutTransform(S.DpiScale, FVector2D::ZeroVector));
		const FGeometry PaintAllottedGeometry = WindowLocalRoot.MakeChild(
			S.LocalViewportSize,
			FSlateLayoutTransform(1.0f, S.LocalViewportOffset));

		// Convert OnPaint's Window-Local geometry to Desktop-Screen space via WindowToDesktopOffset
		const FGeometry DesktopGeometry = SAcceleratedWebView::ConvertPaintGeometryToDesktop(PaintAllottedGeometry, S.WindowOffset);

		// Compute true desktop cursor coordinate corresponding to TargetCssPoint inside the web viewport:
		// DesktopPos = WindowOffset + (LocalViewportOffset + TargetCssPoint) * DpiScale
		const FVector2D ExpectedDesktopPos = S.WindowOffset + (S.LocalViewportOffset + S.TargetCssPoint) * S.DpiScale;

		// Verify raw Window-Local geometry FAILS on secondary monitors (proving regression coverage!)
		if (FMath::Abs(S.WindowOffset.X) > 1500.0)
		{
			TestFalse(FString::Printf(TEXT("[%s] Raw Window-Local OnPaint geometry must NOT contain secondary-monitor desktop cursor"), S.Name),
				PaintAllottedGeometry.IsUnderLocation(ExpectedDesktopPos));
		}

		// Verify converted DesktopGeometry succeeds across ALL monitors & windowed offsets
		TestTrue(FString::Printf(TEXT("[%s] Converted DesktopGeometry must contain desktop cursor"), S.Name),
			DesktopGeometry.IsUnderLocation(ExpectedDesktopPos));

		float NormU = 0.0f, NormV = 0.0f;
		int32 CssX = 0, CssY = 0;
		SAcceleratedWebView::ComputeWebCoordinates(DesktopGeometry, ExpectedDesktopPos, NormU, NormV, CssX, CssY);

		const float ExpectedU = static_cast<float>(S.TargetCssPoint.X / S.LocalViewportSize.X);
		const float ExpectedV = static_cast<float>(S.TargetCssPoint.Y / S.LocalViewportSize.Y);
		TestTrue(FString::Printf(TEXT("[%s] NormU matches %.4f (got %.4f)"), S.Name, ExpectedU, NormU), FMath::IsNearlyEqual(NormU, ExpectedU, 0.001f));
		TestTrue(FString::Printf(TEXT("[%s] NormV matches %.4f (got %.4f)"), S.Name, ExpectedV, NormV), FMath::IsNearlyEqual(NormV, ExpectedV, 0.001f));
		TestEqual(FString::Printf(TEXT("[%s] CssX matches"), S.Name), CssX, FMath::RoundToInt(S.TargetCssPoint.X));
		TestEqual(FString::Printf(TEXT("[%s] CssY matches"), S.Name), CssY, FMath::RoundToInt(S.TargetCssPoint.Y));

		// Also verify Slate IME candidate bounds anchor accurately on secondary monitor & windowed mode
		ImeHandler->UpdateCachedGeometry(DesktopGeometry);
		ImeCtx->UpdateFocusedElementBounds(FIntRect(
			FMath::RoundToInt(S.TargetCssPoint.X),
			FMath::RoundToInt(S.TargetCssPoint.Y),
			FMath::RoundToInt(S.TargetCssPoint.X) + 240,
			FMath::RoundToInt(S.TargetCssPoint.Y) + 36));
		FVector2D ImePos = FVector2D::ZeroVector;
		FVector2D ImeSize = FVector2D::ZeroVector;
		ImeCtx->GetTextBounds(0, 0, ImePos, ImeSize);
		TestTrue(FString::Printf(TEXT("[%s] IME candidate X aligns with desktop pos %.1f (got %.1f)"), S.Name, ExpectedDesktopPos.X, ImePos.X),
			FMath::IsNearlyEqual(ImePos.X, ExpectedDesktopPos.X, 1.0));
		TestTrue(FString::Printf(TEXT("[%s] IME candidate Y aligns with desktop pos %.1f (got %.1f)"), S.Name, ExpectedDesktopPos.Y, ImePos.Y),
			FMath::IsNearlyEqual(ImePos.Y, ExpectedDesktopPos.Y, 1.0));
		TestTrue(FString::Printf(TEXT("[%s] IME candidate width scales by DPI (%.1f)"), S.Name, 240.0 * S.DpiScale),
			FMath::IsNearlyEqual(ImeSize.X, 240.0 * S.DpiScale, 1.0));
	}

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAwvSlateImeEndToEndTest,
	"AcceleratedWebView.IME.SlateImeCompositionAndChineseCommit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

bool FAwvSlateImeEndToEndTest::RunTest(const FString& /*Parameters*/)
{
	// 1. Unit-test FAcceleratedWebViewTextInputMethodContext bounds fallback & composition state machine
	TSharedRef<SWidget> DummyWidget = SNew(SBox);
	TSharedRef<FAcceleratedWebViewImeHandler> ImeHandler = MakeShared<FAcceleratedWebViewImeHandler>(DummyWidget);

	// Simulate 1920x1080 widget at desktop offset (100, 50) with 1.5x DPI scale
	const FGeometry MockGeometry = FGeometry::MakeRoot(FVector2D(1920.0f, 1080.0f), FSlateLayoutTransform(1.5f, FVector2D(100.0f, 50.0f)));
	ImeHandler->UpdateCachedGeometry(MockGeometry);
	TSharedPtr<FAcceleratedWebViewTextInputMethodContext> Ctx = ImeHandler->GetOrCreateContextForTest();
	if (!TestTrue(TEXT("IME context must be created"), Ctx.IsValid()))
	{
		return false;
	}

	// Verify initial candidate placement uses focused DOM element bounds (never jumps to (0,0))
	Ctx->UpdateFocusedElementBounds(FIntRect(200, 300, 500, 340));
	FVector2D Pos = FVector2D::ZeroVector;
	FVector2D Size = FVector2D::ZeroVector;
	const bool bClippedFallback = Ctx->GetTextBounds(0, 0, Pos, Size);
	TestFalse(TEXT("Focused element bounds fallback should not report clipped"), bClippedFallback);
	TestTrue(TEXT("Fallback X maps CSS 200*1.5 + 100 = 400"), FMath::IsNearlyEqual(Pos.X, 400.0, 1.0));
	TestTrue(TEXT("Fallback Y maps CSS 300*1.5 + 50 = 500"), FMath::IsNearlyEqual(Pos.Y, 500.0, 1.0));
	TestTrue(TEXT("Fallback Height maps CSS 40*1.5 = 60"), FMath::IsNearlyEqual(Size.Y, 60.0, 1.0));

	if (!FApp::CanEverRender() || !GDynamicRHI || GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::Null)
	{
		AddInfo(TEXT("Skipping live CEF 128 IME round-trip test in headless NullRHI mode."));
		return true;
	}

	// 2. Live CEF 128 Host IME round-trip: focus <input>, verify OnImeFocusChanged, compose & commit CJK text!
	UAcceleratedWebViewSubsystem* Subsystem = GEngine ? GEngine->GetEngineSubsystem<UAcceleratedWebViewSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("UAcceleratedWebViewSubsystem must exist"), Subsystem))
	{
		return false;
	}

	UAcceleratedWebViewTexture* TestTex = NewObject<UAcceleratedWebViewTexture>(GetTransientPackage(), NAME_None, RF_Transient);
	TestTex->AddToRoot();
	TestTex->UpdateResource();
	FlushRenderingCommands();

	const FString ImeTestHtml = TEXT(
		"<!DOCTYPE html><html><body style='margin:0;width:100vw;height:100vh;background:transparent;'>"
		"<input id='imeBox' type='text' style='position:fixed;left:120px;top:160px;width:320px;height:40px;font-size:20px;' />"
		"<script>"
		"const box = document.getElementById('imeBox');"
		"box.addEventListener('input', () => { if(window.ue5) window.ue5('ImeInput', box.value); });"
		"box.addEventListener('compositionend', () => { if(window.ue5) window.ue5('ImeEnd', box.value); });"
		"window.addEventListener('load', () => { box.focus(); if(window.ue5) window.ue5('ImePageReady', '1'); });"
		"</script></body></html>");

	FAcceleratedWebViewCreateOptions Opts;
	Opts.Width = 800;
	Opts.Height = 600;
	Opts.DeviceScaleFactor = 1.0f;
	Opts.TargetFrameRate = 60;
	Opts.bTransparentBackground = true;
	Opts.bUseGpuSharedTexture = true;
	Opts.InitialHtml = ImeTestHtml;

	TSharedPtr<FAcceleratedWebViewSession> Session = Subsystem->CreateWebViewSession(Opts, TestTex);
	if (!TestTrue(TEXT("IME test session created"), Session.IsValid()))
	{
		TestTex->RemoveFromRoot();
		return false;
	}

	ImeHandler->SetSession(Session);
	ImeHandler->SetFocus(true);

	bool bPageReady = false;
	bool bGotEditableFocus = false;
	FIntRect ReportedBounds(0, 0, 0, 0);
	FString LastCommittedValue;

	Session->OnImeFocusChanged.BindLambda([&](bool bIsEditable, const FIntRect& Bounds)
	{
		ImeHandler->HandleImeFocusChanged(bIsEditable, Bounds);
		if (bIsEditable)
		{
			bGotEditableFocus = true;
			ReportedBounds = Bounds;
		}
	});
	Session->OnImeCompositionRangeChanged.BindLambda([&](uint32 From, uint32 To, const TArray<FIntRect>& Rects)
	{
		ImeHandler->HandleImeCompositionRangeChanged(From, To, Rects);
	});
	Session->OnImeTextSelectionChanged.BindLambda([&](uint32 From, uint32 To)
	{
		ImeHandler->HandleImeTextSelectionChanged(From, To);
	});
	Session->OnJsMessage.BindLambda([&](const FString& EventName, const FString& JsonPayload)
	{
		if (EventName == TEXT("ImePageReady"))
		{
			bPageReady = true;
		}
		else if (EventName == TEXT("ImeInput") || EventName == TEXT("ImeEnd"))
		{
			LastCommittedValue = JsonPayload;
		}
	});

	// Wait for page load + editable <input> focus notification
	const double StartSec = FPlatformTime::Seconds();
	bool bClickedInput = false;
	while (FPlatformTime::Seconds() - StartSec < 8.0)
	{
		Subsystem->PumpMessagesNow();
		Session->SyncLatestFrameToTexture();
		FlushRenderingCommands();

		if (bPageReady && !bClickedInput)
		{
			bClickedInput = true;
			Session->SendFocusChange(true);
			Session->SendMouseButton(200, 180, AWVProtocol::MouseBtn_Left, false, 1, 0);
			Session->SendMouseButton(200, 180, AWVProtocol::MouseBtn_Left, true, 1, 0);
		}
		if (bGotEditableFocus)
		{
			break;
		}
		FPlatformProcess::Sleep(0.05f);
	}

	// Simulate Slate TSF/IME CJK composition ("nihao" -> "你好世界") and final commit
	const FString ExpectedCjk = UTF8_TO_TCHAR("\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C"); // "你好世界"
	if (bGotEditableFocus)
	{
		Ctx->BeginComposition();
		TestTrue(TEXT("Context must report IsComposing() == true during composition"), Ctx->IsComposing());
		Ctx->SetTextInRange(0, 0, TEXT("nihao"));
		Ctx->SetTextInRange(0, 5, ExpectedCjk);
		Ctx->EndComposition();
		TestFalse(TEXT("Context must report IsComposing() == false after EndComposition"), Ctx->IsComposing());

		const double CommitWait = FPlatformTime::Seconds();
		while (FPlatformTime::Seconds() - CommitWait < 3.0)
		{
			Subsystem->PumpMessagesNow();
			if (LastCommittedValue == ExpectedCjk)
			{
				break;
			}
			FPlatformProcess::Sleep(0.03f);
		}
	}

	AddInfo(FString::Printf(
		TEXT("Live IME Test -> RHI=%s | EditableFocus=%d | Bounds=(%d,%d,%dx%d) | Committed='%s' | Match=%d"),
		*FAcceleratedWebViewRHIBridge::GetActiveRHIName(),
		bGotEditableFocus ? 1 : 0,
		ReportedBounds.Min.X, ReportedBounds.Min.Y, ReportedBounds.Width(), ReportedBounds.Height(),
		*LastCommittedValue,
		(LastCommittedValue == ExpectedCjk) ? 1 : 0));

	TestTrue(TEXT("Clicking/focusing HTML <input> must emit OnImeFocusChanged(true)"), bGotEditableFocus);
	TestTrue(TEXT("Reported <input> bounds must be non-empty for candidate positioning"), ReportedBounds.Width() > 50 && ReportedBounds.Height() > 10);
	TestEqual(TEXT("Committed CJK text via Slate IME must arrive cleanly in HTML <input>"), LastCommittedValue, ExpectedCjk);

	Session->Close();
	Session.Reset();
	FlushRenderingCommands();
	TestTex->RemoveFromRoot();
	Subsystem->ShutdownHostProcess();
	return true;
}

#if PLATFORM_WINDOWS
namespace
{
	// Generates a valid, self-contained 320x180 30fps H.264 (AVC1) MP4 file via native Windows Media Foundation
	// so automation tests require zero external ffmpeg.exe dependencies.
	bool GenerateSyntheticH264Mp4(const FString& OutputPath, uint32 Width, uint32 Height, uint32 FrameCount, FString& OutError)
	{
		using Microsoft::WRL::ComPtr;

		IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutputPath), true);
		IFileManager::Get().Delete(*OutputPath, false, true, true);

		const HRESULT CoHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		const bool bShouldCoUninit = (CoHr == S_OK || CoHr == S_FALSE);

		HRESULT Hr = ::MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
		if (FAILED(Hr))
		{
			OutError = FString::Printf(TEXT("MFStartup failed: 0x%08X"), static_cast<uint32>(Hr));
			if (bShouldCoUninit) { ::CoUninitialize(); }
			return false;
		}

		bool bSuccess = false;
		{
			ComPtr<IMFAttributes> Attrs;
			::MFCreateAttributes(&Attrs, 1);
			if (Attrs)
			{
				Attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 1u);
			}

			ComPtr<IMFSinkWriter> Writer;
			Hr = ::MFCreateSinkWriterFromURL(*OutputPath, nullptr, Attrs.Get(), &Writer);
			if (SUCCEEDED(Hr) && Writer)
			{
				constexpr uint32 Fps = 30;
				constexpr int64 FrameDuration100Ns = 10000000ll / Fps;

				ComPtr<IMFMediaType> OutType;
				::MFCreateMediaType(&OutType);
				OutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
				OutType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
				OutType->SetUINT32(MF_MT_AVG_BITRATE, 800000);
				OutType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
				MFSetAttributeSize(OutType.Get(), MF_MT_FRAME_SIZE, Width, Height);
				MFSetAttributeRatio(OutType.Get(), MF_MT_FRAME_RATE, Fps, 1);
				MFSetAttributeRatio(OutType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

				DWORD StreamIndex = 0;
				Hr = Writer->AddStream(OutType.Get(), &StreamIndex);
				if (SUCCEEDED(Hr))
				{
					ComPtr<IMFMediaType> InType;
					::MFCreateMediaType(&InType);
					InType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
					InType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
					InType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
					MFSetAttributeSize(InType.Get(), MF_MT_FRAME_SIZE, Width, Height);
					MFSetAttributeRatio(InType.Get(), MF_MT_FRAME_RATE, Fps, 1);
					MFSetAttributeRatio(InType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
					Hr = Writer->SetInputMediaType(StreamIndex, InType.Get(), nullptr);
				}

				if (SUCCEEDED(Hr))
				{
					Hr = Writer->BeginWriting();
				}

				const DWORD BufferBytes = Width * Height * 4;
				for (uint32 FrameIdx = 0; SUCCEEDED(Hr) && FrameIdx < FrameCount; ++FrameIdx)
				{
					ComPtr<IMFMediaBuffer> Buffer;
					Hr = ::MFCreateMemoryBuffer(BufferBytes, &Buffer);
					if (FAILED(Hr)) break;

					BYTE* Dst = nullptr;
					Hr = Buffer->Lock(&Dst, nullptr, nullptr);
					if (SUCCEEDED(Hr) && Dst)
					{
						// Solid vibrant cyan/emerald RGB32 frame (BGRA byte order) so rendered video pixels are unmistakably opaque
						const uint8 B = static_cast<uint8>(180 + (FrameIdx * 3) % 60);
						const uint8 G = static_cast<uint8>(210);
						const uint8 R = static_cast<uint8>(20 + (FrameIdx * 5) % 80);
						uint32* Pixels = reinterpret_cast<uint32*>(Dst);
						const uint32 PixelVal = (0xFFu << 24) | (static_cast<uint32>(R) << 16) | (static_cast<uint32>(G) << 8) | static_cast<uint32>(B);
						for (uint32 i = 0; i < Width * Height; ++i)
						{
							Pixels[i] = PixelVal;
						}
						Buffer->Unlock();
						Buffer->SetCurrentLength(BufferBytes);
					}

					ComPtr<IMFSample> Sample;
					Hr = ::MFCreateSample(&Sample);
					if (SUCCEEDED(Hr) && Sample)
					{
						Sample->AddBuffer(Buffer.Get());
						Sample->SetSampleTime(static_cast<int64>(FrameIdx) * FrameDuration100Ns);
						Sample->SetSampleDuration(FrameDuration100Ns);
						Hr = Writer->WriteSample(StreamIndex, Sample.Get());
					}
				}

				if (SUCCEEDED(Hr))
				{
					Hr = Writer->Finalize();
				}
				if (SUCCEEDED(Hr))
				{
					bSuccess = IFileManager::Get().FileSize(*OutputPath) > 512;
				}
				else
				{
					OutError = FString::Printf(TEXT("MF SinkWriter H.264 encode failed: 0x%08X"), static_cast<uint32>(Hr));
				}
			}
			else
			{
				OutError = FString::Printf(TEXT("MFCreateSinkWriterFromURL failed: 0x%08X"), static_cast<uint32>(Hr));
			}
		}

		::MFShutdown();
		if (bShouldCoUninit)
		{
			::CoUninitialize();
		}
		return bSuccess;
	}
}
#endif // PLATFORM_WINDOWS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAwvLocalH264VideoEndToEndTest,
	"AcceleratedWebView.Media.LocalH264VideoAndRangeStream",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

bool FAwvLocalH264VideoEndToEndTest::RunTest(const FString& /*Parameters*/)
{
	// 1. Unit-test MakeLocalMediaURL path conversion (absolute Windows drive, Chinese chars, project-relative, passthrough)
	TestEqual(TEXT("Absolute Windows drive path -> awvlocal://local/"),
		UAcceleratedWebView::MakeLocalMediaURL(TEXT("D:\\Videos\\bg_4k.mp4")),
		TEXT("awvlocal://local/D:/Videos/bg_4k.mp4"));
	TestEqual(TEXT("Relative project path -> awvlocal://project/"),
		UAcceleratedWebView::MakeLocalMediaURL(TEXT("Content/Movies/intro.mp4")),
		TEXT("awvlocal://project/Content/Movies/intro.mp4"));
	TestEqual(TEXT("Spaces percent-encoded properly"),
		UAcceleratedWebView::MakeLocalMediaURL(TEXT("E:\\My Videos\\demo 01.mp4")),
		TEXT("awvlocal://local/E:/My%20Videos/demo%2001.mp4"));

#if !PLATFORM_WINDOWS
	return true;
#else
	if (!FApp::CanEverRender() || !GDynamicRHI || GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::Null)
	{
		AddInfo(TEXT("Skipping live H.264 playback test in headless NullRHI mode."));
		return true;
	}

	const FString TestMp4Path = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Temp/awv_test_h264.mp4")));
	FString EncodeErr;
	if (!TestTrue(FString::Printf(TEXT("Generate real H.264 MP4 via Media Foundation (%s)"), *EncodeErr),
		GenerateSyntheticH264Mp4(TestMp4Path, 320, 180, 30, EncodeErr)))
	{
		AddError(EncodeErr);
		return false;
	}

	const FString VideoUrl = UAcceleratedWebView::MakeLocalMediaURL(TestMp4Path);

	UAcceleratedWebViewSubsystem* Subsystem = GEngine ? GEngine->GetEngineSubsystem<UAcceleratedWebViewSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("UAcceleratedWebViewSubsystem must exist"), Subsystem))
	{
		return false;
	}

	UAcceleratedWebViewTexture* TestTex = NewObject<UAcceleratedWebViewTexture>(GetTransientPackage(), NAME_None, RF_Transient);
	TestTex->AddToRoot();
	TestTex->UpdateResource();
	FlushRenderingCommands();

	// Place the H.264 <video> centered over a transparent page, verify:
	//  - video.canPlayType('video/mp4; codecs="avc1.42E01E"') === "probably"
	//  - HTTP 206 Partial Content Range response via awvlocal://
	//  - Real H.264 decode & active frame playback advancing currentTime + rendering opaque video pixels into GPU shared texture!
	const FString Html = FString::Printf(TEXT(
		"<!DOCTYPE html><html><body style='margin:0;width:100vw;height:100vh;background:transparent;'>"
		"<video id='bgv' autoplay loop muted playsinline style='position:fixed;left:25vw;top:25vh;width:50vw;height:50vh;object-fit:cover;' src='%s'></video>"
		"<script>"
		"const v = document.getElementById('bgv');"
		"const canPlay = v.canPlayType('video/mp4; codecs=\"avc1.42E01E\"');"
		"if (window.ue5) window.ue5('H264CodecCheck', canPlay);"
		"fetch('%s', { headers: { Range: 'bytes=0-255' } }).then(r => {"
		"  if (window.ue5) window.ue5('RangeCheck', r.status + '|' + (r.headers.get('content-range') || ''));"
		"}).catch(e => { if (window.ue5) window.ue5('RangeCheck', 'ERR:' + e.message); });"
		"v.addEventListener('error', () => { if (window.ue5) window.ue5('VideoErr', String(v.error ? v.error.code : -1)); });"
		"setInterval(() => {"
		"  if (v.readyState >= 2 && v.videoWidth > 0 && v.currentTime > 0.05) {"
		"    if (window.ue5) window.ue5('VideoPlaying', v.videoWidth + 'x' + v.videoHeight + '|' + v.readyState + '|' + v.currentTime.toFixed(2));"
		"  }"
		"}, 100);"
		"</script></body></html>"),
		*VideoUrl,
		*VideoUrl);

	FAcceleratedWebViewCreateOptions Opts;
	Opts.Width = 640;
	Opts.Height = 360;
	Opts.DeviceScaleFactor = 1.0f;
	Opts.TargetFrameRate = 60;
	Opts.bTransparentBackground = true;
	Opts.bUseGpuSharedTexture = true;
	Opts.AlphaThreshold = 10;
	Opts.InitialHtml = Html;

	TSharedPtr<FAcceleratedWebViewSession> Session = Subsystem->CreateWebViewSession(Opts, TestTex);
	if (!TestTrue(TEXT("H.264 media test session created"), Session.IsValid()))
	{
		TestTex->RemoveFromRoot();
		return false;
	}

	FString CodecSupport;
	FString RangeResult;
	FString PlayingReport;
	FString VideoErr;

	Session->OnJsMessage.BindLambda([&](const FString& EventName, const FString& Payload)
	{
		if (EventName == TEXT("H264CodecCheck"))      { CodecSupport = Payload; }
		else if (EventName == TEXT("RangeCheck"))     { RangeResult = Payload; }
		else if (EventName == TEXT("VideoPlaying"))   { PlayingReport = Payload; }
		else if (EventName == TEXT("VideoErr"))       { VideoErr = Payload; }
	});

	const double StartSec = FPlatformTime::Seconds();
	bool bCenterOpaque = false;
	bool bCornerTransparent = false;
	FAcceleratedWebViewStats Stats;

	while (FPlatformTime::Seconds() - StartSec < 10.0)
	{
		Subsystem->PumpMessagesNow();
		Session->SyncLatestFrameToTexture();
		FlushRenderingCommands();

		Stats = Session->GetRuntimeStats(false);
		if (!PlayingReport.IsEmpty() && !RangeResult.IsEmpty() && Stats.AlphaMaskResolution.X > 0 && Stats.TotalAcceleratedFrames >= 2)
		{
			bCenterOpaque = Session->EvaluateHitTest(0.50f, 0.50f, EWebViewHitTestMode::AlphaMaskOnly, 320, 180, false);
			bCornerTransparent = !Session->EvaluateHitTest(0.05f, 0.05f, EWebViewHitTestMode::AlphaMaskOnly, 32, 18, false);
			if (bCenterOpaque && bCornerTransparent)
			{
				break;
			}
		}
		FPlatformProcess::Sleep(0.05f);
	}

	AddInfo(FString::Printf(
		TEXT("Live H.264 Test -> RHI=%s | GpuShared=%d | CanPlayH264='%s' | Range='%s' | Playing='%s' | VideoErr='%s' | CenterOpaque=%d | CornerTrans=%d | URL=%s"),
		*Stats.ActiveRHI,
		Stats.bGpuSharedTextureActive ? 1 : 0,
		*CodecSupport,
		*RangeResult,
		*PlayingReport,
		*VideoErr,
		bCenterOpaque ? 1 : 0,
		bCornerTransparent ? 1 : 0,
		*VideoUrl));

	TestEqual(TEXT("CEF runtime MUST natively support H.264 (canPlayType == 'probably')"), CodecSupport, TEXT("probably"));
	TestTrue(TEXT("awvlocal:// MUST return HTTP 206 Partial Content with Content-Range bytes 0-255/..."),
		RangeResult.StartsWith(TEXT("206|bytes 0-255/")));
	TestTrue(TEXT("H.264 <video> must report zero playback error"), VideoErr.IsEmpty());
	TestTrue(TEXT("H.264 <video> must decode 320x180 frames and actively advance currentTime"),
		PlayingReport.StartsWith(TEXT("320x180|")));
	TestTrue(TEXT("Rendered H.264 video frames must appear opaque in GPU shared texture center while corners stay transparent"),
		bCenterOpaque && bCornerTransparent);

	Session->Close();
	Session.Reset();
	FlushRenderingCommands();
	TestTex->RemoveFromRoot();
	Subsystem->ShutdownHostProcess();
	IFileManager::Get().Delete(*TestMp4Path, false, true, true);
	return true;
#endif
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAwvRemoteDevToolsAndCloseGuardTest,
	"AcceleratedWebView.DevTools.RemoteConsoleAndCloseGuard",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

bool FAwvRemoteDevToolsAndCloseGuardTest::RunTest(const FString& /*Parameters*/)
{
	if (!FApp::CanEverRender() || !GDynamicRHI || GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::Null)
	{
		AddInfo(TEXT("Skipping live Remote DevTools test in headless NullRHI mode."));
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

	const FString TestHtml = TEXT(
		"<!DOCTYPE html><html><body style='margin:0;width:100vw;height:100vh;background:#102030;'>"
		"<script>"
		"window.addEventListener('load', () => { if(window.ue5) window.ue5('DevPageLoaded', '1'); });"
		"</script></body></html>");

	FAcceleratedWebViewCreateOptions Opts;
	Opts.Width = 640;
	Opts.Height = 360;
	Opts.DeviceScaleFactor = 1.0f;
	Opts.TargetFrameRate = 60;
	Opts.bTransparentBackground = false;
	Opts.bUseGpuSharedTexture = true;
	Opts.InitialHtml = TestHtml;

	TSharedPtr<FAcceleratedWebViewSession> Session = Subsystem->CreateWebViewSession(Opts, TestTex);
	if (!TestTrue(TEXT("DevTools test session created"), Session.IsValid()))
	{
		TestTex->RemoveFromRoot();
		return false;
	}

	bool bPageLoaded = false;
	bool bAliveAfterWindowClose = false;
	Session->OnJsMessage.BindLambda([&](const FString& EventName, const FString& /*Payload*/)
	{
		if (EventName == TEXT("DevPageLoaded"))        { bPageLoaded = true; }
		else if (EventName == TEXT("StillAlivePing"))  { bAliveAfterWindowClose = true; }
	});

	const double StartSec = FPlatformTime::Seconds();
	FString DirectDevToolsUrl;
	FString RawJson;
	bool bTriggeredWindowClose = false;
	bool bSentAliveCheck = false;

	while (FPlatformTime::Seconds() - StartSec < 8.0)
	{
		Subsystem->PumpMessagesNow();
		Session->SyncLatestFrameToTexture();
		FlushRenderingCommands();

		if (bPageLoaded && DirectDevToolsUrl.IsEmpty())
		{
			FString JsonTmp;
			const FString Candidate = Session->ResolveRemoteDevToolsDirectUrl(300, &JsonTmp);
			if (!JsonTmp.IsEmpty() && Candidate.Contains(TEXT("devtools")))
			{
				DirectDevToolsUrl = Candidate;
				RawJson = JsonTmp;
			}
		}

		// Simulate a webpage anti-F12 script calling window.close(): DoClose MUST block it so the frontend never exits!
		if (bPageLoaded && !DirectDevToolsUrl.IsEmpty() && !bTriggeredWindowClose)
		{
			bTriggeredWindowClose = true;
			Session->ExecuteJavascript(TEXT("window.close();"));
		}
		else if (bTriggeredWindowClose && !bSentAliveCheck && (FPlatformTime::Seconds() - StartSec > 1.5))
		{
			bSentAliveCheck = true;
			Session->ExecuteJavascript(TEXT("if (window.ue5) window.ue5('StillAlivePing', 'ok');"));
		}

		if (bAliveAfterWindowClose && !DirectDevToolsUrl.IsEmpty())
		{
			break;
		}
		FPlatformProcess::Sleep(0.05f);
	}

	const FString IndexUrl = Session->GetRemoteDevToolsIndexUrl();
	AddInfo(FString::Printf(
		TEXT("Live Remote DevTools Test -> IndexUrl=%s | DirectUrl=%s | JsonLen=%d | AliveAfterWindowClose=%d | HostReady=%d"),
		*IndexUrl,
		*DirectDevToolsUrl,
		RawJson.Len(),
		bAliveAfterWindowClose ? 1 : 0,
		Subsystem->IsHostReady() ? 1 : 0));

	TestFalse(TEXT("Remote DevTools index URL must be active (http://127.0.0.1:<port>)"), IndexUrl.IsEmpty());
	TestTrue(TEXT("Remote DevTools /json/list MUST return a direct inspector URL for frontend console debugging"),
		DirectDevToolsUrl.Contains(TEXT("devtools")) && RawJson.Contains(TEXT("webSocketDebuggerUrl")));
	TestTrue(TEXT("Webpage calling window.close() MUST be blocked by DoClose so the embedded frontend stays alive"),
		bAliveAfterWindowClose && Subsystem->IsHostReady());

	Session->Close();
	Session.Reset();
	FlushRenderingCommands();
	TestTex->RemoveFromRoot();
	Subsystem->ShutdownHostProcess();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
