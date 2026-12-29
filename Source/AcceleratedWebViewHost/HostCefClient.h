// CEF 128 App & Browser Client for AcceleratedWebViewHost.exe.

#pragma once

#include "HostGpuBridge.h"
#include "AcceleratedWebViewIPCProtocol.h"

#include "include/cef_app.h"
#include "include/cef_browser.h"
#include "include/cef_client.h"
#include "include/cef_context_menu_handler.h"
#include "include/cef_display_handler.h"
#include "include/cef_dom.h"
#include "include/cef_life_span_handler.h"
#include "include/cef_load_handler.h"
#include "include/cef_render_handler.h"
#include "include/cef_render_process_handler.h"
#include "include/cef_scheme.h"
#include "include/cef_v8.h"
#include "include/cef_version.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using FPipeSendFunc = std::function<void(AWVProtocol::EPipeMessageType MsgType, uint32_t ViewId, const void* Data, uint32_t Size)>;

class FAwvCefClient
	: public CefClient
	, public CefRenderHandler
	, public CefLifeSpanHandler
	, public CefDisplayHandler
	, public CefLoadHandler
	, public CefContextMenuHandler
{
public:
	FAwvCefClient(
		uint32_t InViewId,
		uint32_t InWidth,
		uint32_t InHeight,
		float InDeviceScaleFactor,
		bool InbUseGpuSharedTexture,
		float InZoomFactor,
		bool InbMuteAudio,
		bool InbAllowContextMenu,
		std::unique_ptr<FHostViewSurfaceBridge> InSurfaceBridge,
		FPipeSendFunc InPipeSend);

	virtual ~FAwvCefClient() override;

	void SetPendingUrl(const std::string& InUrl);
	void SetPendingHtml(const std::string& InHtml);
	void Resize(uint32_t NewWidth, uint32_t NewHeight, float NewDeviceScaleFactor);
	void UpdateRenderConfig(bool bUseGpu, uint32_t AlphaThreshold, uint32_t TargetFps, float InZoomFactor, bool bInMuteAudio, bool bInAllowContextMenu);
	void SetZoomFactor(float InZoomFactor);
	void SetAudioMuted(bool bMuted);
	void SetAllowContextMenu(bool bAllow);
	void CloseBrowser(bool bForceClose);

	CefRefPtr<CefBrowser> GetBrowser() const { return Browser; }
	FHostViewSurfaceBridge* GetSurfaceBridge() const { return SurfaceBridge.get(); }
	uint32_t GetViewId() const { return ViewId; }
	float GetDeviceScaleFactor() const { return DeviceScaleFactor.load(); }

	// CefClient
	virtual CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
	virtual CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
	virtual CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
	virtual CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
	virtual CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
	virtual bool OnProcessMessageReceived(
		CefRefPtr<CefBrowser> InBrowser,
		CefRefPtr<CefFrame> Frame,
		CefProcessId SourceProcess,
		CefRefPtr<CefProcessMessage> Message) override;

	// CefRenderHandler
	virtual void GetViewRect(CefRefPtr<CefBrowser> InBrowser, CefRect& Rect) override;
	virtual bool GetScreenInfo(CefRefPtr<CefBrowser> InBrowser, CefScreenInfo& ScreenInfo) override;
	virtual void OnPaint(
		CefRefPtr<CefBrowser> InBrowser,
		PaintElementType Type,
		const RectList& DirtyRects,
		const void* Buffer,
		int Width,
		int Height) override;
	virtual void OnAcceleratedPaint(
		CefRefPtr<CefBrowser> InBrowser,
		PaintElementType Type,
		const RectList& DirtyRects,
		const CefAcceleratedPaintInfo& Info) override;
	virtual void OnImeCompositionRangeChanged(
		CefRefPtr<CefBrowser> InBrowser,
		const CefRange& SelectedRange,
		const RectList& CharacterBounds) override;
	virtual void OnTextSelectionChanged(
		CefRefPtr<CefBrowser> InBrowser,
		const CefString& SelectedText,
		const CefRange& SelectedRange) override;

	// CefLifeSpanHandler
	virtual void OnAfterCreated(CefRefPtr<CefBrowser> InBrowser) override;
	virtual bool DoClose(CefRefPtr<CefBrowser> InBrowser) override;
	virtual void OnBeforeClose(CefRefPtr<CefBrowser> InBrowser) override;
	virtual bool OnBeforePopup(
		CefRefPtr<CefBrowser> InBrowser,
		CefRefPtr<CefFrame> Frame,
#if CEF_VERSION_MAJOR >= 131
		int PopupId,
#endif
		const CefString& TargetUrl,
		const CefString& TargetFrameName,
		CefLifeSpanHandler::WindowOpenDisposition TargetDisposition,
		bool UserGesture,
		const CefPopupFeatures& PopupFeatures,
		CefWindowInfo& WindowInfo,
		CefRefPtr<CefClient>& Client,
		CefBrowserSettings& Settings,
		CefRefPtr<CefDictionaryValue>& ExtraInfo,
		bool* NoJavascriptAccess) override;

	// CefDisplayHandler
	virtual void OnAddressChange(CefRefPtr<CefBrowser> InBrowser, CefRefPtr<CefFrame> Frame, const CefString& Url) override;
	virtual void OnTitleChange(CefRefPtr<CefBrowser> InBrowser, const CefString& Title) override;
	virtual bool OnConsoleMessage(CefRefPtr<CefBrowser> InBrowser, cef_log_severity_t Level, const CefString& Message, const CefString& Source, int Line) override;
	virtual bool OnCursorChange(CefRefPtr<CefBrowser> InBrowser, CefCursorHandle Cursor, cef_cursor_type_t Type, const CefCursorInfo& CustomCursorInfo) override;
	virtual bool OnTooltip(CefRefPtr<CefBrowser> InBrowser, CefString& Text) override;

	// CefLoadHandler
	virtual void OnLoadingStateChange(CefRefPtr<CefBrowser> InBrowser, bool IsLoading, bool CanGoBack, bool CanGoForward) override;
	virtual void OnLoadEnd(CefRefPtr<CefBrowser> InBrowser, CefRefPtr<CefFrame> Frame, int HttpStatusCode) override;
	virtual void OnLoadError(CefRefPtr<CefBrowser> InBrowser, CefRefPtr<CefFrame> Frame, ErrorCode InErrorCode, const CefString& ErrorText, const CefString& FailedUrl) override;

	// CefContextMenuHandler
	virtual void OnBeforeContextMenu(CefRefPtr<CefBrowser> InBrowser, CefRefPtr<CefFrame> Frame, CefRefPtr<CefContextMenuParams> Params, CefRefPtr<CefMenuModel> Model) override;

private:
	void NotifyHandlesUpdated();
	void FlushPendingAlphaOnUiThread(int RetriesRemaining);
	void ApplyBrowserZoomAndAudio();

private:
	uint32_t ViewId = 0;
	std::atomic<uint32_t> PhysicalWidth{ 1280 };
	std::atomic<uint32_t> PhysicalHeight{ 720 };
	std::atomic<float> DeviceScaleFactor{ 1.0f };
	std::atomic<bool> bUseGpuSharedTexture{ true };
	std::atomic<float> ZoomFactor{ 1.0f };
	std::atomic<bool> bMuteAudio{ false };
	std::atomic<bool> bAllowContextMenu{ false };
	std::atomic<bool> bAlphaFlushScheduled{ false };
	std::atomic<bool> bClosingByHost{ false };
	std::string LastTooltipUtf8;

	std::unique_ptr<FHostViewSurfaceBridge> SurfaceBridge;
	FPipeSendFunc PipeSend;
	CefRefPtr<CefBrowser> Browser;
	std::string PendingUrl;
	std::string PendingHtml;
	std::mutex PendingHtmlMutex;

	IMPLEMENT_REFCOUNTING(FAwvCefClient);
};

class FAwvCefApp
	: public CefApp
	, public CefBrowserProcessHandler
	, public CefRenderProcessHandler
{
public:
	FAwvCefApp(uint64_t InAdapterLuid, bool InbEnableGpuAcceleration, bool InbEnableRemoteDevTools = false);

	virtual CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
	virtual CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override { return this; }

	virtual void OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> Registrar) override;
	virtual void OnBeforeCommandLineProcessing(const CefString& ProcessType, CefRefPtr<CefCommandLine> CommandLine) override;
	virtual void OnContextCreated(CefRefPtr<CefBrowser> Browser, CefRefPtr<CefFrame> Frame, CefRefPtr<CefV8Context> Context) override;
	virtual void OnFocusedNodeChanged(CefRefPtr<CefBrowser> Browser, CefRefPtr<CefFrame> Frame, CefRefPtr<CefDOMNode> Node) override;

private:
	uint64_t AdapterLuid = 0;
	bool bEnableGpuAcceleration = true;
	bool bEnableRemoteDevTools = false;

	IMPLEMENT_REFCOUNTING(FAwvCefApp);
};
