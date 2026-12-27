// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "AcceleratedWebViewTypes.generated.h"

/**
 * 透明区域鼠标穿透判定模式。
 */
UENUM(BlueprintType)
enum class EWebViewHitTestMode : uint8
{
	/** 像素级 Alpha 阈值与前端 CSS pointer-events:none / data-ue-passthrough 协同判定（推荐） */
	AlphaAndCssHybrid UMETA(DisplayName = "Alpha 像素 + CSS pointer-events 协同（推荐）"),

	/** 仅依据 GPU 降采样 Alpha 掩码判定（0 前端代码侵入，Alpha <= 阈值自动穿透） */
	AlphaMaskOnly UMETA(DisplayName = "仅像素级 Alpha 掩码穿透"),

	/** 仅依据前端 DOM 的 CSS pointer-events / data-ue-passthrough 判定 */
	CssPointerEventsOnly UMETA(DisplayName = "仅前端 CSS pointer-events 穿透"),

	/** 禁用透明穿透，全屏拦截所有鼠标事件（传统模式） */
	OpaqueBlockAll UMETA(DisplayName = "关闭穿透（全屏拦截）")
};

/**
 * 共享纹理 WebView 运行时性能与状态遥测结构体。
 */
USTRUCT(BlueprintType)
struct ACCELERATEDWEBVIEW_API FAcceleratedWebViewStats
{
	GENERATED_BODY()

	/** 当前是否正运行在 GPU 零拷贝共享纹理路径 */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "GPU共享纹理激活"))
	bool bGpuSharedTextureActive = false;

	/** 当前 UE 使用的图形 RHI（D3D12 / D3D11 / Vulkan） */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "当前RHI"))
	FString ActiveRHI;

	/** 实际渲染纹理物理像素尺寸 */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "物理像素分辨率"))
	FIntPoint TextureResolution = FIntPoint::ZeroValue;

	/** 1/8 Alpha 穿透掩码分辨率 */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "Alpha掩码分辨率"))
	FIntPoint AlphaMaskResolution = FIntPoint::ZeroValue;

	/** 宿主 CEF 128 实测帧提交速率 (FPS) */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "宿主实测FPS"))
	float HostFps = 0.0f;

	/** 宿主侧单帧 GPU 显存拷贝耗时（微秒） */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "GPU拷贝耗时(微秒)"))
	int32 GpuCopyMicros = 0;

	/** 宿主侧 1/8 Alpha 降采样与异步回读耗时（微秒） */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "Alpha降采样耗时(微秒)"))
	int32 AlphaDownsampleMicros = 0;

	/** 累计 GPU 共享纹理帧数 */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "累计GPU加速帧"))
	int64 TotalAcceleratedFrames = 0;

	/** 累计软件回退帧数 */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "累计软件回退帧"))
	int64 TotalSoftwareFrames = 0;

	/** 当前光标是否停留在非透明网页 UI 之上（false 表示穿透到 UE 画面） */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "光标命中UI"))
	bool bCursorOverUi = false;

	/** 最近一次错误信息（无错误为空） */
	UPROPERTY(BlueprintReadOnly, Category = "WebView|Stats", meta = (DisplayName = "最近错误"))
	FString LastError;
};

struct FAcceleratedWebViewCreateOptions
{
	uint32 Width = 1280;
	uint32 Height = 720;
	float DeviceScaleFactor = 1.0f;
	uint32 TargetFrameRate = 60;
	bool bTransparentBackground = true;
	bool bUseGpuSharedTexture = true;
	uint32 AlphaThreshold = 10;
	float ZoomFactor = 1.0f;
	bool bMuteAudio = false;
	bool bAllowContextMenu = false;
	FString InitialUrl;
	FString InitialHtml;
};
