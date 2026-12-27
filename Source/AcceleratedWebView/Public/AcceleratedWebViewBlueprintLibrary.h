// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "AcceleratedWebViewTypes.h"
#include "AcceleratedWebViewBlueprintLibrary.generated.h"

class UAcceleratedWebView;
class UUserWidget;

/**
 * 蓝图快捷函数库：支持在任意蓝图（如关卡蓝图 BeginPlay / PlayerController）中
 * 一键创建并全屏挂载支持透明穿透的 GPU 共享纹理 WebView 并加载指定 URL。
 */
UCLASS()
class ACCELERATEDWEBVIEW_API UAcceleratedWebViewBlueprintLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * 一键创建全屏容器 UserWidget + 挂载全屏 UAcceleratedWebView 并自动加载指定 URL（支持透明穿透 UE 画面）。
	 * 返回的 UAcceleratedWebView 可直接继续调用 LoadURL、SendJsonMessage 或绑定 OnJsMessage 蓝图委托。
	 */
	UFUNCTION(BlueprintCallable, Category = "AcceleratedWebView", meta = (WorldContext = "WorldContextObject", DisplayName = "创建并挂载全屏共享纹理WebView", AdvancedDisplay = "ZOrder,HitTestMode,WebRenderScale,TargetFrameRate"))
	static UAcceleratedWebView* CreateFullscreenWebView(
		UObject* WorldContextObject,
		UPARAM(DisplayName = "前端URL") const FString& InitialURL,
		UPARAM(DisplayName = "容器Widget") UUserWidget*& OutContainerWidget,
		UPARAM(DisplayName = "层级ZOrder") int32 ZOrder = 100,
		UPARAM(DisplayName = "透明穿透模式") EWebViewHitTestMode HitTestMode = EWebViewHitTestMode::AlphaAndCssHybrid,
		UPARAM(DisplayName = "渲染分辨率缩放") float WebRenderScale = 1.0f,
		UPARAM(DisplayName = "目标帧率") int32 TargetFrameRate = 60);

	/**
	 * 返回本机数字孪生中控平台默认本地服务 URL（http://127.0.0.1:8088/）。
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "AcceleratedWebView", meta = (DisplayName = "获取本地数字孪生前端URL"))
	static FString GetDefaultLocalDashboardURL(int32 Port = 8088);
};
