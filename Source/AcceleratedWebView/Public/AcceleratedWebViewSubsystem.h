// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/EngineSubsystem.h"
#include "Containers/Ticker.h"
#include "AcceleratedWebViewTypes.h"
#include "AcceleratedWebViewSubsystem.generated.h"

class FAcceleratedWebViewHostManager;
class FAcceleratedWebViewSession;
class UAcceleratedWebViewTexture;

/**
 * Engine-lifetime subsystem managing the shared out-of-process CEF 128 GPU rendering daemon.
 * Keeps browser processes isolated from UE 5.3's legacy CEF 90 DLLs and cleans up cleanly on shutdown.
 */
UCLASS()
class ACCELERATEDWEBVIEW_API UAcceleratedWebViewSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/** Creates a new shared-texture WebView session backed by the CEF 128 daemon. */
	TSharedPtr<FAcceleratedWebViewSession> CreateWebViewSession(
		const FAcceleratedWebViewCreateOptions& Options,
		UAcceleratedWebViewTexture* TargetTexture);

	/** Pumps IPC callbacks immediately (useful in automation tests). */
	void PumpMessagesNow();

	/** Returns true if the CEF 128 Host process has finished initializing and connected. */
	UFUNCTION(BlueprintCallable, Category = "AcceleratedWebView", meta = (DisplayName = "宿主进程是否就绪"))
	bool IsHostReady() const;

	/** Returns active UE RHI name ("D3D12", "D3D11", "Vulkan"). */
	UFUNCTION(BlueprintCallable, Category = "AcceleratedWebView", meta = (DisplayName = "获取当前图形RHI"))
	FString GetActiveRHIName() const;

	/** Explicitly shuts down the background CEF 128 Host daemon (auto-restarts on next CreateWebViewSession). */
	UFUNCTION(BlueprintCallable, Category = "AcceleratedWebView", meta = (DisplayName = "关闭WebView宿主进程"))
	void ShutdownHostProcess();

	/** Global CVar accessors for runtime A/B profiling */
	static bool IsGpuSharedTextureCVarEnabled();
	static float GetRenderScaleCVarOverride();
	static bool IsHitTestDebugOverlayEnabled();
	static bool IsConsoleMirrorToUeLogEnabled();

private:
	bool HandleTick(float DeltaTime);

private:
	TSharedPtr<FAcceleratedWebViewHostManager> HostManager;
	FTSTicker::FDelegateHandle TickerHandle;
	float StatsLogAccumulator = 0.0f;
};
