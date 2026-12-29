// CEF 128 App & Browser Client implementation for AcceleratedWebViewHost.exe.

#include "HostCefClient.h"
#include "HostLocalScheme.h"

#include "include/cef_parser.h"
#include "include/cef_task.h"
#include "include/base/cef_callback.h"
#include "include/wrapper/cef_closure_task.h"
#include "include/wrapper/cef_helpers.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
	AWVProtocol::ECursorShape MapCefCursorToProtocol(cef_cursor_type_t Type)
	{
		switch (Type)
		{
		case CT_NONE:                       return AWVProtocol::ECursorShape::None;
		case CT_HAND:                       return AWVProtocol::ECursorShape::Hand;
		case CT_IBEAM:
		case CT_VERTICALTEXT:               return AWVProtocol::ECursorShape::TextEditBeam;
		case CT_CROSS:                      return AWVProtocol::ECursorShape::Crosshairs;
		case CT_EASTRESIZE:
		case CT_WESTRESIZE:
		case CT_EASTWESTRESIZE:
		case CT_COLUMNRESIZE:               return AWVProtocol::ECursorShape::ResizeLeftRight;
		case CT_NORTHRESIZE:
		case CT_SOUTHRESIZE:
		case CT_NORTHSOUTHRESIZE:
		case CT_ROWRESIZE:                  return AWVProtocol::ECursorShape::ResizeUpDown;
		case CT_NORTHWESTRESIZE:
		case CT_SOUTHEASTRESIZE:
		case CT_NORTHWESTSOUTHEASTRESIZE:   return AWVProtocol::ECursorShape::ResizeSouthEast;
		case CT_NORTHEASTRESIZE:
		case CT_SOUTHWESTRESIZE:
		case CT_NORTHEASTSOUTHWESTRESIZE:   return AWVProtocol::ECursorShape::ResizeSouthWest;
		case CT_MOVE:
		case CT_MIDDLEPANNING:              return AWVProtocol::ECursorShape::CardinalCross;
		case CT_GRAB:                       return AWVProtocol::ECursorShape::GrabHand;
		case CT_GRABBING:                   return AWVProtocol::ECursorShape::GrabHandClosed;
		case CT_NOTALLOWED:
		case CT_NODROP:                     return AWVProtocol::ECursorShape::SlashedCircle;
		default:                            return AWVProtocol::ECursorShape::Default;
		}
	}

	// Native V8 handler injected into every renderer frame so web pages can call:
	//   window.ue5(eventName, payload)
	//   window.ue.send(eventName, payload)
	//   window.__awvReportCssHit(stateInt, x, y)
	class FAwvV8Handler : public CefV8Handler
	{
	public:
		virtual bool Execute(
			const CefString& Name,
			CefRefPtr<CefV8Value> /*Object*/,
			const CefV8ValueList& Arguments,
			CefRefPtr<CefV8Value>& Retval,
			CefString& /*Exception*/) override
		{
			CefRefPtr<CefV8Context> Ctx = CefV8Context::GetCurrentContext();
			if (!Ctx || !Ctx->GetFrame())
			{
				return false;
			}

			const std::string FuncName = Name.ToString();
			if (FuncName == "__awvSendToUe")
			{
				if (Arguments.size() >= 1 && Arguments[0]->IsString())
				{
					const std::string EventName = Arguments[0]->GetStringValue().ToString();
					std::string JsonPayload = "{}";
					if (Arguments.size() >= 2 && Arguments[1]->IsString())
					{
						JsonPayload = Arguments[1]->GetStringValue().ToString();
					}

					CefRefPtr<CefProcessMessage> Msg = CefProcessMessage::Create("awv_js_message");
					CefRefPtr<CefListValue> Args = Msg->GetArgumentList();
					Args->SetString(0, EventName);
					Args->SetString(1, JsonPayload);
					Ctx->GetFrame()->SendProcessMessage(PID_BROWSER, Msg);
					Retval = CefV8Value::CreateBool(true);
					return true;
				}
			}
			else if (FuncName == "__awvReportCssHit")
			{
				if (Arguments.size() >= 3 && Arguments[0]->IsInt())
				{
					CefRefPtr<CefProcessMessage> Msg = CefProcessMessage::Create("awv_css_hit");
					CefRefPtr<CefListValue> Args = Msg->GetArgumentList();
					Args->SetInt(0, Arguments[0]->GetIntValue());
					Args->SetInt(1, Arguments[1]->IsInt() ? Arguments[1]->GetIntValue() : 0);
					Args->SetInt(2, Arguments[2]->IsInt() ? Arguments[2]->GetIntValue() : 0);
					Ctx->GetFrame()->SendProcessMessage(PID_BROWSER, Msg);
					Retval = CefV8Value::CreateBool(true);
					return true;
				}
			}
			else if (FuncName == "__awvReportImeFocus")
			{
				if (Arguments.size() >= 5 && Arguments[0]->IsBool())
				{
					CefRefPtr<CefProcessMessage> Msg = CefProcessMessage::Create("awv_ime_focus");
					CefRefPtr<CefListValue> Args = Msg->GetArgumentList();
					Args->SetBool(0, Arguments[0]->GetBoolValue());
					Args->SetInt(1, Arguments[1]->IsInt() ? Arguments[1]->GetIntValue() : 0);
					Args->SetInt(2, Arguments[2]->IsInt() ? Arguments[2]->GetIntValue() : 0);
					Args->SetInt(3, Arguments[3]->IsInt() ? Arguments[3]->GetIntValue() : 0);
					Args->SetInt(4, Arguments[4]->IsInt() ? Arguments[4]->GetIntValue() : 0);
					Ctx->GetFrame()->SendProcessMessage(PID_BROWSER, Msg);
					Retval = CefV8Value::CreateBool(true);
					return true;
				}
			}
			return false;
		}

		IMPLEMENT_REFCOUNTING(FAwvV8Handler);
	};

	// Lightweight bootstrap script injected once per V8 main frame context:
	// 1. Exposes Fab WebUI-compatible window.ue5(event, data) and window.ue.send / window.ue.onMessage
	// 2. Exposes CSS pointer-events / data-ue-passthrough hit-test probe so transparent & pointer-events:none regions
	//    synchronize smoothly with UE Slate zero-latency hit-testing.
	static const char* kAwvBootstrapJs = R"JS(
(function() {
  if (window.__awvBootstrapped) return;
  window.__awvBootstrapped = true;

  var listeners = Object.create(null);

  function toJsonString(data) {
    if (data === undefined || data === null) return "";
    if (typeof data === "string") return data;
    try { return JSON.stringify(data); } catch (e) { return String(data); }
  }

  function sendToUe(eventName, data) {
    if (typeof window.__awvSendToUe === "function") {
      window.__awvSendToUe(String(eventName || ""), toJsonString(data));
    }
  }

  window.ue5 = function(eventName, data) {
    sendToUe(eventName, data);
  };

  window.ue = window.ue || {};
  window.ue.send = sendToUe;
  window.ue.onMessage = function(eventName, callback) {
    if (typeof callback !== "function") return;
    if (!listeners[eventName]) listeners[eventName] = [];
    listeners[eventName].push(callback);
  };
  window.ue.offMessage = function(eventName, callback) {
    if (!listeners[eventName]) return;
    if (!callback) { delete listeners[eventName]; return; }
    listeners[eventName] = listeners[eventName].filter(function(cb) { return cb !== callback; });
  };
  window.ue._dispatchMessage = function(eventName, jsonPayload) {
    var parsed = jsonPayload;
    if (typeof jsonPayload === "string" && jsonPayload.length > 0) {
      try { parsed = JSON.parse(jsonPayload); } catch (e) {}
    }
    var list = listeners[eventName];
    if (list) {
      for (var i = 0; i < list.length; ++i) {
        try { list[i](parsed, jsonPayload); } catch (e) { console.error(e); }
      }
    }
    var wildcard = listeners["*"];
    if (wildcard) {
      for (var j = 0; j < wildcard.length; ++j) {
        try { wildcard[j](eventName, parsed, jsonPayload); } catch (e) { console.error(e); }
      }
    }
    try {
      window.dispatchEvent(new CustomEvent("ue-message", { detail: { event: eventName, data: parsed, raw: jsonPayload } }));
    } catch (e) {}
  };

  var lastState = -1;
  var lastProbeX = -9999;
  var lastProbeY = -9999;
  var lastTargetEl = null;
  var lastTargetState = 0;

  function classifyElementHit(el) {
    if (!el || el === document || el === window || el === document.documentElement || el === document.body) {
      return 1; // Passthrough (transparent root / blank canvas)
    }
    if (el.nodeType === 3) {
      el = el.parentElement;
      if (!el || el === document.documentElement || el === document.body) return 1;
    }

    // Fast path: walk attributes first without calling getComputedStyle (avoids forced layout on complex DOMs!)
    var passthroughAncestor = null;
    var cur = el;
    while (cur && cur !== document.documentElement && cur !== document.body) {
      if (cur.getAttribute) {
        var attr = cur.getAttribute("data-ue-passthrough");
        if (attr === "false") {
          return 2; // Explicit interactive override
        }
        if (attr === "true") {
          passthroughAncestor = cur;
          break;
        }
      }
      cur = cur.parentElement;
    }

    if (passthroughAncestor) {
      if (passthroughAncestor === el) {
        return 1; // Explicit passthrough overlay (e.g. translucent HUD pill)
      }
      cur = el;
      while (cur && cur !== passthroughAncestor) {
        if (cur.parentElement) {
          try {
            var curPe = window.getComputedStyle(cur).pointerEvents;
            var parentPe = window.getComputedStyle(cur.parentElement).pointerEvents;
            if (curPe && curPe !== "none" && parentPe === "none") {
              return 2; // Interactive island overrides outer passthrough layout container
            }
          } catch (e) {}
        }
        cur = cur.parentElement;
      }
      return 1;
    }

    try {
      var elStyle = window.getComputedStyle(el);
      if (elStyle && elStyle.pointerEvents === "none") {
        return 1;
      }
    } catch (e) {}
    return 2; // Interactive
  }

  function reportCssHit(state, ix, iy) {
    if (state !== lastState || Math.abs(ix - lastProbeX) >= 16 || Math.abs(iy - lastProbeY) >= 16) {
      lastState = state;
      lastProbeX = ix;
      lastProbeY = iy;
      if (typeof window.__awvReportCssHit === "function") {
        window.__awvReportCssHit(state, ix, iy);
      }
    }
  }

  window.__awvProbeCssHit = function(cssX, cssY) {
    var ix = Math.round(cssX);
    var iy = Math.round(cssY);
    var el = (document && document.elementFromPoint) ? document.elementFromPoint(ix, iy) : null;
    var state = (el === lastTargetEl && lastTargetState !== 0) ? lastTargetState : classifyElementHit(el);
    lastTargetEl = el;
    lastTargetState = state;
    reportCssHit(state, ix, iy);
  };

  // Use ev.target directly (zero forced elementFromPoint layout!) + O(1) cache when moving within the same element.
  window.addEventListener("mousemove", function(ev) {
    var el = ev.target;
    var state;
    if (el === lastTargetEl && lastTargetState !== 0) {
      state = lastTargetState;
    } else {
      state = classifyElementHit(el);
      lastTargetEl = el;
      lastTargetState = state;
    }
    reportCssHit(state, Math.round(ev.clientX), Math.round(ev.clientY));
  }, { passive: true, capture: true });
  window.addEventListener("mousedown", function(ev) {
    var el = ev.target;
    var state = classifyElementHit(el);
    lastTargetEl = el;
    lastTargetState = state;
    reportCssHit(state, Math.round(ev.clientX), Math.round(ev.clientY));
  }, { passive: true, capture: true });

  // Slate IME editable focus tracker (covers standard inputs, textarea, contenteditable, and Shadow DOM)
  function isEditableElement(el) {
    if (!el || el.nodeType !== 1) return false;
    var tag = (el.tagName || "").toUpperCase();
    if (tag === "TEXTAREA") return !el.readOnly && !el.disabled;
    if (tag === "INPUT") {
      if (el.readOnly || el.disabled) return false;
      var t = (el.type || "text").toLowerCase();
      return t === "text" || t === "search" || t === "email" || t === "url" || t === "tel" || t === "password" || t === "number";
    }
    return !!el.isContentEditable;
  }

  function reportActiveImeFocus() {
    if (typeof window.__awvReportImeFocus !== "function") return;
    var active = document.activeElement;
    while (active && active.shadowRoot && active.shadowRoot.activeElement) {
      active = active.shadowRoot.activeElement;
    }
    if (isEditableElement(active)) {
      var r = active.getBoundingClientRect ? active.getBoundingClientRect() : { left: 0, top: 0, width: 0, height: 0 };
      window.__awvReportImeFocus(true, Math.round(r.left), Math.round(r.top), Math.round(r.width), Math.round(r.height));
    } else {
      window.__awvReportImeFocus(false, 0, 0, 0, 0);
    }
  }

  window.addEventListener("focusin", function() { setTimeout(reportActiveImeFocus, 0); }, { passive: true, capture: true });
  window.addEventListener("focusout", function() { setTimeout(reportActiveImeFocus, 0); }, { passive: true, capture: true });
})();
)JS";
}

// ---------------------------------------------------------------------------
// FAwvCefClient
// ---------------------------------------------------------------------------

FAwvCefClient::FAwvCefClient(
	uint32_t InViewId,
	uint32_t InWidth,
	uint32_t InHeight,
	float InDeviceScaleFactor,
	bool InbUseGpuSharedTexture,
	float InZoomFactor,
	bool InbMuteAudio,
	bool InbAllowContextMenu,
	std::unique_ptr<FHostViewSurfaceBridge> InSurfaceBridge,
	FPipeSendFunc InPipeSend)
	: ViewId(InViewId)
	, PhysicalWidth(std::max(1u, InWidth))
	, PhysicalHeight(std::max(1u, InHeight))
	, DeviceScaleFactor(std::max(0.25f, InDeviceScaleFactor))
	, bUseGpuSharedTexture(InbUseGpuSharedTexture)
	, ZoomFactor(std::clamp(InZoomFactor, 0.25f, 4.0f))
	, bMuteAudio(InbMuteAudio)
	, bAllowContextMenu(InbAllowContextMenu)
	, SurfaceBridge(std::move(InSurfaceBridge))
	, PipeSend(std::move(InPipeSend))
{
}

FAwvCefClient::~FAwvCefClient() = default;

void FAwvCefClient::SetPendingUrl(const std::string& InUrl)
{
	std::lock_guard<std::mutex> Lock(PendingHtmlMutex);
	PendingUrl = InUrl;
	PendingHtml.clear();
}

void FAwvCefClient::SetPendingHtml(const std::string& InHtml)
{
	std::lock_guard<std::mutex> Lock(PendingHtmlMutex);
	PendingHtml = InHtml;
	PendingUrl.clear();
}

void FAwvCefClient::Resize(uint32_t NewWidth, uint32_t NewHeight, float NewDeviceScaleFactor)
{
	PhysicalWidth.store(std::max(1u, NewWidth));
	PhysicalHeight.store(std::max(1u, NewHeight));
	DeviceScaleFactor.store(std::max(0.25f, NewDeviceScaleFactor));

	if (Browser && Browser->GetHost())
	{
		Browser->GetHost()->NotifyScreenInfoChanged();
		Browser->GetHost()->WasResized();
	}
}

void FAwvCefClient::UpdateRenderConfig(bool bUseGpu, uint32_t AlphaThreshold, uint32_t TargetFps, float InZoomFactor, bool bInMuteAudio, bool bInAllowContextMenu)
{
	bUseGpuSharedTexture.store(bUseGpu);
	ZoomFactor.store(std::clamp(InZoomFactor > 0.0f ? InZoomFactor : 1.0f, 0.25f, 4.0f));
	bMuteAudio.store(bInMuteAudio);
	bAllowContextMenu.store(bInAllowContextMenu);

	if (SurfaceBridge && SurfaceBridge->GetSharedHeader())
	{
		SurfaceBridge->GetSharedHeader()->AlphaThreshold = std::min<uint32_t>(255u, AlphaThreshold);
	}
	if (Browser && Browser->GetHost() && TargetFps > 0)
	{
		Browser->GetHost()->SetWindowlessFrameRate(static_cast<int>(std::clamp(TargetFps, 1u, 240u)));
	}
	ApplyBrowserZoomAndAudio();
}

void FAwvCefClient::SetZoomFactor(float InZoomFactor)
{
	ZoomFactor.store(std::clamp(InZoomFactor, 0.25f, 4.0f));
	ApplyBrowserZoomAndAudio();
}

void FAwvCefClient::SetAudioMuted(bool bMuted)
{
	bMuteAudio.store(bMuted);
	ApplyBrowserZoomAndAudio();
}

void FAwvCefClient::SetAllowContextMenu(bool bAllow)
{
	bAllowContextMenu.store(bAllow);
}

void FAwvCefClient::ApplyBrowserZoomAndAudio()
{
	if (Browser && Browser->GetHost())
	{
		const double Factor = static_cast<double>(std::clamp(ZoomFactor.load(), 0.25f, 4.0f));
		// Chromium zoomLevel uses base 1.2: 1.0 -> 0.0, 1.2 -> 1.0, 2.0 -> log(2)/log(1.2)
		const double CefZoomLevel = std::log(Factor) / std::log(1.2);
		Browser->GetHost()->SetZoomLevel(CefZoomLevel);
		Browser->GetHost()->SetAudioMuted(bMuteAudio.load());
	}
}

void FAwvCefClient::CloseBrowser(bool bForceClose)
{
	bClosingByHost.store(true);
	if (Browser && Browser->GetHost())
	{
		Browser->GetHost()->CloseBrowser(bForceClose);
	}
}

bool FAwvCefClient::OnProcessMessageReceived(
	CefRefPtr<CefBrowser> /*InBrowser*/,
	CefRefPtr<CefFrame> /*Frame*/,
	CefProcessId /*SourceProcess*/,
	CefRefPtr<CefProcessMessage> Message)
{
	if (!Message)
	{
		return false;
	}

	const std::string MsgName = Message->GetName().ToString();
	CefRefPtr<CefListValue> Args = Message->GetArgumentList();
	if (MsgName == "awv_css_hit" && Args && Args->GetSize() >= 3)
	{
		const int32_t StateVal = Args->GetInt(0);
		const int32_t QueryX = Args->GetInt(1);
		const int32_t QueryY = Args->GetInt(2);
		if (SurfaceBridge)
		{
			SurfaceBridge->UpdateCssHitState(static_cast<AWVProtocol::ECssHitState>(StateVal), QueryX, QueryY);
		}
		return true;
	}
	if (MsgName == "awv_ime_focus" && Args && Args->GetSize() >= 5 && PipeSend)
	{
		AWVProtocol::FImeFocusChangedPayload Payload = {};
		Payload.bIsEditable = Args->GetBool(0) ? 1u : 0u;
		Payload.ElementBounds.X = Args->GetInt(1);
		Payload.ElementBounds.Y = Args->GetInt(2);
		Payload.ElementBounds.Width = Args->GetInt(3);
		Payload.ElementBounds.Height = Args->GetInt(4);
		PipeSend(AWVProtocol::EPipeMessageType::ImeFocusChanged, ViewId, &Payload, sizeof(Payload));
		return true;
	}
	if (MsgName == "awv_js_message" && Args && Args->GetSize() >= 2 && PipeSend)
	{
		const std::string EventName = Args->GetString(0).ToString();
		const std::string JsonPayload = Args->GetString(1).ToString();

		std::vector<uint8_t> Buffer(sizeof(AWVProtocol::FJsonMessagePayloadHeader) + EventName.size() + JsonPayload.size());
		auto* Header = reinterpret_cast<AWVProtocol::FJsonMessagePayloadHeader*>(Buffer.data());
		Header->EventNameByteLength = static_cast<uint32_t>(EventName.size());
		Header->JsonByteLength = static_cast<uint32_t>(JsonPayload.size());
		if (!EventName.empty())
		{
			std::memcpy(Buffer.data() + sizeof(AWVProtocol::FJsonMessagePayloadHeader), EventName.data(), EventName.size());
		}
		if (!JsonPayload.empty())
		{
			std::memcpy(Buffer.data() + sizeof(AWVProtocol::FJsonMessagePayloadHeader) + EventName.size(), JsonPayload.data(), JsonPayload.size());
		}
		PipeSend(AWVProtocol::EPipeMessageType::JsMessage, ViewId, Buffer.data(), static_cast<uint32_t>(Buffer.size()));
		return true;
	}
	return false;
}

void FAwvCefClient::GetViewRect(CefRefPtr<CefBrowser> /*InBrowser*/, CefRect& Rect)
{
	const float Scale = std::max(0.25f, DeviceScaleFactor.load());
	const int LogicalW = std::max(1, static_cast<int>(std::lround(static_cast<double>(PhysicalWidth.load()) / Scale)));
	const int LogicalH = std::max(1, static_cast<int>(std::lround(static_cast<double>(PhysicalHeight.load()) / Scale)));
	Rect = CefRect(0, 0, LogicalW, LogicalH);
}

bool FAwvCefClient::GetScreenInfo(CefRefPtr<CefBrowser> InBrowser, CefScreenInfo& ScreenInfo)
{
	CefRect ViewRect;
	GetViewRect(InBrowser, ViewRect);
	ScreenInfo.device_scale_factor = std::max(0.25f, DeviceScaleFactor.load());
	ScreenInfo.depth = 32;
	ScreenInfo.depth_per_component = 8;
	ScreenInfo.is_monochrome = false;
	ScreenInfo.rect = ViewRect;
	ScreenInfo.available_rect = ViewRect;
	return true;
}

void FAwvCefClient::OnPaint(
	CefRefPtr<CefBrowser> /*InBrowser*/,
	PaintElementType Type,
	const RectList& /*DirtyRects*/,
	const void* Buffer,
	int Width,
	int Height)
{
	if (Type != PET_VIEW || !SurfaceBridge || !Buffer || Width <= 0 || Height <= 0)
	{
		return;
	}
	SurfaceBridge->PublishSoftwareFrame(Buffer, static_cast<uint32_t>(Width), static_cast<uint32_t>(Height));
}

void FAwvCefClient::OnAcceleratedPaint(
	CefRefPtr<CefBrowser> /*InBrowser*/,
	PaintElementType Type,
	const RectList& /*DirtyRects*/,
	const CefAcceleratedPaintInfo& Info)
{
	if (Type != PET_VIEW || !SurfaceBridge || !Info.shared_texture_handle)
	{
		return;
	}

	bool bHandlesChanged = false;
	if (SurfaceBridge->PublishAcceleratedFrame(
		Info.shared_texture_handle,
		PhysicalWidth.load(),
		PhysicalHeight.load(),
		bHandlesChanged))
	{
		if (bHandlesChanged)
		{
			NotifyHandlesUpdated();
		}

		// Schedule at most ONE 16ms non-blocking staging flush (deduplicated via bAlphaFlushScheduled) so static pages
		// publish their final Alpha bitmask without piling up 60+ redundant timer tasks per second during animation!
		if (!bAlphaFlushScheduled.exchange(true))
		{
			CefPostDelayedTask(TID_UI, base::BindOnce(&FAwvCefClient::FlushPendingAlphaOnUiThread, CefRefPtr<FAwvCefClient>(this), 3), 16);
		}
	}
}

void FAwvCefClient::OnImeCompositionRangeChanged(
	CefRefPtr<CefBrowser> /*InBrowser*/,
	const CefRange& SelectedRange,
	const RectList& CharacterBounds)
{
	if (!PipeSend)
	{
		return;
	}

	const uint32_t RectCount = static_cast<uint32_t>(std::min<size_t>(CharacterBounds.size(), 256u));
	std::vector<uint8_t> Buf(sizeof(AWVProtocol::FImeCompositionRangeChangedHeader) + RectCount * sizeof(AWVProtocol::FImeRect));
	auto* Header = reinterpret_cast<AWVProtocol::FImeCompositionRangeChangedHeader*>(Buf.data());
	Header->SelectionFrom = SelectedRange.from;
	Header->SelectionTo = SelectedRange.to;
	Header->RectCount = RectCount;
	Header->Reserved = 0;

	if (RectCount > 0)
	{
		auto* OutRects = reinterpret_cast<AWVProtocol::FImeRect*>(Buf.data() + sizeof(*Header));
		for (uint32_t i = 0; i < RectCount; ++i)
		{
			OutRects[i].X = CharacterBounds[i].x;
			OutRects[i].Y = CharacterBounds[i].y;
			OutRects[i].Width = CharacterBounds[i].width;
			OutRects[i].Height = CharacterBounds[i].height;
		}
	}

	PipeSend(AWVProtocol::EPipeMessageType::ImeCompositionRangeChanged, ViewId, Buf.data(), static_cast<uint32_t>(Buf.size()));
}

void FAwvCefClient::OnTextSelectionChanged(
	CefRefPtr<CefBrowser> /*InBrowser*/,
	const CefString& /*SelectedText*/,
	const CefRange& SelectedRange)
{
	if (!PipeSend)
	{
		return;
	}

	AWVProtocol::FImeTextSelectionChangedPayload Payload = {};
	Payload.SelectionFrom = SelectedRange.from;
	Payload.SelectionTo = SelectedRange.to;
	PipeSend(AWVProtocol::EPipeMessageType::ImeTextSelectionChanged, ViewId, &Payload, sizeof(Payload));
}

void FAwvCefClient::FlushPendingAlphaOnUiThread(int RetriesRemaining)
{
	CEF_REQUIRE_UI_THREAD();
	if (SurfaceBridge && !SurfaceBridge->TryFlushPendingAlphaReadback() && RetriesRemaining > 0)
	{
		CefPostDelayedTask(TID_UI, base::BindOnce(&FAwvCefClient::FlushPendingAlphaOnUiThread, CefRefPtr<FAwvCefClient>(this), RetriesRemaining - 1), 24);
	}
	else
	{
		bAlphaFlushScheduled.store(false);
	}
}

void FAwvCefClient::NotifyHandlesUpdated()
{
	if (!PipeSend || !SurfaceBridge)
	{
		return;
	}
	AWVProtocol::FViewHandlesUpdatedPayload Payload = {};
	Payload.SlotGeneration = SurfaceBridge->GetSlotGeneration();
	Payload.Width = SurfaceBridge->GetWidth();
	Payload.Height = SurfaceBridge->GetHeight();
	Payload.RenderMode = static_cast<uint32_t>(SurfaceBridge->GetCurrentRenderMode());
	Payload.SlotHandles[0] = SurfaceBridge->GetParentSharedHandle(0);
	Payload.SlotHandles[1] = SurfaceBridge->GetParentSharedHandle(1);
	PipeSend(AWVProtocol::EPipeMessageType::ViewHandlesUpdated, ViewId, &Payload, sizeof(Payload));
}

void FAwvCefClient::OnAfterCreated(CefRefPtr<CefBrowser> InBrowser)
{
	CEF_REQUIRE_UI_THREAD();
	Browser = InBrowser;
	ApplyBrowserZoomAndAudio();

	std::string UrlToLoad;
	std::string HtmlToLoad;
	{
		std::lock_guard<std::mutex> Lock(PendingHtmlMutex);
		UrlToLoad.swap(PendingUrl);
		HtmlToLoad.swap(PendingHtml);
	}
	if (Browser && Browser->GetMainFrame())
	{
		if (!UrlToLoad.empty())
		{
			Browser->GetMainFrame()->LoadURL(UrlToLoad);
		}
		else if (!HtmlToLoad.empty())
		{
			const std::string DataUrl = "data:text/html;charset=utf-8," + CefURIEncode(HtmlToLoad, false).ToString();
			Browser->GetMainFrame()->LoadURL(DataUrl);
		}
	}
}

bool FAwvCefClient::DoClose(CefRefPtr<CefBrowser> /*InBrowser*/)
{
	// Block webpage JS window.close() (e.g. production anti-F12 scripts) from killing the embedded frontend!
	// Only allow closing when initiated explicitly by UE / Host via CloseBrowser().
	if (!bClosingByHost.load())
	{
		return true;
	}
	return false;
}

void FAwvCefClient::OnBeforeClose(CefRefPtr<CefBrowser> /*InBrowser*/)
{
	CEF_REQUIRE_UI_THREAD();
	Browser = nullptr;
	if (SurfaceBridge)
	{
		SurfaceBridge->Shutdown();
	}
}

bool FAwvCefClient::OnBeforePopup(
	CefRefPtr<CefBrowser> InBrowser,
	CefRefPtr<CefFrame> /*Frame*/,
#if CEF_VERSION_MAJOR >= 131
	int /*PopupId*/,
#endif
	const CefString& TargetUrl,
	const CefString& /*TargetFrameName*/,
	CefLifeSpanHandler::WindowOpenDisposition /*TargetDisposition*/,
	bool /*UserGesture*/,
	const CefPopupFeatures& /*PopupFeatures*/,
	CefWindowInfo& /*WindowInfo*/,
	CefRefPtr<CefClient>& /*Client*/,
	CefBrowserSettings& /*Settings*/,
	CefRefPtr<CefDictionaryValue>& /*ExtraInfo*/,
	bool* /*NoJavascriptAccess*/)
{
	// Keep single-page HUD popups inside main view rather than spawning an OS window.
	if (InBrowser && InBrowser->GetMainFrame() && !TargetUrl.empty())
	{
		InBrowser->GetMainFrame()->LoadURL(TargetUrl);
	}
	return true;
}

void FAwvCefClient::OnAddressChange(CefRefPtr<CefBrowser> /*InBrowser*/, CefRefPtr<CefFrame> Frame, const CefString& Url)
{
	if (!Frame || !Frame->IsMain() || !PipeSend)
	{
		return;
	}
	const std::string UrlUtf8 = Url.ToString();
	PipeSend(AWVProtocol::EPipeMessageType::UrlChanged, ViewId, UrlUtf8.data(), static_cast<uint32_t>(UrlUtf8.size()));
}

void FAwvCefClient::OnTitleChange(CefRefPtr<CefBrowser> /*InBrowser*/, const CefString& Title)
{
	if (!PipeSend)
	{
		return;
	}
	const std::string TitleUtf8 = Title.ToString();
	PipeSend(AWVProtocol::EPipeMessageType::TitleChanged, ViewId, TitleUtf8.data(), static_cast<uint32_t>(TitleUtf8.size()));
}

bool FAwvCefClient::OnConsoleMessage(CefRefPtr<CefBrowser> /*InBrowser*/, cef_log_severity_t Level, const CefString& Message, const CefString& Source, int Line)
{
	if (!PipeSend)
	{
		return false;
	}
	const std::string SrcUtf8 = Source.ToString();
	const std::string MsgUtf8 = Message.ToString();
	std::vector<uint8_t> Buf(sizeof(AWVProtocol::FConsoleMessagePayloadHeader) + SrcUtf8.size() + MsgUtf8.size());
	auto* Header = reinterpret_cast<AWVProtocol::FConsoleMessagePayloadHeader*>(Buf.data());
	Header->Severity = static_cast<int32_t>(Level);
	Header->LineNumber = Line;
	Header->SourceByteLength = static_cast<uint32_t>(SrcUtf8.size());
	Header->MessageByteLength = static_cast<uint32_t>(MsgUtf8.size());
	if (!SrcUtf8.empty())
	{
		std::memcpy(Buf.data() + sizeof(AWVProtocol::FConsoleMessagePayloadHeader), SrcUtf8.data(), SrcUtf8.size());
	}
	if (!MsgUtf8.empty())
	{
		std::memcpy(Buf.data() + sizeof(AWVProtocol::FConsoleMessagePayloadHeader) + SrcUtf8.size(), MsgUtf8.data(), MsgUtf8.size());
	}
	PipeSend(AWVProtocol::EPipeMessageType::ConsoleMessage, ViewId, Buf.data(), static_cast<uint32_t>(Buf.size()));
	return false;
}

bool FAwvCefClient::OnCursorChange(CefRefPtr<CefBrowser> /*InBrowser*/, CefCursorHandle /*Cursor*/, cef_cursor_type_t Type, const CefCursorInfo& /*CustomCursorInfo*/)
{
	if (SurfaceBridge)
	{
		SurfaceBridge->UpdateCursorShape(MapCefCursorToProtocol(Type));
	}
	return true;
}

bool FAwvCefClient::OnTooltip(CefRefPtr<CefBrowser> /*InBrowser*/, CefString& Text)
{
	const std::string Utf8 = Text.ToString();
	if (Utf8 != LastTooltipUtf8)
	{
		LastTooltipUtf8 = Utf8;
		if (PipeSend)
		{
			PipeSend(AWVProtocol::EPipeMessageType::TooltipChanged, ViewId, Utf8.data(), static_cast<uint32_t>(Utf8.size()));
		}
	}
	return true;
}

void FAwvCefClient::OnLoadingStateChange(CefRefPtr<CefBrowser> /*InBrowser*/, bool IsLoading, bool CanGoBack, bool CanGoForward)
{
	if (!PipeSend)
	{
		return;
	}
	AWVProtocol::FLoadStateChangedPayload Payload = {};
	Payload.bIsLoading = IsLoading ? 1u : 0u;
	Payload.bCanGoBack = CanGoBack ? 1u : 0u;
	Payload.bCanGoForward = CanGoForward ? 1u : 0u;
	Payload.HttpStatusCode = 0;
	PipeSend(AWVProtocol::EPipeMessageType::LoadStateChanged, ViewId, &Payload, sizeof(Payload));
}

void FAwvCefClient::OnLoadEnd(CefRefPtr<CefBrowser> InBrowser, CefRefPtr<CefFrame> Frame, int HttpStatusCode)
{
	if (!Frame || !Frame->IsMain() || !PipeSend)
	{
		return;
	}
	ApplyBrowserZoomAndAudio();
	AWVProtocol::FLoadStateChangedPayload Payload = {};
	Payload.bIsLoading = 0u;
	Payload.bCanGoBack = (InBrowser && InBrowser->CanGoBack()) ? 1u : 0u;
	Payload.bCanGoForward = (InBrowser && InBrowser->CanGoForward()) ? 1u : 0u;
	Payload.HttpStatusCode = HttpStatusCode;
	PipeSend(AWVProtocol::EPipeMessageType::LoadStateChanged, ViewId, &Payload, sizeof(Payload));
}

void FAwvCefClient::OnBeforeContextMenu(CefRefPtr<CefBrowser> /*InBrowser*/, CefRefPtr<CefFrame> /*Frame*/, CefRefPtr<CefContextMenuParams> /*Params*/, CefRefPtr<CefMenuModel> Model)
{
	if (!bAllowContextMenu.load() && Model)
	{
		Model->Clear();
	}
}

void FAwvCefClient::OnLoadError(CefRefPtr<CefBrowser> /*InBrowser*/, CefRefPtr<CefFrame> Frame, ErrorCode InErrorCode, const CefString& ErrorText, const CefString& FailedUrl)
{
	if (!Frame || !Frame->IsMain() || InErrorCode == ERR_ABORTED)
	{
		return;
	}
	OnConsoleMessage(nullptr, LOGSEVERITY_ERROR, "LoadError: " + ErrorText.ToString() + " (" + FailedUrl.ToString() + ")", FailedUrl, static_cast<int>(InErrorCode));
}

// ---------------------------------------------------------------------------
// FAwvCefApp
// ---------------------------------------------------------------------------

FAwvCefApp::FAwvCefApp(uint64_t InAdapterLuid, bool InbEnableGpuAcceleration, bool InbEnableRemoteDevTools)
	: AdapterLuid(InAdapterLuid)
	, bEnableGpuAcceleration(InbEnableGpuAcceleration)
	, bEnableRemoteDevTools(InbEnableRemoteDevTools)
{
}

void FAwvCefApp::OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> Registrar)
{
	RegisterAwvLocalCustomScheme(Registrar);
}

void FAwvCefApp::OnBeforeCommandLineProcessing(const CefString& /*ProcessType*/, CefRefPtr<CefCommandLine> CommandLine)
{
	if (!CommandLine)
	{
		return;
	}

	if (bEnableGpuAcceleration)
	{
		// Exact alignment with UE 5.8 FCEFBrowserApp: bind Chromium ANGLE D3D11 to UE's exact GPU adapter LUID.
		CommandLine->AppendSwitch("enable-gpu");
		CommandLine->AppendSwitch("enable-gpu-compositing");
		CommandLine->AppendSwitchWithValue("use-angle", "d3d11");
		if (AdapterLuid != 0)
		{
			char LuidBuf[64] = {};
			std::snprintf(
				LuidBuf,
				sizeof(LuidBuf),
				"%u,%u",
				static_cast<uint32_t>(AdapterLuid >> 32),
				static_cast<uint32_t>(AdapterLuid & 0xFFFFFFFFull));
			CommandLine->AppendSwitchWithValue("use-adapter-luid", LuidBuf);
		}
	}
	else
	{
		CommandLine->AppendSwitch("disable-gpu");
		CommandLine->AppendSwitch("disable-gpu-compositing");
	}

	// Keep WebView responsive & clean for embedded game HUDs
	CommandLine->AppendSwitchWithValue("autoplay-policy", "no-user-gesture-required");
	CommandLine->AppendSwitch("disable-pinch");
	CommandLine->AppendSwitch("disable-background-networking");
	CommandLine->AppendSwitch("disable-component-update");
	CommandLine->AppendSwitch("disable-domain-reliability");
	CommandLine->AppendSwitch("disable-extensions");
	CommandLine->AppendSwitch("disable-gpu-shader-disk-cache");
	CommandLine->AppendSwitch("disable-sync");
	CommandLine->AppendSwitchWithValue("ipc-connection-timeout", "120");
	CommandLine->AppendSwitch("allow-file-access-from-files");
	if (bEnableRemoteDevTools)
	{
		// Required by Chromium 111+ so external Chrome/Edge DevTools can attach over localhost WebSocket (avoids HTTP 403).
		CommandLine->AppendSwitchWithValue("remote-allow-origins", "*");
	}
}

void FAwvCefApp::OnContextCreated(CefRefPtr<CefBrowser> /*Browser*/, CefRefPtr<CefFrame> Frame, CefRefPtr<CefV8Context> Context)
{
	if (!Frame || !Frame->IsMain() || !Context)
	{
		return;
	}

	CefRefPtr<CefV8Value> Global = Context->GetGlobal();
	if (!Global)
	{
		return;
	}

	CefRefPtr<FAwvV8Handler> Handler = new FAwvV8Handler();
	Global->SetValue("__awvSendToUe", CefV8Value::CreateFunction("__awvSendToUe", Handler), V8_PROPERTY_ATTRIBUTE_READONLY);
	Global->SetValue("__awvReportCssHit", CefV8Value::CreateFunction("__awvReportCssHit", Handler), V8_PROPERTY_ATTRIBUTE_READONLY);
	Global->SetValue("__awvReportImeFocus", CefV8Value::CreateFunction("__awvReportImeFocus", Handler), V8_PROPERTY_ATTRIBUTE_READONLY);

	Frame->ExecuteJavaScript(kAwvBootstrapJs, "awv://bootstrap.js", 0);
}

void FAwvCefApp::OnFocusedNodeChanged(CefRefPtr<CefBrowser> /*Browser*/, CefRefPtr<CefFrame> Frame, CefRefPtr<CefDOMNode> Node)
{
	if (!Frame)
	{
		return;
	}

	CefRefPtr<CefProcessMessage> Msg = CefProcessMessage::Create("awv_ime_focus");
	CefRefPtr<CefListValue> Args = Msg->GetArgumentList();
	if (Node && Node->IsEditable())
	{
		const CefRect Bounds = Node->GetElementBounds();
		Args->SetBool(0, true);
		Args->SetInt(1, Bounds.x);
		Args->SetInt(2, Bounds.y);
		Args->SetInt(3, Bounds.width);
		Args->SetInt(4, Bounds.height);
	}
	else
	{
		Args->SetBool(0, false);
		Args->SetInt(1, 0);
		Args->SetInt(2, 0);
		Args->SetInt(3, 0);
		Args->SetInt(4, 0);
	}
	Frame->SendProcessMessage(PID_BROWSER, Msg);
}
