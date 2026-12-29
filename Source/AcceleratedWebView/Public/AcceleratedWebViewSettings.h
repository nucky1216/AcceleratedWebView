// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "AcceleratedWebViewSettings.generated.h"

/**
 * AcceleratedWebView 插件全局配置（Project Settings -> Plugins -> Accelerated WebView）。
 */
UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "Accelerated WebView (CEF 128)"))
class ACCELERATEDWEBVIEW_API UAcceleratedWebViewSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UAcceleratedWebViewSettings();

	/** 自定义 CEF 128 Runtime DLL 目录（留空时自动按顺序查找：插件 Binaries/Win64/CEF128Runtime -> 本机 UE 5.8 CEF 128 目录） */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Runtime", meta = (DisplayName = "自定义CEF128运行时目录"))
	FDirectoryPath CustomCefRuntimeDirectory;

	/** 默认启用 GPU 零拷贝共享纹理 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Performance", meta = (DisplayName = "默认启用GPU共享纹理"))
	bool bEnableGpuSharedTextureByDefault = true;

	/** 默认网页提交帧率上限（建议 60 或 120） */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Performance", meta = (DisplayName = "默认目标帧率", ClampMin = "15", ClampMax = "240"))
	int32 DefaultTargetFrameRate = 60;

	/** 默认 4K 友好渲染缩放系数（1.0 为原生分辨率；4K 下可设为 0.5~1.0 平衡清晰度与填充率） */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Performance", meta = (DisplayName = "默认渲染缩放比", ClampMin = "0.25", ClampMax = "2.0"))
	float DefaultWebRenderScale = 1.0f;

	/** Chrome Remote DevTools 远程调试端口（0 表示禁用，推荐 9222；端口被占用时自动向后顺延寻找空闲端口；按 F12 自动用外部浏览器打开完整前端控制台，打包版同样稳定零崩溃） */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Debug", meta = (DisplayName = "远程DevTools调试端口", ClampMin = "0", ClampMax = "65535"))
	int32 RemoteDebuggingPort = 9222;

	/** 优先通过外部系统浏览器打开远程 Chrome DevTools 控制台（强烈推荐开启，彻底避免 CEF 128+ OSR 进程内弹窗在打包版中崩溃或关闭控制台连带退出前端） */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Debug", meta = (DisplayName = "F12使用外部浏览器打开控制台"))
	bool bPreferExternalBrowserDevTools = true;

	/** 允许前端通过 awvlocal:// 流式协议（支持 HTTP 206 Range 跳转与循环）直接播放本地 MP4/H.264/WebM 背景视频 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Media", meta = (DisplayName = "允许本地媒体流式协议 (awvlocal://)"))
	bool bEnableLocalMediaScheme = true;

	/** 解析实际可用的 CEF 128 运行时目录路径（校验 libcef.dll 存在） */
	FString ResolveCefRuntimeDirectory() const;

	/** 解析独立宿主进程 AcceleratedWebViewHost.exe 路径 */
	FString ResolveHostExecutablePath() const;
};
