// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/Widget.h"
#include "AcceleratedWebViewTypes.h"
#include "AcceleratedWebViewWidget.generated.h"

class SAcceleratedWebView;
class FAcceleratedWebViewSession;
class UAcceleratedWebViewTexture;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FAwvUrlChangedEvent, const FString&, NewUrl);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FAwvTitleChangedEvent, const FString&, NewTitle);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FAwvLoadStateChangedEvent, bool, bIsLoading, bool, bCanGoBack, bool, bCanGoForward, int32, HttpStatusCode);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FAwvJsMessageEvent, const FString&, EventName, const FString&, JsonPayload);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FAwvConsoleMessageEvent, const FString&, Message, const FString&, Source, int32, LineNumber);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FAwvHitTestStateChangedEvent, bool, bIsPointerOverUi);

/**
 * 全屏高性能共享纹理 UMG WebView 控件（基于独立 CEF 128 宿主 + D3D12/D3D11/Vulkan GPU 零拷贝共享纹理 + 透明区域零延迟鼠标穿透）。
 * 直接拖入全局 UMG 蓝图的 CanvasPanel 设为全屏拉伸，并在事件图表中调用 LoadURL 节点即可加载指定前端网页。
 */
UCLASS(BlueprintType, Blueprintable, meta = (DisplayName = "Accelerated WebView (GPU Shared)"))
class ACCELERATEDWEBVIEW_API UAcceleratedWebView : public UWidget
{
	GENERATED_BODY()

public:
	UAcceleratedWebView(const FObjectInitializer& ObjectInitializer);

	// ---- 内容与缩放配置 ----

	/** 初始加载的网页 URL（留空则默认透明空白，等待 UMG 图表调用 LoadURL 节点加载；支持 http://、https://、file:/// 或 "awv://demo"） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Content", meta = (DisplayName = "初始URL"))
	FString InitialURL;

	/** 可选初始内联 HTML（非空时优先于 InitialURL 加载） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Content", meta = (DisplayName = "初始内联HTML", MultiLine = "true"))
	FString InitialHTML;

	/** 页面无损缩放倍率（1.0 为 100%；在 4K 屏下设为 1.5~2.0 可在保持矢量锐利的同时放大 1080p 设计稿 UI） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Content", meta = (DisplayName = "页面缩放倍率", ClampMin = "0.25", ClampMax = "4.0", UIMin = "0.5", UIMax = "3.0"))
	float ZoomFactor = 1.0f;

	// ---- 透明穿透与交互配置（对齐 XiWebView / DBBrowser 直觉习惯） ----

	/** 启用透明背景合成（前端需配置 html, body { background: transparent; }） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Transparency & Input", meta = (DisplayName = "启用透明背景"))
	bool bTransparentBackground = true;

	/** 允许鼠标穿透网页透明区域与底层 UE 3D 画面及下层 UMG 控件交互 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Transparency & Input", meta = (DisplayName = "启用鼠标透明穿透"))
	bool bEnableMouseTransparency = true;

	/** 透明区域鼠标穿透判定模式 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Transparency & Input", meta = (DisplayName = "透明穿透模式", EditCondition = "bEnableMouseTransparency"))
	EWebViewHitTestMode HitTestMode = EWebViewHitTestMode::AlphaAndCssHybrid;

	/** 像素级 Alpha 穿透阈值（0~255）：Alpha <= 该值的区域自动将鼠标穿透给 UE 3D 画面 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Transparency & Input", meta = (DisplayName = "Alpha穿透阈值 (0-255)", ClampMin = "0", ClampMax = "255", EditCondition = "bEnableMouseTransparency"))
	int32 AlphaThreshold = 10;

	/** 是否允许网页控件获取键盘焦点并接收按键输入（关闭后可防止网页抢走 WASD / ESC 等游戏快捷键） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Transparency & Input", meta = (DisplayName = "允许键盘输入"))
	bool bEnableKeyboardInput = true;

	/** 鼠标悬停在网页不透明 UI 上时是否允许滚动网页（关闭则滚轮始终穿透给 UE 缩放镜头） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Transparency & Input", meta = (DisplayName = "允许鼠标滚轮"))
	bool bEnableMouseWheel = true;

	/** 是否允许浏览器原生右键菜单（默认关闭，防止右键误弹出英文菜单影响大屏体验） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Transparency & Input", meta = (DisplayName = "允许浏览器右键菜单"))
	bool bAllowContextMenu = false;

	// ---- 渲染性能与音视频调试配置 ----

	/** 网页渲染目标帧率 (FPS)：支持 1~240，常用 30 / 60 / 120 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Performance & Audio", meta = (DisplayName = "网页渲染帧率 (FPS)", ClampMin = "1", ClampMax = "240", UIMin = "15", UIMax = "120"))
	int32 TargetFrameRate = 60;

	/** 启用 GPU 零拷贝共享纹理（关闭则回退 CPU 共享内存，用于 A/B 性能对比） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Performance & Audio", meta = (DisplayName = "启用GPU共享纹理"))
	bool bUseGpuSharedTexture = true;

	/** 4K 渲染分辨率缩放系数（1.0 为原生分辨率；4K 屏幕下可设为 0.5~1.0 动态平衡像素填充率与清晰度） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Performance & Audio", meta = (DisplayName = "渲染分辨率缩放比", ClampMin = "0.25", ClampMax = "2.0", UIMin = "0.5", UIMax = "1.5"))
	float WebRenderScale = 1.0f;

	/** 网页音频静音开关 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Performance & Audio", meta = (DisplayName = "网页静音"))
	bool bMuteAudio = false;

	/** 聚焦网页时是否允许按 F12 快捷弹出 Chromium DevTools 开发者工具 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WebView|Performance & Audio", meta = (DisplayName = "允许F12打开DevTools"))
	bool bAllowDevToolsShortcut = true;

	// ---- 蓝图事件委托 ----

	/** 页面地址变化时触发 */
	UPROPERTY(BlueprintAssignable, Category = "WebView|Events", meta = (DisplayName = "URL变化时"))
	FAwvUrlChangedEvent OnUrlChanged;

	/** 页面标题变化时触发 */
	UPROPERTY(BlueprintAssignable, Category = "WebView|Events", meta = (DisplayName = "标题变化时"))
	FAwvTitleChangedEvent OnTitleChanged;

	/** 页面加载状态变化时触发 */
	UPROPERTY(BlueprintAssignable, Category = "WebView|Events", meta = (DisplayName = "加载状态变化时"))
	FAwvLoadStateChangedEvent OnLoadStateChanged;

	/** 前端调用 window.ue5(eventName, data) 或 window.ue.send(eventName, data) 时触发 */
	UPROPERTY(BlueprintAssignable, Category = "WebView|Events", meta = (DisplayName = "收到前端JS消息时"))
	FAwvJsMessageEvent OnJsMessage;

	/** 前端输出 console 日志时触发 */
	UPROPERTY(BlueprintAssignable, Category = "WebView|Events", meta = (DisplayName = "控制台日志时"))
	FAwvConsoleMessageEvent OnConsoleMessage;

	/** 鼠标在「穿透 UE 画面」与「悬停网页不透明 UI」之间切换时触发 */
	UPROPERTY(BlueprintAssignable, Category = "WebView|Events", meta = (DisplayName = "穿透状态切换时"))
	FAwvHitTestStateChangedEvent OnHitTestStateChanged;

	// ---- 蓝图导航与通信节点 ----

	/** 加载指定网页 URL（支持 http://、https://、file:/// 或 "awv://demo"） */
	UFUNCTION(BlueprintCallable, Category = "WebView", meta = (DisplayName = "加载URL"))
	void LoadURL(const FString& NewURL);

	/** 直接加载 HTML 字符串 */
	UFUNCTION(BlueprintCallable, Category = "WebView", meta = (DisplayName = "加载HTML字符串"))
	void LoadHTML(const FString& HtmlContent);

	/** 刷新当前页面 */
	UFUNCTION(BlueprintCallable, Category = "WebView", meta = (DisplayName = "刷新页面"))
	void Reload();

	/** 停止当前页面加载 */
	UFUNCTION(BlueprintCallable, Category = "WebView", meta = (DisplayName = "停止加载"))
	void StopLoad();

	/** 后退 */
	UFUNCTION(BlueprintCallable, Category = "WebView", meta = (DisplayName = "后退"))
	void GoBack();

	/** 前进 */
	UFUNCTION(BlueprintCallable, Category = "WebView", meta = (DisplayName = "前进"))
	void GoForward();

	/** 在网页主 Frame 执行 JavaScript 代码 */
	UFUNCTION(BlueprintCallable, Category = "WebView", meta = (DisplayName = "执行JavaScript"))
	void ExecuteJavascript(const FString& ScriptText);

	/** 向前端派发结构化 JSON 消息（前端通过 window.ue.onMessage(EventName, cb) 接收） */
	UFUNCTION(BlueprintCallable, Category = "WebView", meta = (DisplayName = "向前端发送JSON消息"))
	void SendJsonMessage(const FString& EventName, const FString& JsonPayload);

	// ---- 蓝图运行时参数控制节点（对齐 XiWebView / DBBrowser） ----

	/** 运行时开关鼠标透明穿透（true = 透明区穿透交互 UE 画面；false = 全屏拦截鼠标） */
	UFUNCTION(BlueprintCallable, Category = "WebView|Transparency & Input", meta = (DisplayName = "设置鼠标透明穿透"))
	void SetMouseTransparency(bool bEnable);

	/** 运行时切换透明穿透模式 */
	UFUNCTION(BlueprintCallable, Category = "WebView|Transparency & Input", meta = (DisplayName = "设置透明穿透模式"))
	void SetHitTestMode(EWebViewHitTestMode NewMode);

	/** 运行时调整 Alpha 穿透阈值（0~255） */
	UFUNCTION(BlueprintCallable, Category = "WebView|Transparency & Input", meta = (DisplayName = "设置Alpha穿透阈值"))
	void SetAlphaThreshold(int32 NewThreshold);

	/** 运行时开关网页键盘输入 */
	UFUNCTION(BlueprintCallable, Category = "WebView|Transparency & Input", meta = (DisplayName = "设置允许键盘输入"))
	void SetKeyboardInputEnabled(bool bEnable);

	/** 运行时开关网页鼠标滚轮 */
	UFUNCTION(BlueprintCallable, Category = "WebView|Transparency & Input", meta = (DisplayName = "设置允许鼠标滚轮"))
	void SetMouseWheelEnabled(bool bEnable);

	/** 运行时开关浏览器原生右键菜单 */
	UFUNCTION(BlueprintCallable, Category = "WebView|Transparency & Input", meta = (DisplayName = "设置允许右键菜单"))
	void SetContextMenuEnabled(bool bEnable);

	/** 运行时动态调整网页渲染目标帧率（1~240 FPS） */
	UFUNCTION(BlueprintCallable, Category = "WebView|Performance & Audio", meta = (DisplayName = "设置网页渲染帧率"))
	void SetTargetFrameRate(int32 NewFrameRate);

	/** 运行时调整 4K 渲染分辨率缩放系数（0.25~2.0） */
	UFUNCTION(BlueprintCallable, Category = "WebView|Performance & Audio", meta = (DisplayName = "设置渲染分辨率缩放"))
	void SetWebRenderScale(float NewScale);

	/** 运行时调整页面缩放倍率（0.25~4.0，如 1.5 表示 150% 无损放大） */
	UFUNCTION(BlueprintCallable, Category = "WebView|Content", meta = (DisplayName = "设置页面缩放倍率"))
	void SetZoomFactor(float NewZoomFactor);

	/** 运行时设置网页静音 */
	UFUNCTION(BlueprintCallable, Category = "WebView|Performance & Audio", meta = (DisplayName = "设置网页静音"))
	void SetAudioMuted(bool bMuted);

	/** 弹出前端控制台 DevTools（默认通过外部浏览器安全打开远程 Chrome 控制台，打包版同样稳定零崩溃） */
	UFUNCTION(BlueprintCallable, Category = "WebView|Debug", meta = (DisplayName = "打开开发者工具DevTools"))
	void OpenDevTools();

	/** 获取当前前端远程 Chrome 控制台调试地址（例如 http://127.0.0.1:9222），供前端同事在浏览器直接连接调试 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView|Debug", meta = (DisplayName = "获取控制台调试地址"))
	FString GetDevToolsURL() const;

	// ---- 状态查询纯节点 ----

	/** 获取当前页面 URL */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView", meta = (DisplayName = "获取当前URL"))
	FString GetCurrentURL() const;

	/** 获取当前页面标题 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView", meta = (DisplayName = "获取页面标题"))
	FString GetTitleText() const;

	/** 当前页面是否正在加载中 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView", meta = (DisplayName = "是否正在加载"))
	bool IsLoading() const;

	/** 是否可后退 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView", meta = (DisplayName = "能否后退"))
	bool CanGoBack() const;

	/** 是否可前进 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView", meta = (DisplayName = "能否前进"))
	bool CanGoForward() const;

	/** 获取当前实时共享纹理（可用于 3D 场景材质大屏渲染） */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView", meta = (DisplayName = "获取共享渲染纹理"))
	UAcceleratedWebViewTexture* GetRenderTexture() const { return RenderTexture; }

	/** 获取实时性能与 GPU 共享纹理遥测统计 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView|Stats", meta = (DisplayName = "获取运行时性能统计"))
	FAcceleratedWebViewStats GetRuntimeStats() const;

	/** 当前鼠标是否悬停在网页非透明 UI 上（false 表示处于透明穿透状态） */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView|Transparency & Input", meta = (DisplayName = "鼠标是否命中网页UI"))
	bool IsPointerOverWebUI() const;

	/** 返回内置 4K 透明穿透测试页的 file:/// URL */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView|Debug", meta = (DisplayName = "获取内置测试页URL"))
	static FString GetBuiltInDemoPageURL();

	/**
	 * 将本地磁盘文件路径（如 "D:\\Videos\\bg.mp4" 或项目相对路径 "Content/Movies/bg.mp4"）
	 * 转换为可供任意内嵌网页 <video src="..."> 跨域流式播放的 awvlocal:// URL（完整支持 HTTP 206 Range 循环与拖拽）。
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "WebView|Media", meta = (DisplayName = "本地路径转视频URL (awvlocal)"))
	static FString MakeLocalMediaURL(const FString& LocalFilePath);

	//~ UWidget interface
	virtual void SynchronizeProperties() override;
	virtual void ReleaseSlateResources(bool bReleaseChildren) override;
#if WITH_EDITOR
	virtual const FText GetPaletteCategory() override;
#endif

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;

private:
	FString ResolveEffectiveUrl(const FString& InUrl) const;
	void EnsureSessionCreated();
	void DestroySession();
	void PushRenderConfigToSession();

private:
	UPROPERTY(Transient)
	TObjectPtr<UAcceleratedWebViewTexture> RenderTexture;

	TSharedPtr<FAcceleratedWebViewSession> ActiveSession;
	TSharedPtr<SAcceleratedWebView> SlateWidget;
};
