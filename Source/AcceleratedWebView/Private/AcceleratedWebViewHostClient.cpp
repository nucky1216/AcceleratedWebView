// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewHostClient.h"
#include "AcceleratedWebViewModule.h"
#include "AcceleratedWebViewSettings.h"
#include "AcceleratedWebViewSubsystem.h"
#include "AcceleratedWebViewRHIBridge.h"
#include "AcceleratedWebViewTexture.h"

#include "Async/Async.h"
#include "HAL/PlatformProcess.h"
#include "HAL/RunnableThread.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "Windows/HideWindowsPlatformTypes.h"
#endif

namespace
{
#if PLATFORM_WINDOWS
	struct FAwvWinsockInitGuard
	{
		bool bOk = false;
		FAwvWinsockInitGuard()
		{
			WSADATA WsaData = {};
			bOk = (::WSAStartup(MAKEWORD(2, 2), &WsaData) == 0);
		}
		~FAwvWinsockInitGuard()
		{
			if (bOk)
			{
				::WSACleanup();
			}
		}
	};

	int32 FindAvailableLocalTcpPort(int32 PreferredPort, int32 MaxProbeCount = 32)
	{
		if (PreferredPort <= 0 || PreferredPort > 65535)
		{
			return 0;
		}
		FAwvWinsockInitGuard Wsa;
		if (!Wsa.bOk)
		{
			return PreferredPort;
		}

		for (int32 Offset = 0; Offset < MaxProbeCount; ++Offset)
		{
			const int32 Candidate = PreferredPort + Offset;
			if (Candidate > 65535)
			{
				break;
			}
			SOCKET Sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (Sock == INVALID_SOCKET)
			{
				continue;
			}
			sockaddr_in Addr = {};
			Addr.sin_family = AF_INET;
			Addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
			Addr.sin_port = ::htons(static_cast<u_short>(Candidate));
			const bool bFree = (::bind(Sock, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) == 0);
			::closesocket(Sock);
			if (bFree)
			{
				return Candidate;
			}
		}
		return PreferredPort;
	}

	bool HttpGetLocalhostText(int32 Port, const ANSICHAR* Path, int32 TimeoutMs, FString& OutBody)
	{
		OutBody.Reset();
		if (Port <= 0 || Port > 65535)
		{
			return false;
		}
		FAwvWinsockInitGuard Wsa;
		if (!Wsa.bOk)
		{
			return false;
		}

		SOCKET Sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (Sock == INVALID_SOCKET)
		{
			return false;
		}

		const DWORD Tv = static_cast<DWORD>(FMath::Clamp(TimeoutMs, 50, 5000));
		::setsockopt(Sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&Tv), sizeof(Tv));
		::setsockopt(Sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&Tv), sizeof(Tv));

		sockaddr_in Addr = {};
		Addr.sin_family = AF_INET;
		Addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
		Addr.sin_port = ::htons(static_cast<u_short>(Port));

		if (::connect(Sock, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) != 0)
		{
			::closesocket(Sock);
			return false;
		}

		const FString ReqStr = FString::Printf(
			TEXT("GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nConnection: close\r\n\r\n"),
			UTF8_TO_TCHAR(Path),
			Port);
		FTCHARToUTF8 ReqUtf8(*ReqStr);
		if (::send(Sock, ReqUtf8.Get(), ReqUtf8.Length(), 0) <= 0)
		{
			::closesocket(Sock);
			return false;
		}

		TArray<uint8> RawResp;
		uint8 Chunk[4096];
		while (true)
		{
			const int32 RecvLen = ::recv(Sock, reinterpret_cast<char*>(Chunk), sizeof(Chunk), 0);
			if (RecvLen <= 0)
			{
				break;
			}
			RawResp.Append(Chunk, RecvLen);
			if (RawResp.Num() > 512 * 1024)
			{
				break;
			}
		}
		::closesocket(Sock);

		if (RawResp.Num() == 0)
		{
			return false;
		}
		RawResp.Add(0);
		const FString FullResp(UTF8_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(RawResp.GetData())));
		int32 HeaderEndIdx = FullResp.Find(TEXT("\r\n\r\n"));
		if (HeaderEndIdx == INDEX_NONE)
		{
			return false;
		}
		const FString HeaderPart = FullResp.Left(HeaderEndIdx);
		if (!HeaderPart.Contains(TEXT(" 200 ")))
		{
			return false;
		}
		OutBody = FullResp.Mid(HeaderEndIdx + 4);
		return true;
	}

	bool ReadExactOverlapped(HANDLE Pipe, HANDLE IoEvent, void* Dst, uint32 Size, const TAtomic<bool>& bStop)
	{
		uint8* Ptr = static_cast<uint8*>(Dst);
		uint32 Remaining = Size;
		while (Remaining > 0 && !bStop.Load())
		{
			::ResetEvent(IoEvent);
			OVERLAPPED Ov = {};
			Ov.hEvent = IoEvent;
			DWORD BytesRead = 0;
			BOOL bOk = ::ReadFile(Pipe, Ptr, Remaining, &BytesRead, &Ov);
			if (!bOk)
			{
				const DWORD Err = ::GetLastError();
				if (Err != ERROR_IO_PENDING)
				{
					return false;
				}
				if (!::GetOverlappedResult(Pipe, &Ov, &BytesRead, 1))
				{
					return false;
				}
			}
			if (BytesRead == 0)
			{
				return false;
			}
			Ptr += BytesRead;
			Remaining -= BytesRead;
		}
		return Remaining == 0;
	}

	bool WriteExactOverlapped(HANDLE Pipe, HANDLE IoEvent, const void* Src, uint32 Size, const TAtomic<bool>& bStop)
	{
		const uint8* Ptr = static_cast<const uint8*>(Src);
		uint32 Remaining = Size;
		while (Remaining > 0 && !bStop.Load())
		{
			::ResetEvent(IoEvent);
			OVERLAPPED Ov = {};
			Ov.hEvent = IoEvent;
			DWORD BytesWritten = 0;
			BOOL bOk = ::WriteFile(Pipe, Ptr, Remaining, &BytesWritten, &Ov);
			if (!bOk)
			{
				const DWORD Err = ::GetLastError();
				if (Err != ERROR_IO_PENDING)
				{
					return false;
				}
				if (!::GetOverlappedResult(Pipe, &Ov, &BytesWritten, 1))
				{
					return false;
				}
			}
			if (BytesWritten == 0)
			{
				return false;
			}
			Ptr += BytesWritten;
			Remaining -= BytesWritten;
		}
		return Remaining == 0;
	}
#endif

	EMouseCursor::Type MapProtocolCursorToSlate(AWVProtocol::ECursorShape Shape)
	{
		using AWVProtocol::ECursorShape;
		switch (Shape)
		{
		case ECursorShape::None:            return EMouseCursor::None;
		case ECursorShape::Hand:            return EMouseCursor::Hand;
		case ECursorShape::TextEditBeam:    return EMouseCursor::TextEditBeam;
		case ECursorShape::Crosshairs:      return EMouseCursor::Crosshairs;
		case ECursorShape::ResizeLeftRight: return EMouseCursor::ResizeLeftRight;
		case ECursorShape::ResizeUpDown:    return EMouseCursor::ResizeUpDown;
		case ECursorShape::ResizeSouthEast: return EMouseCursor::ResizeSouthEast;
		case ECursorShape::ResizeSouthWest: return EMouseCursor::ResizeSouthWest;
		case ECursorShape::CardinalCross:   return EMouseCursor::CardinalCross;
		case ECursorShape::GrabHand:        return EMouseCursor::GrabHand;
		case ECursorShape::GrabHandClosed:  return EMouseCursor::GrabHandClosed;
		case ECursorShape::SlashedCircle:   return EMouseCursor::SlashedCircle;
		default:                            return EMouseCursor::Default;
		}
	}
}

// ---------------------------------------------------------------------------
// FAcceleratedWebViewSession
// ---------------------------------------------------------------------------

FAcceleratedWebViewSession::FAcceleratedWebViewSession(
	TWeakPtr<FAcceleratedWebViewHostManager> InManager,
	const FString& InSessionId,
	uint32 InViewId,
	UAcceleratedWebViewTexture* InTexture)
	: HostManagerWeak(InManager)
	, SessionId(InSessionId)
	, ViewId(InViewId)
	, TextureWeak(InTexture)
{
}

FAcceleratedWebViewSession::~FAcceleratedWebViewSession()
{
	Close();
}

void FAcceleratedWebViewSession::Close()
{
	if (bClosed)
	{
		return;
	}
	bClosed = true;

	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		Mgr->DestroyView(ViewId);
	}

	UnmapSoftwareFb();
	UnmapSharedView();
}

void FAcceleratedWebViewSession::Resize(uint32 PhysicalWidth, uint32 PhysicalHeight, float DeviceScaleFactor)
{
	if (bClosed)
	{
		return;
	}
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FResizeViewPayload P = {};
		P.Width = FMath::Max<uint32>(1u, PhysicalWidth);
		P.Height = FMath::Max<uint32>(1u, PhysicalHeight);
		P.DeviceScaleFactor = FMath::Clamp(DeviceScaleFactor, 0.25f, 4.0f);
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::ResizeView, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::LoadUrl(const FString& Url)
{
	if (bClosed)
	{
		return;
	}
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		FTCHARToUTF8 Utf8(*Url);
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::LoadUrl, ViewId, Utf8.Get(), static_cast<uint32>(Utf8.Length()));
	}
}

void FAcceleratedWebViewSession::LoadHtml(const FString& Html)
{
	if (bClosed)
	{
		return;
	}
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		FTCHARToUTF8 Utf8(*Html);
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::LoadHtml, ViewId, Utf8.Get(), static_cast<uint32>(Utf8.Length()));
	}
}

void FAcceleratedWebViewSession::Reload()
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::Reload, ViewId, nullptr, 0);
	}
}

void FAcceleratedWebViewSession::StopLoad()
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::StopLoad, ViewId, nullptr, 0);
	}
}

void FAcceleratedWebViewSession::GoBack()
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::GoBack, ViewId, nullptr, 0);
	}
}

void FAcceleratedWebViewSession::GoForward()
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::GoForward, ViewId, nullptr, 0);
	}
}

void FAcceleratedWebViewSession::ExecuteJavascript(const FString& Script)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		FTCHARToUTF8 Utf8(*Script);
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::ExecuteJs, ViewId, Utf8.Get(), static_cast<uint32>(Utf8.Length()));
	}
}

void FAcceleratedWebViewSession::SendJsonMessage(const FString& EventName, const FString& JsonPayload)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		FTCHARToUTF8 EventUtf8(*EventName);
		FTCHARToUTF8 JsonUtf8(*JsonPayload);
		const uint32 EventLen = static_cast<uint32>(EventUtf8.Length());
		const uint32 JsonLen = static_cast<uint32>(JsonUtf8.Length());

		TArray<uint8> Buf;
		Buf.SetNumUninitialized(sizeof(AWVProtocol::FJsonMessagePayloadHeader) + EventLen + JsonLen);
		auto* H = reinterpret_cast<AWVProtocol::FJsonMessagePayloadHeader*>(Buf.GetData());
		H->EventNameByteLength = EventLen;
		H->JsonByteLength = JsonLen;
		if (EventLen > 0)
		{
			FMemory::Memcpy(Buf.GetData() + sizeof(*H), EventUtf8.Get(), EventLen);
		}
		if (JsonLen > 0)
		{
			FMemory::Memcpy(Buf.GetData() + sizeof(*H) + EventLen, JsonUtf8.Get(), JsonLen);
		}
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::SendJsonMessage, ViewId, Buf.GetData(), static_cast<uint32>(Buf.Num()));
	}
}

void FAcceleratedWebViewSession::SetRenderConfig(bool bUseGpuSharedTexture, uint32 AlphaThreshold, uint32 TargetFrameRate, float ZoomFactor, bool bMuteAudio, bool bAllowContextMenu)
{
	if (bClosed) return;
	if (SharedHeader)
	{
		SharedHeader->AlphaThreshold = FMath::Min<uint32>(255u, AlphaThreshold);
	}
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FSetRenderConfigPayload P = {};
		P.bUseGpuSharedTexture = bUseGpuSharedTexture ? 1u : 0u;
		P.AlphaThreshold = FMath::Min<uint32>(255u, AlphaThreshold);
		P.TargetFrameRate = FMath::Clamp<uint32>(TargetFrameRate, 1u, 240u);
		P.ZoomFactor = FMath::Clamp(ZoomFactor, 0.25f, 4.0f);
		P.bMuteAudio = bMuteAudio ? 1u : 0u;
		P.bAllowContextMenu = bAllowContextMenu ? 1u : 0u;
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::SetRenderConfig, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::SetZoomFactor(float ZoomFactor)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FSetZoomFactorPayload P = {};
		P.ZoomFactor = FMath::Clamp(ZoomFactor, 0.25f, 4.0f);
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::SetZoomFactor, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::SetAudioMuted(bool bMuted)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FSetBoolFlagPayload P = {};
		P.bEnabled = bMuted ? 1u : 0u;
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::SetAudioMuted, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::SetAllowContextMenu(bool bAllow)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FSetBoolFlagPayload P = {};
		P.bEnabled = bAllow ? 1u : 0u;
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::SetContextMenuEnabled, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::OpenDevTools()
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		const UAcceleratedWebViewSettings* Settings = GetDefault<UAcceleratedWebViewSettings>();
		const bool bUseExternalBrowser = Settings && Settings->bPreferExternalBrowserDevTools && (Mgr->GetActiveDevToolsPort() > 0);
		if (bUseExternalBrowser)
		{
			Mgr->OpenRemoteDevToolsInExternalBrowser(CurrentUrl);
			return;
		}
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::OpenDevTools, ViewId, nullptr, 0);
	}
}

FString FAcceleratedWebViewSession::GetRemoteDevToolsIndexUrl() const
{
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		const int32 Port = Mgr->GetActiveDevToolsPort();
		if (Port > 0)
		{
			return FString::Printf(TEXT("http://127.0.0.1:%d"), Port);
		}
	}
	return FString();
}

FString FAcceleratedWebViewSession::ResolveRemoteDevToolsDirectUrl(int32 TimeoutMs, FString* OutRawJson) const
{
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		return Mgr->ResolveRemoteDevToolsDirectUrl(CurrentUrl, TimeoutMs, OutRawJson);
	}
	return FString();
}

void FAcceleratedWebViewSession::SendMouseMove(int32 CssX, int32 CssY, uint32 CefModifiers, bool bQueryCssHitTest)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FMouseMovePayload P = {};
		P.X = CssX;
		P.Y = CssY;
		P.Modifiers = CefModifiers;
		P.bQueryCssHitTest = bQueryCssHitTest ? 1u : 0u;
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::MouseMove, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::SendMouseLeave()
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::MouseLeave, ViewId, nullptr, 0);
	}
}

void FAcceleratedWebViewSession::SendMouseButton(int32 CssX, int32 CssY, AWVProtocol::EMouseButtonKind Button, bool bMouseUp, int32 ClickCount, uint32 CefModifiers)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FMouseButtonPayload P = {};
		P.X = CssX;
		P.Y = CssY;
		P.Button = static_cast<uint32>(Button);
		P.bMouseUp = bMouseUp ? 1u : 0u;
		P.ClickCount = FMath::Max(1, ClickCount);
		P.Modifiers = CefModifiers;
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::MouseButton, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::SendMouseWheel(int32 CssX, int32 CssY, int32 DeltaX, int32 DeltaY, uint32 CefModifiers)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FMouseWheelPayload P = {};
		P.X = CssX;
		P.Y = CssY;
		P.DeltaX = DeltaX;
		P.DeltaY = DeltaY;
		P.Modifiers = CefModifiers;
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::MouseWheel, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::SendKeyEvent(AWVProtocol::EKeyEventKind Kind, int32 WindowsKeyCode, int32 NativeKeyCode, uint32 Character, uint32 CefModifiers, bool bIsSystemKey)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FKeyEventPayload P = {};
		P.Kind = static_cast<uint32>(Kind);
		P.WindowsKeyCode = WindowsKeyCode;
		P.NativeKeyCode = NativeKeyCode;
		P.Character = Character;
		P.Modifiers = CefModifiers;
		P.bIsSystemKey = bIsSystemKey ? 1u : 0u;
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::KeyEvent, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::SendFocusChange(bool bFocused)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		AWVProtocol::FFocusChangePayload P = {};
		P.bFocused = bFocused ? 1u : 0u;
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::FocusChange, ViewId, &P, sizeof(P));
	}
}

void FAcceleratedWebViewSession::SendImeSetComposition(const FString& Text, uint32 SelectionFrom, uint32 SelectionTo)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		FTCHARToUTF8 Utf8(*Text);
		const uint32 TextLen = static_cast<uint32>(Utf8.Length());
		TArray<uint8> Buf;
		Buf.SetNumUninitialized(sizeof(AWVProtocol::FImeSetCompositionPayloadHeader) + TextLen);
		auto* H = reinterpret_cast<AWVProtocol::FImeSetCompositionPayloadHeader*>(Buf.GetData());
		H->TextByteLength = TextLen;
		H->SelectionFrom = SelectionFrom;
		H->SelectionTo = SelectionTo;
		H->Reserved = 0;
		if (TextLen > 0)
		{
			FMemory::Memcpy(Buf.GetData() + sizeof(*H), Utf8.Get(), TextLen);
		}
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::ImeSetComposition, ViewId, Buf.GetData(), static_cast<uint32>(Buf.Num()));
	}
}

void FAcceleratedWebViewSession::SendImeCommitText(const FString& Text)
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		FTCHARToUTF8 Utf8(*Text);
		const uint32 TextLen = static_cast<uint32>(Utf8.Length());
		TArray<uint8> Buf;
		Buf.SetNumUninitialized(sizeof(AWVProtocol::FImeCommitTextPayloadHeader) + TextLen);
		auto* H = reinterpret_cast<AWVProtocol::FImeCommitTextPayloadHeader*>(Buf.GetData());
		H->TextByteLength = TextLen;
		H->Reserved = 0;
		if (TextLen > 0)
		{
			FMemory::Memcpy(Buf.GetData() + sizeof(*H), Utf8.Get(), TextLen);
		}
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::ImeCommitText, ViewId, Buf.GetData(), static_cast<uint32>(Buf.Num()));
	}
}

void FAcceleratedWebViewSession::SendImeCancelComposition()
{
	if (bClosed) return;
	if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		Mgr->SendPacket(AWVProtocol::EPipeMessageType::ImeCancelComposition, ViewId, nullptr, 0);
	}
}

bool FAcceleratedWebViewSession::CombineAlphaAndCssHitTest(
	EWebViewHitTestMode Mode,
	bool bHasAlphaMask,
	bool bAlphaOpaque,
	AWVProtocol::ECssHitState CssState)
{
	switch (Mode)
	{
	case EWebViewHitTestMode::OpaqueBlockAll:
		return true;

	case EWebViewHitTestMode::AlphaMaskOnly:
		// Before the very first alpha mask arrives, allow click-through so UE scene isn't blocked on startup.
		return bHasAlphaMask ? bAlphaOpaque : false;

	case EWebViewHitTestMode::CssPointerEventsOnly:
		return CssState == AWVProtocol::ECssHitState::Interactive;

	case EWebViewHitTestMode::AlphaAndCssHybrid:
	default:
		// If CSS explicitly declared pointer-events:none / data-ue-passthrough="true" (e.g. translucent vignette overlay),
		// respect CSS passthrough even when alpha > threshold!
		if (CssState == AWVProtocol::ECssHitState::Passthrough)
		{
			return false;
		}
		if (bHasAlphaMask)
		{
			return bAlphaOpaque;
		}
		return CssState == AWVProtocol::ECssHitState::Interactive;
	}
}

bool FAcceleratedWebViewSession::EvaluateHitTest(
	float NormalizedU,
	float NormalizedV,
	EWebViewHitTestMode Mode,
	int32 CssX,
	int32 CssY,
	bool bAllowCssFallback) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AWV_HitTest);

	if (Mode == EWebViewHitTestMode::OpaqueBlockAll)
	{
		return true;
	}

	if (!SharedHeader || SharedHeader->Magic != AWVProtocol::kMagic)
	{
		return false;
	}

	const bool bHasAlphaMask = SharedHeader->AlphaMaskSeq > 0 && SharedHeader->AlphaMaskWidth > 0 && SharedHeader->AlphaMaskHeight > 0;
	bool bAlphaOpaque = false;
	if (bHasAlphaMask)
	{
		const uint32 ActiveAlphaSlot = static_cast<uint32>(SharedHeader->ActiveAlphaSlot) & 1u;
		const uint8* Bitmask = AWVProtocol::GetAlphaMaskSlotPtr(SharedViewBase, ActiveAlphaSlot);
		bAlphaOpaque = AWVProtocol::SampleAlphaMaskBit(
			Bitmask,
			SharedHeader->AlphaMaskWidth,
			SharedHeader->AlphaMaskHeight,
			SharedHeader->AlphaMaskStrideBytes,
			NormalizedU,
			NormalizedV);
	}

	AWVProtocol::ECssHitState CssState = AWVProtocol::ECssHitState::Unknown;
	if (bAllowCssFallback)
	{
		// Only trust CSS hit-test result when the cursor coordinate is fresh/nearby (within 24 CSS px)
		// to prevent stale CSS results during fast mouse flicks across UI edges!
		const int32 Dx = FMath::Abs(CssX - static_cast<int32>(SharedHeader->LastCssQueryX));
		const int32 Dy = FMath::Abs(CssY - static_cast<int32>(SharedHeader->LastCssQueryY));
		if (Dx <= 24 && Dy <= 24)
		{
			CssState = static_cast<AWVProtocol::ECssHitState>(SharedHeader->CssHitState);
		}
	}

	return CombineAlphaAndCssHitTest(Mode, bHasAlphaMask, bAlphaOpaque, CssState);
}

EMouseCursor::Type FAcceleratedWebViewSession::GetCurrentSlateCursor() const
{
	if (!SharedHeader || SharedHeader->Magic != AWVProtocol::kMagic)
	{
		return EMouseCursor::Default;
	}
	return MapProtocolCursorToSlate(static_cast<AWVProtocol::ECursorShape>(SharedHeader->CurrentCursorShape));
}

bool FAcceleratedWebViewSession::EnsureSharedViewMapped()
{
	if (SharedHeader != nullptr)
	{
		return true;
	}

#if PLATFORM_WINDOWS
	const FString MapName = FString::Printf(TEXT("Local\\AWV_View_%s_%u"), *SessionId, ViewId);
	HANDLE MapHandle = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, 0, *MapName);
	if (!MapHandle)
	{
		return false;
	}

	void* Base = ::MapViewOfFile(MapHandle, FILE_MAP_ALL_ACCESS, 0, 0, AWVProtocol::kSharedViewTotalBytes);
	if (!Base)
	{
		::CloseHandle(MapHandle);
		return false;
	}

	SharedViewMapHandle = MapHandle;
	SharedViewBase = Base;
	SharedHeader = static_cast<AWVProtocol::FSharedViewHeader*>(Base);
	return true;
#else
	return false;
#endif
}

void FAcceleratedWebViewSession::UnmapSharedView()
{
#if PLATFORM_WINDOWS
	if (SharedViewBase)
	{
		::UnmapViewOfFile(SharedViewBase);
		SharedViewBase = nullptr;
		SharedHeader = nullptr;
	}
	if (SharedViewMapHandle)
	{
		::CloseHandle(static_cast<HANDLE>(SharedViewMapHandle));
		SharedViewMapHandle = nullptr;
	}
#endif
}

bool FAcceleratedWebViewSession::EnsureSoftwareFbMapped(uint32 Generation, uint32 Width, uint32 Height)
{
	if (SoftwareFbBase && MappedSoftwareGeneration == Generation && MappedSoftwareWidth == Width && MappedSoftwareHeight == Height)
	{
		return true;
	}

	UnmapSoftwareFb();
	if (Generation == 0 || Width == 0 || Height == 0)
	{
		return false;
	}

#if PLATFORM_WINDOWS
	const SIZE_T TotalBytes = static_cast<SIZE_T>(Width) * static_cast<SIZE_T>(Height) * 4u * 2u;
	const FString MapName = FString::Printf(TEXT("Local\\AWV_SwFb_%s_%u_%u"), *SessionId, ViewId, Generation);
	HANDLE MapHandle = ::OpenFileMappingW(FILE_MAP_READ, 0, *MapName);
	if (!MapHandle)
	{
		return false;
	}

	const void* Base = ::MapViewOfFile(MapHandle, FILE_MAP_READ, 0, 0, TotalBytes);
	if (!Base)
	{
		::CloseHandle(MapHandle);
		return false;
	}

	SoftwareFbMapHandle = MapHandle;
	SoftwareFbBase = static_cast<const uint8*>(Base);
	MappedSoftwareGeneration = Generation;
	MappedSoftwareWidth = Width;
	MappedSoftwareHeight = Height;
	return true;
#else
	return false;
#endif
}

void FAcceleratedWebViewSession::UnmapSoftwareFb()
{
#if PLATFORM_WINDOWS
	if (SoftwareFbBase)
	{
		::UnmapViewOfFile(SoftwareFbBase);
		SoftwareFbBase = nullptr;
	}
	if (SoftwareFbMapHandle)
	{
		::CloseHandle(static_cast<HANDLE>(SoftwareFbMapHandle));
		SoftwareFbMapHandle = nullptr;
	}
#endif
	MappedSoftwareGeneration = 0;
	MappedSoftwareWidth = 0;
	MappedSoftwareHeight = 0;
}

void FAcceleratedWebViewSession::HandleViewHandlesUpdated(const AWVProtocol::FViewHandlesUpdatedPayload& Payload)
{
	EnsureSharedViewMapped();

	UAcceleratedWebViewTexture* Tex = TextureWeak.Get();
	if (!Tex || bClosed)
	{
		FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(Payload.SlotHandles[0]);
		FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(Payload.SlotHandles[1]);
		return;
	}

	if (Payload.RenderMode == static_cast<uint32>(AWVProtocol::ERenderMode::GpuSharedD3D12NT) &&
		Payload.SlotHandles[0] != 0 && Payload.SlotHandles[1] != 0)
	{
		LastImportedSlotGen = Payload.SlotGeneration;
		LastBoundGpuSlot = -1;
		Tex->ImportSharedSlots(Payload.SlotGeneration, Payload.Width, Payload.Height, Payload.SlotHandles[0], Payload.SlotHandles[1]);
	}
	else
	{
		FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(Payload.SlotHandles[0]);
		FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(Payload.SlotHandles[1]);
	}
}

bool FAcceleratedWebViewSession::SyncLatestFrameToTexture()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AWV_SyncSharedFrame);

	if (bClosed)
	{
		return false;
	}

	if (!EnsureSharedViewMapped() || !SharedHeader || SharedHeader->Magic != AWVProtocol::kMagic)
	{
		return false;
	}

	UAcceleratedWebViewTexture* Tex = TextureWeak.Get();
	if (!Tex)
	{
		return false;
	}

	const int64 CurrentFrameSeq = SharedHeader->FrameSeq;
	if (CurrentFrameSeq <= LastConsumedFrameSeq)
	{
		return false;
	}

	const AWVProtocol::ERenderMode Mode = static_cast<AWVProtocol::ERenderMode>(SharedHeader->RenderMode);
	if (Mode == AWVProtocol::ERenderMode::GpuSharedD3D12NT && Tex->HasValidGpuSharedSlots())
	{
		const int32 ActiveSlot = static_cast<int32>(SharedHeader->ActiveSlot) & 1;
		if (ActiveSlot != LastBoundGpuSlot)
		{
			Tex->SelectActiveSharedSlot(ActiveSlot);
			LastBoundGpuSlot = ActiveSlot;
		}
		LastConsumedFrameSeq = CurrentFrameSeq;
		return true;
	}
	else if (Mode == AWVProtocol::ERenderMode::CpuSharedMemory)
	{
		const uint32 SwGen = SharedHeader->SoftwareBufferGeneration;
		const uint32 W = SharedHeader->Width;
		const uint32 H = SharedHeader->Height;
		if (EnsureSoftwareFbMapped(SwGen, W, H) && SoftwareFbBase)
		{
			const uint32 SwSlot = SharedHeader->SoftwareActiveSlot & 1u;
			const SIZE_T FrameBytes = static_cast<SIZE_T>(W) * static_cast<SIZE_T>(H) * 4u;
			Tex->UploadSoftwareFrame(SoftwareFbBase + static_cast<SIZE_T>(SwSlot) * FrameBytes, W, H);
			LastConsumedFrameSeq = CurrentFrameSeq;
			return true;
		}
	}
	return false;
}

FAcceleratedWebViewStats FAcceleratedWebViewSession::GetRuntimeStats(bool bCurrentCursorOverUi) const
{
	FAcceleratedWebViewStats Stats;
	Stats.ActiveRHI = FAcceleratedWebViewRHIBridge::GetActiveRHIName();
	Stats.bCursorOverUi = bCurrentCursorOverUi;

	if (const UAcceleratedWebViewTexture* Tex = TextureWeak.Get())
	{
		Stats.LastError = Tex->GetLastImportError();
		Stats.bGpuSharedTextureActive = Tex->HasValidGpuSharedSlots();
	}

	if (SharedHeader && SharedHeader->Magic == AWVProtocol::kMagic)
	{
		Stats.TextureResolution = FIntPoint(static_cast<int32>(SharedHeader->Width), static_cast<int32>(SharedHeader->Height));
		Stats.AlphaMaskResolution = FIntPoint(static_cast<int32>(SharedHeader->AlphaMaskWidth), static_cast<int32>(SharedHeader->AlphaMaskHeight));
		Stats.HostFps = static_cast<float>(SharedHeader->HostMeasuredFpsX10) * 0.1f;
		Stats.GpuCopyMicros = static_cast<int32>(SharedHeader->LastGpuCopyMicros);
		Stats.AlphaDownsampleMicros = static_cast<int32>(SharedHeader->LastAlphaDownsampleMicros);
		Stats.TotalAcceleratedFrames = static_cast<int64>(SharedHeader->TotalAcceleratedFrames);
		Stats.TotalSoftwareFrames = static_cast<int64>(SharedHeader->TotalSoftwareFrames);

		if (SharedHeader->RenderMode != static_cast<uint32>(AWVProtocol::ERenderMode::GpuSharedD3D12NT))
		{
			Stats.bGpuSharedTextureActive = false;
		}
		if (SharedHeader->LastHostErrorCode != 0 && Stats.LastError.IsEmpty())
		{
			Stats.LastError = FString::Printf(TEXT("HostError=0x%08X"), static_cast<uint32>(SharedHeader->LastHostErrorCode));
		}
	}
	else if (TSharedPtr<FAcceleratedWebViewHostManager> Mgr = HostManagerWeak.Pin())
	{
		if (!Mgr->GetLastStartupError().IsEmpty())
		{
			Stats.LastError = Mgr->GetLastStartupError();
		}
	}

	return Stats;
}

void FAcceleratedWebViewSession::GetAlphaMaskDiagnostics(int64& OutAlphaMaskSeq, int32& OutOpaqueBits, int32& OutTotalBits, uint32& OutHostErr) const
{
	OutAlphaMaskSeq = 0;
	OutOpaqueBits = 0;
	OutTotalBits = 0;
	OutHostErr = 0;

	if (!SharedHeader || SharedHeader->Magic != AWVProtocol::kMagic)
	{
		return;
	}

	OutAlphaMaskSeq = SharedHeader->AlphaMaskSeq;
	OutHostErr = SharedHeader->LastHostErrorCode;
	const uint32 W = SharedHeader->AlphaMaskWidth;
	const uint32 H = SharedHeader->AlphaMaskHeight;
	const uint32 Stride = SharedHeader->AlphaMaskStrideBytes;
	OutTotalBits = static_cast<int32>(W * H);

	if (OutAlphaMaskSeq > 0 && W > 0 && H > 0 && Stride > 0)
	{
		const uint32 Slot = static_cast<uint32>(SharedHeader->ActiveAlphaSlot) & 1u;
		const uint8* Bits = AWVProtocol::GetAlphaMaskSlotPtr(SharedViewBase, Slot);
		for (uint32 Y = 0; Y < H; ++Y)
		{
			for (uint32 X = 0; X < W; ++X)
			{
				if ((Bits[Y * Stride + (X >> 3u)] & (1u << (X & 7u))) != 0)
				{
					++OutOpaqueBits;
				}
			}
		}
	}
}

// ---------------------------------------------------------------------------
// FAcceleratedWebViewHostManager
// ---------------------------------------------------------------------------

uint32 FAcceleratedWebViewHostManager::FPipeIoWorker::Run()
{
	if (bIsWriter)
	{
		Owner.RunWriterLoop();
	}
	else
	{
		Owner.RunReaderLoop();
	}
	return 0;
}

FAcceleratedWebViewHostManager::FAcceleratedWebViewHostManager()
{
	SessionId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	PipeName = FString::Printf(TEXT("\\\\.\\pipe\\AWV_Ctrl_%s"), *SessionId);
	CacheDir = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WebCache/AWV_CEF128"), SessionId));
}

FAcceleratedWebViewHostManager::~FAcceleratedWebViewHostManager()
{
	Shutdown();
}

bool FAcceleratedWebViewHostManager::IsHostProcessRunning() const
{
#if PLATFORM_WINDOWS
	if (!HostProcessHandle)
	{
		return false;
	}
	DWORD ExitCode = 0;
	return ::GetExitCodeProcess(static_cast<HANDLE>(HostProcessHandle), &ExitCode) && ExitCode == STILL_ACTIVE;
#else
	return false;
#endif
}

bool FAcceleratedWebViewHostManager::EnsureHostStarted()
{
#if PLATFORM_WINDOWS
	if (IsHostProcessRunning())
	{
		return true;
	}

	Shutdown();
	LastStartupError.Reset();

	const UAcceleratedWebViewSettings* Settings = GetDefault<UAcceleratedWebViewSettings>();
	const FString HostExe = Settings->ResolveHostExecutablePath();
	if (HostExe.IsEmpty())
	{
		LastStartupError = TEXT("AcceleratedWebViewHost.exe not found under Plugins/AcceleratedWebView/Binaries/Win64/CEF128Host/. Run Scripts/SetupCefRuntime.ps1 or Source/AcceleratedWebViewHost/BuildHost.ps1.");
		UE_LOG(LogAcceleratedWebView, Error, TEXT("%s"), *LastStartupError);
		return false;
	}

	const FString CefRuntimeDir = Settings->ResolveCefRuntimeDirectory();
	if (CefRuntimeDir.IsEmpty())
	{
		LastStartupError = TEXT("CEF 128 runtime directory (libcef.dll) not found. Configure CustomCefRuntimeDirectory or ensure UE 5.8 CEF 128 binaries exist.");
		UE_LOG(LogAcceleratedWebView, Error, TEXT("%s"), *LastStartupError);
		return false;
	}

	// 1. Create overlapped full-duplex NamedPipe server BEFORE launching Host process
	HANDLE ServerPipe = ::CreateNamedPipeW(
		*PipeName,
		PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
		PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
		1,
		256 * 1024,
		256 * 1024,
		0,
		nullptr);
	if (ServerPipe == INVALID_HANDLE_VALUE)
	{
		LastStartupError = FString::Printf(TEXT("CreateNamedPipeW failed: Win32=%u"), ::GetLastError());
		UE_LOG(LogAcceleratedWebView, Error, TEXT("%s"), *LastStartupError);
		return false;
	}

	PipeHandle = ServerPipe;
	WriteWakeEvent = ::CreateEventW(nullptr, 0, 0, nullptr);
	bStopThreads.Store(false);
	bPipeConnected.Store(false);
	bHostReady.Store(false);

	// 2. Start background overlapped reader & writer threads
	ReaderWorker = MakeUnique<FPipeIoWorker>(*this, false);
	WriterWorker = MakeUnique<FPipeIoWorker>(*this, true);
	ReaderThread = FRunnableThread::Create(ReaderWorker.Get(), TEXT("AWV_PipeReader"), 0, TPri_Normal);
	WriterThread = FRunnableThread::Create(WriterWorker.Get(), TEXT("AWV_PipeWriter"), 0, TPri_Normal);

	// 3. Launch isolated CEF 128 Host executable bound to UE's exact GPU Adapter LUID
	const uint64 AdapterLuid = FAcceleratedWebViewRHIBridge::GetActiveAdapterLuid();
	const uint32 LuidHigh = static_cast<uint32>(AdapterLuid >> 32);
	const uint32 LuidLow = static_cast<uint32>(AdapterLuid & 0xFFFFFFFFull);
	const uint32 CurrentPid = FPlatformProcess::GetCurrentProcessId();

	const FString ProjectDirFull = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	FString CmdLine = FString::Printf(
		TEXT("\"%s\" --cef-runtime-dir=\"%s\" --session-id=%s --parent-pid=%u --adapter-luid=%u,%u --cache-dir=\"%s\" --project-dir=\"%s\""),
		*HostExe,
		*CefRuntimeDir,
		*SessionId,
		CurrentPid,
		LuidHigh,
		LuidLow,
		*CacheDir,
		*ProjectDirFull);

	ActiveDevToolsPort = (Settings->RemoteDebuggingPort > 0)
		? FindAvailableLocalTcpPort(Settings->RemoteDebuggingPort, 32)
		: 0;
	if (ActiveDevToolsPort > 0)
	{
		CmdLine += FString::Printf(TEXT(" --devtools-port=%d"), ActiveDevToolsPort);
	}
	if (!Settings->bEnableLocalMediaScheme)
	{
		CmdLine += TEXT(" --disable-local-media-scheme");
	}
	if (!FAcceleratedWebViewRHIBridge::SupportsSharedTextureImport())
	{
		CmdLine += TEXT(" --disable-gpu");
	}

	STARTUPINFOW StartupInfo = {};
	StartupInfo.cb = sizeof(StartupInfo);
	StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
	StartupInfo.wShowWindow = SW_HIDE;

	PROCESS_INFORMATION ProcInfo = {};
	TArray<TCHAR> MutableCmdLine;
	MutableCmdLine.Append(CmdLine.GetCharArray());

	const BOOL bLaunched = ::CreateProcessW(
		*HostExe,
		MutableCmdLine.GetData(),
		nullptr,
		nullptr,
		0,
		CREATE_NO_WINDOW,
		nullptr,
		*FPaths::GetPath(HostExe),
		&StartupInfo,
		&ProcInfo);

	if (!bLaunched)
	{
		LastStartupError = FString::Printf(TEXT("CreateProcessW(AcceleratedWebViewHost.exe) failed: Win32=%u"), ::GetLastError());
		UE_LOG(LogAcceleratedWebView, Error, TEXT("%s"), *LastStartupError);
		Shutdown();
		return false;
	}

	::CloseHandle(ProcInfo.hThread);
	HostProcessHandle = ProcInfo.hProcess;
	HostPid = ProcInfo.dwProcessId;

	UE_LOG(LogAcceleratedWebView, Log, TEXT("Launched CEF Host (PID=%u, RHI=%s, AdapterLUID=%u:%u, DevTools=http://127.0.0.1:%d, CefRuntime=%s)"),
		HostPid, *FAcceleratedWebViewRHIBridge::GetActiveRHIName(), LuidHigh, LuidLow, ActiveDevToolsPort, *CefRuntimeDir);
	return true;
#else
	return false;
#endif
}

void FAcceleratedWebViewHostManager::Shutdown()
{
#if PLATFORM_WINDOWS
	if (bPipeConnected.Load())
	{
		SendPacket(AWVProtocol::EPipeMessageType::ShutdownHost, 0, nullptr, 0);
	}

	bStopThreads.Store(true);
	if (WriteWakeEvent)
	{
		::SetEvent(static_cast<HANDLE>(WriteWakeEvent));
	}
	if (PipeHandle)
	{
		::CancelIoEx(static_cast<HANDLE>(PipeHandle), nullptr);
	}

	if (ReaderThread)
	{
		ReaderThread->WaitForCompletion();
		delete ReaderThread;
		ReaderThread = nullptr;
	}
	if (WriterThread)
	{
		WriterThread->WaitForCompletion();
		delete WriterThread;
		WriterThread = nullptr;
	}
	ReaderWorker.Reset();
	WriterWorker.Reset();

	if (PipeHandle)
	{
		::DisconnectNamedPipe(static_cast<HANDLE>(PipeHandle));
		::CloseHandle(static_cast<HANDLE>(PipeHandle));
		PipeHandle = nullptr;
	}
	if (WriteWakeEvent)
	{
		::CloseHandle(static_cast<HANDLE>(WriteWakeEvent));
		WriteWakeEvent = nullptr;
	}

	if (HostProcessHandle)
	{
		const DWORD WaitRes = ::WaitForSingleObject(static_cast<HANDLE>(HostProcessHandle), 1500);
		if (WaitRes != WAIT_OBJECT_0)
		{
			::TerminateProcess(static_cast<HANDLE>(HostProcessHandle), 0);
		}
		::CloseHandle(static_cast<HANDLE>(HostProcessHandle));
		HostProcessHandle = nullptr;
		HostPid = 0;
	}
	ActiveDevToolsPort = 0;
#endif

	bPipeConnected.Store(false);
	bHostReady.Store(false);

	// Drain any undelivered packets (closing duplicated NT handles if any)
	FIncomingPacket Dropped;
	while (IncomingQueue.Dequeue(Dropped))
	{
		if (Dropped.MsgType == AWVProtocol::EPipeMessageType::ViewHandlesUpdated &&
			Dropped.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FViewHandlesUpdatedPayload)))
		{
			const auto* P = reinterpret_cast<const AWVProtocol::FViewHandlesUpdatedPayload*>(Dropped.Payload.GetData());
			FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(P->SlotHandles[0]);
			FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(P->SlotHandles[1]);
		}
	}

	FOutgoingPacket OutDropped;
	while (OutgoingQueue.Dequeue(OutDropped)) {}
}

TSharedPtr<FAcceleratedWebViewSession> FAcceleratedWebViewHostManager::CreateView(
	const FAcceleratedWebViewCreateOptions& Options,
	UAcceleratedWebViewTexture* TargetTexture)
{
	if (!EnsureHostStarted())
	{
		return nullptr;
	}

	const uint32 NewViewId = NextViewId.IncrementExchange();
	TSharedPtr<FAcceleratedWebViewSession> Session = MakeShared<FAcceleratedWebViewSession>(
		AsShared(), SessionId, NewViewId, TargetTexture);
	ActiveViews.Add(NewViewId, Session);

	FTCHARToUTF8 UrlUtf8(*Options.InitialUrl);
	FTCHARToUTF8 HtmlUtf8(*Options.InitialHtml);
	const uint32 UrlLen = static_cast<uint32>(UrlUtf8.Length());
	const uint32 HtmlLen = static_cast<uint32>(HtmlUtf8.Length());

	TArray<uint8> Payload;
	Payload.SetNumUninitialized(sizeof(AWVProtocol::FCreateViewPayload) + UrlLen + HtmlLen);
	auto* P = reinterpret_cast<AWVProtocol::FCreateViewPayload*>(Payload.GetData());
	P->Width = FMath::Max<uint32>(1u, Options.Width);
	P->Height = FMath::Max<uint32>(1u, Options.Height);
	P->DeviceScaleFactor = FMath::Clamp(Options.DeviceScaleFactor, 0.25f, 4.0f);
	P->TargetFrameRate = FMath::Clamp<uint32>(Options.TargetFrameRate, 1u, 240u);
	P->bTransparentBackground = Options.bTransparentBackground ? 1u : 0u;
	P->bUseGpuSharedTexture = (Options.bUseGpuSharedTexture && FAcceleratedWebViewRHIBridge::SupportsSharedTextureImport()) ? 1u : 0u;
	P->AlphaThreshold = FMath::Min<uint32>(255u, Options.AlphaThreshold);
	P->ZoomFactor = FMath::Clamp(Options.ZoomFactor, 0.25f, 4.0f);
	P->bMuteAudio = Options.bMuteAudio ? 1u : 0u;
	P->bAllowContextMenu = Options.bAllowContextMenu ? 1u : 0u;
	P->UrlByteLength = UrlLen;
	P->HtmlByteLength = HtmlLen;

	if (UrlLen > 0)
	{
		FMemory::Memcpy(Payload.GetData() + sizeof(*P), UrlUtf8.Get(), UrlLen);
	}
	if (HtmlLen > 0)
	{
		FMemory::Memcpy(Payload.GetData() + sizeof(*P) + UrlLen, HtmlUtf8.Get(), HtmlLen);
	}

	SendPacket(AWVProtocol::EPipeMessageType::CreateView, NewViewId, Payload.GetData(), static_cast<uint32>(Payload.Num()));
	return Session;
}

void FAcceleratedWebViewHostManager::DestroyView(uint32 ViewId)
{
	ActiveViews.Remove(ViewId);
	SendPacket(AWVProtocol::EPipeMessageType::DestroyView, ViewId, nullptr, 0);
}

void FAcceleratedWebViewHostManager::SendPacket(AWVProtocol::EPipeMessageType MsgType, uint32 ViewId, const void* Data, uint32 Size)
{
	FOutgoingPacket Packet;
	Packet.Bytes.SetNumUninitialized(sizeof(AWVProtocol::FPipePacketHeader) + Size);
	auto* H = reinterpret_cast<AWVProtocol::FPipePacketHeader*>(Packet.Bytes.GetData());
	H->MessageType = static_cast<uint32>(MsgType);
	H->ViewId = ViewId;
	H->PayloadSize = Size;
	H->Flags = 0;
	if (Size > 0 && Data)
	{
		FMemory::Memcpy(Packet.Bytes.GetData() + sizeof(*H), Data, Size);
	}

	OutgoingQueue.Enqueue(MoveTemp(Packet));
#if PLATFORM_WINDOWS
	if (WriteWakeEvent)
	{
		::SetEvent(static_cast<HANDLE>(WriteWakeEvent));
	}
#endif
}

void FAcceleratedWebViewHostManager::RunReaderLoop()
{
#if PLATFORM_WINDOWS
	HANDLE Pipe = static_cast<HANDLE>(PipeHandle);
	HANDLE IoEvent = ::CreateEventW(nullptr, 1, 0, nullptr);
	if (!IoEvent || !Pipe)
	{
		return;
	}

	// Wait asynchronously for Host process to connect to NamedPipe
	OVERLAPPED ConnectOv = {};
	ConnectOv.hEvent = IoEvent;
	BOOL bConnectedNow = ::ConnectNamedPipe(Pipe, &ConnectOv);
	if (!bConnectedNow)
	{
		const DWORD Err = ::GetLastError();
		if (Err == ERROR_IO_PENDING)
		{
			DWORD Ignored = 0;
			if (!::GetOverlappedResult(Pipe, &ConnectOv, &Ignored, 1))
			{
				::CloseHandle(IoEvent);
				return;
			}
		}
		else if (Err != ERROR_PIPE_CONNECTED)
		{
			::CloseHandle(IoEvent);
			return;
		}
	}

	bPipeConnected.Store(true);
	if (WriteWakeEvent)
	{
		::SetEvent(static_cast<HANDLE>(WriteWakeEvent));
	}

	while (!bStopThreads.Load())
	{
		AWVProtocol::FPipePacketHeader Header = {};
		if (!ReadExactOverlapped(Pipe, IoEvent, &Header, sizeof(Header), bStopThreads))
		{
			break;
		}
		if (Header.PayloadSize > 32u * 1024u * 1024u)
		{
			break;
		}

		FIncomingPacket Packet;
		Packet.MsgType = static_cast<AWVProtocol::EPipeMessageType>(Header.MessageType);
		Packet.ViewId = Header.ViewId;
		if (Header.PayloadSize > 0)
		{
			Packet.Payload.SetNumUninitialized(Header.PayloadSize);
			if (!ReadExactOverlapped(Pipe, IoEvent, Packet.Payload.GetData(), Header.PayloadSize, bStopThreads))
			{
				break;
			}
		}
		IncomingQueue.Enqueue(MoveTemp(Packet));
	}

	bPipeConnected.Store(false);
	::CloseHandle(IoEvent);
#endif
}

void FAcceleratedWebViewHostManager::RunWriterLoop()
{
#if PLATFORM_WINDOWS
	HANDLE Pipe = static_cast<HANDLE>(PipeHandle);
	HANDLE IoEvent = ::CreateEventW(nullptr, 1, 0, nullptr);
	if (!IoEvent || !Pipe)
	{
		return;
	}

	while (!bStopThreads.Load())
	{
		if (!bPipeConnected.Load())
		{
			::WaitForSingleObject(static_cast<HANDLE>(WriteWakeEvent), 50);
			continue;
		}

		FOutgoingPacket Packet;
		if (!OutgoingQueue.Dequeue(Packet))
		{
			::WaitForSingleObject(static_cast<HANDLE>(WriteWakeEvent), 50);
			continue;
		}

		if (!WriteExactOverlapped(Pipe, IoEvent, Packet.Bytes.GetData(), static_cast<uint32>(Packet.Bytes.Num()), bStopThreads))
		{
			break;
		}
	}

	::CloseHandle(IoEvent);
#endif
}

void FAcceleratedWebViewHostManager::PumpIncomingMessages_GameThread()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AWV_PumpIncomingMessages);

	FIncomingPacket Packet;
	while (IncomingQueue.Dequeue(Packet))
	{
		HandleIncomingPacket_GameThread(MoveTemp(Packet));
	}

	// Clean stale weak refs
	for (auto It = ActiveViews.CreateIterator(); It; ++It)
	{
		if (!It.Value().IsValid())
		{
			It.RemoveCurrent();
		}
	}
}

void FAcceleratedWebViewHostManager::HandleIncomingPacket_GameThread(FIncomingPacket&& Packet)
{
	using AWVProtocol::EPipeMessageType;

	if (Packet.MsgType == EPipeMessageType::HostReady)
	{
		if (Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FHostReadyPayload)))
		{
			const auto* Ready = reinterpret_cast<const AWVProtocol::FHostReadyPayload*>(Packet.Payload.GetData());
			bHostReady.Store(true);
			UE_LOG(LogAcceleratedWebView, Log, TEXT("CEF 128 Host ready (PID=%u, GpuBridge=%s, AdapterLUID=%u:%u)."),
				Ready->HostPid,
				Ready->bGpuBridgeAvailable ? TEXT("Enabled") : TEXT("SoftwareOnly"),
				Ready->AdapterLuidHigh,
				Ready->AdapterLuidLow);
		}
		return;
	}

	TSharedPtr<FAcceleratedWebViewSession> Session;
	if (TWeakPtr<FAcceleratedWebViewSession>* WeakPtr = ActiveViews.Find(Packet.ViewId))
	{
		Session = WeakPtr->Pin();
	}

	if (!Session.IsValid())
	{
		// Avoid NT handle leaks if view was destroyed while handles were in flight
		if (Packet.MsgType == EPipeMessageType::ViewHandlesUpdated &&
			Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FViewHandlesUpdatedPayload)))
		{
			const auto* P = reinterpret_cast<const AWVProtocol::FViewHandlesUpdatedPayload*>(Packet.Payload.GetData());
			FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(P->SlotHandles[0]);
			FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(P->SlotHandles[1]);
		}
		return;
	}

	switch (Packet.MsgType)
	{
	case EPipeMessageType::ViewHandlesUpdated:
		if (Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FViewHandlesUpdatedPayload)))
		{
			const auto* P = reinterpret_cast<const AWVProtocol::FViewHandlesUpdatedPayload*>(Packet.Payload.GetData());
			Session->HandleViewHandlesUpdated(*P);
		}
		break;

	case EPipeMessageType::UrlChanged:
	{
		const FString Url(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(Packet.Payload.GetData()), Packet.Payload.Num()));
		Session->CurrentUrl = Url;
		Session->OnUrlChanged.ExecuteIfBound(Url);
		break;
	}

	case EPipeMessageType::TitleChanged:
	{
		const FString Title(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(Packet.Payload.GetData()), Packet.Payload.Num()));
		Session->CurrentTitle = Title;
		Session->OnTitleChanged.ExecuteIfBound(Title);
		break;
	}

	case EPipeMessageType::LoadStateChanged:
		if (Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FLoadStateChangedPayload)))
		{
			const auto* P = reinterpret_cast<const AWVProtocol::FLoadStateChangedPayload*>(Packet.Payload.GetData());
			Session->bIsLoading = P->bIsLoading != 0;
			Session->bCanGoBack = P->bCanGoBack != 0;
			Session->bCanGoForward = P->bCanGoForward != 0;
			Session->OnLoadStateChanged.ExecuteIfBound(Session->bIsLoading, Session->bCanGoBack, Session->bCanGoForward, P->HttpStatusCode);
		}
		break;

	case EPipeMessageType::ConsoleMessage:
		if (Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FConsoleMessagePayloadHeader)))
		{
			const auto* H = reinterpret_cast<const AWVProtocol::FConsoleMessagePayloadHeader*>(Packet.Payload.GetData());
			const int32 NeedBytes = static_cast<int32>(sizeof(*H) + H->SourceByteLength + H->MessageByteLength);
			if (Packet.Payload.Num() >= NeedBytes)
			{
				const ANSICHAR* SrcPtr = reinterpret_cast<const ANSICHAR*>(Packet.Payload.GetData() + sizeof(*H));
				const ANSICHAR* MsgPtr = SrcPtr + H->SourceByteLength;
				FString SourceStr = FString(FUTF8ToTCHAR(SrcPtr, static_cast<int32>(H->SourceByteLength)));
				FString MsgStr = FString(FUTF8ToTCHAR(MsgPtr, static_cast<int32>(H->MessageByteLength)));
				if (UAcceleratedWebViewSubsystem::IsConsoleMirrorToUeLogEnabled())
				{
					// CEF cef_log_severity_t: 3 = WARNING, 4 = ERROR, 5 = FATAL
					if (H->Severity >= 4)
					{
						UE_LOG(LogAcceleratedWebView, Error, TEXT("[WebConsole] %s (%s:%d)"), *MsgStr, *SourceStr, H->LineNumber);
					}
					else if (H->Severity == 3)
					{
						UE_LOG(LogAcceleratedWebView, Warning, TEXT("[WebConsole] %s (%s:%d)"), *MsgStr, *SourceStr, H->LineNumber);
					}
				}
				Session->OnConsoleMessage.ExecuteIfBound(H->Severity, H->LineNumber, SourceStr, MsgStr);
			}
		}
		break;

	case EPipeMessageType::JsMessage:
		if (Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FJsonMessagePayloadHeader)))
		{
			const auto* H = reinterpret_cast<const AWVProtocol::FJsonMessagePayloadHeader*>(Packet.Payload.GetData());
			const int32 NeedBytes = static_cast<int32>(sizeof(*H) + H->EventNameByteLength + H->JsonByteLength);
			if (Packet.Payload.Num() >= NeedBytes)
			{
				const ANSICHAR* EvPtr = reinterpret_cast<const ANSICHAR*>(Packet.Payload.GetData() + sizeof(*H));
				const ANSICHAR* JsonPtr = EvPtr + H->EventNameByteLength;
				FString EventStr = FString(FUTF8ToTCHAR(EvPtr, static_cast<int32>(H->EventNameByteLength)));
				FString JsonStr = FString(FUTF8ToTCHAR(JsonPtr, static_cast<int32>(H->JsonByteLength)));
				Session->OnJsMessage.ExecuteIfBound(EventStr, JsonStr);
			}
		}
		break;

	case EPipeMessageType::ImeFocusChanged:
		if (Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FImeFocusChangedPayload)))
		{
			const auto* P = reinterpret_cast<const AWVProtocol::FImeFocusChangedPayload*>(Packet.Payload.GetData());
			const FIntRect Bounds(
				P->ElementBounds.X,
				P->ElementBounds.Y,
				P->ElementBounds.X + FMath::Max(0, P->ElementBounds.Width),
				P->ElementBounds.Y + FMath::Max(0, P->ElementBounds.Height));
			Session->OnImeFocusChanged.ExecuteIfBound(P->bIsEditable != 0, Bounds);
		}
		break;

	case EPipeMessageType::ImeCompositionRangeChanged:
		if (Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FImeCompositionRangeChangedHeader)))
		{
			const auto* H = reinterpret_cast<const AWVProtocol::FImeCompositionRangeChangedHeader*>(Packet.Payload.GetData());
			const uint32 SafeCount = FMath::Min<uint32>(H->RectCount, 256u);
			const int32 NeedBytes = static_cast<int32>(sizeof(*H) + SafeCount * sizeof(AWVProtocol::FImeRect));
			if (Packet.Payload.Num() >= NeedBytes)
			{
				TArray<FIntRect> Rects;
				Rects.Reserve(static_cast<int32>(SafeCount));
				const auto* InRects = reinterpret_cast<const AWVProtocol::FImeRect*>(Packet.Payload.GetData() + sizeof(*H));
				for (uint32 i = 0; i < SafeCount; ++i)
				{
					Rects.Emplace(
						InRects[i].X,
						InRects[i].Y,
						InRects[i].X + FMath::Max(0, InRects[i].Width),
						InRects[i].Y + FMath::Max(0, InRects[i].Height));
				}
				Session->OnImeCompositionRangeChanged.ExecuteIfBound(H->SelectionFrom, H->SelectionTo, Rects);
			}
		}
		break;

	case EPipeMessageType::ImeTextSelectionChanged:
		if (Packet.Payload.Num() >= static_cast<int32>(sizeof(AWVProtocol::FImeTextSelectionChangedPayload)))
		{
			const auto* P = reinterpret_cast<const AWVProtocol::FImeTextSelectionChangedPayload*>(Packet.Payload.GetData());
			Session->OnImeTextSelectionChanged.ExecuteIfBound(P->SelectionFrom, P->SelectionTo);
		}
		break;

	case EPipeMessageType::TooltipChanged:
	{
		const FString TooltipStr(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(Packet.Payload.GetData()), Packet.Payload.Num()));
		Session->OnTooltipChanged.ExecuteIfBound(TooltipStr);
		break;
	}

	default:
		break;
	}
}

FString FAcceleratedWebViewHostManager::ResolveRemoteDevToolsDirectUrl(const FString& PreferredPageUrl, int32 TimeoutMs, FString* OutRawJson) const
{
	if (ActiveDevToolsPort <= 0)
	{
		return FString();
	}

	const FString BaseUrl = FString::Printf(TEXT("http://127.0.0.1:%d"), ActiveDevToolsPort);
#if PLATFORM_WINDOWS
	FString JsonBody;
	if (!HttpGetLocalhostText(ActiveDevToolsPort, "/json/list", TimeoutMs, JsonBody))
	{
		return BaseUrl;
	}
	if (OutRawJson)
	{
		*OutRawJson = JsonBody;
	}

	TArray<TSharedPtr<FJsonValue>> Items;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonBody);
	if (!FJsonSerializer::Deserialize(Reader, Items))
	{
		return BaseUrl;
	}

	// Probe once whether this CEF runtime serves bundled offline DevTools at /devtools/inspector.html
	// (avoids unreachable https://chrome-devtools-frontend.appspot.com/ in offline/intranet/China packaged deployments!)
	FString ProbeInspectorBody;
	const bool bHasLocalOfflineInspector = HttpGetLocalhostText(ActiveDevToolsPort, "/devtools/inspector.html", TimeoutMs, ProbeInspectorBody);

	FString FallbackFrontend;
	for (const TSharedPtr<FJsonValue>& Val : Items)
	{
		const TSharedPtr<FJsonObject>* ObjPtr = nullptr;
		if (!Val.IsValid() || !Val->TryGetObject(ObjPtr) || !ObjPtr || !(*ObjPtr).IsValid())
		{
			continue;
		}
		const TSharedPtr<FJsonObject>& Obj = *ObjPtr;
		FString TypeStr;
		Obj->TryGetStringField(TEXT("type"), TypeStr);
		if (!TypeStr.Equals(TEXT("page"), ESearchCase::IgnoreCase))
		{
			continue;
		}

		FString PageId;
		Obj->TryGetStringField(TEXT("id"), PageId);

		FString FrontendUrl;
		Obj->TryGetStringField(TEXT("devtoolsFrontendUrl"), FrontendUrl);

		FString FullInspectorUrl;
		if (bHasLocalOfflineInspector && !PageId.IsEmpty())
		{
			// 100% offline localhost DevTools served directly from CEF's bundled resources.pak!
			FullInspectorUrl = FString::Printf(
				TEXT("http://127.0.0.1:%d/devtools/inspector.html?ws=127.0.0.1:%d/devtools/page/%s"),
				ActiveDevToolsPort,
				ActiveDevToolsPort,
				*PageId);
		}
		else if (!FrontendUrl.IsEmpty())
		{
			FullInspectorUrl = FrontendUrl.StartsWith(TEXT("/"))
				? (BaseUrl + FrontendUrl)
				: FrontendUrl;
		}
		else
		{
			continue;
		}

		if (FallbackFrontend.IsEmpty())
		{
			FallbackFrontend = FullInspectorUrl;
		}

		FString PageUrl;
		Obj->TryGetStringField(TEXT("url"), PageUrl);
		if (!PreferredPageUrl.IsEmpty() && PageUrl.Equals(PreferredPageUrl, ESearchCase::IgnoreCase))
		{
			return FullInspectorUrl;
		}
	}

	return !FallbackFrontend.IsEmpty() ? FallbackFrontend : BaseUrl;
#else
	return BaseUrl;
#endif
}

void FAcceleratedWebViewHostManager::OpenRemoteDevToolsInExternalBrowser(const FString& PreferredPageUrl) const
{
	if (ActiveDevToolsPort <= 0)
	{
		return;
	}

	const int32 PortCopy = ActiveDevToolsPort;
	const FString UrlCopy = PreferredPageUrl;
	TWeakPtr<const FAcceleratedWebViewHostManager> WeakSelf = AsShared();

	Async(EAsyncExecution::ThreadPool, [WeakSelf, PortCopy, UrlCopy]()
	{
		FString TargetUrl = FString::Printf(TEXT("http://127.0.0.1:%d"), PortCopy);
		if (TSharedPtr<const FAcceleratedWebViewHostManager> Self = WeakSelf.Pin())
		{
			const FString DirectUrl = Self->ResolveRemoteDevToolsDirectUrl(UrlCopy, 300, nullptr);
			if (!DirectUrl.IsEmpty())
			{
				TargetUrl = DirectUrl;
			}
		}

		UE_LOG(LogAcceleratedWebView, Display, TEXT("[AWV DevTools] Opening frontend DevTools console in external browser: %s"), *TargetUrl);
		FPlatformProcess::LaunchURL(*TargetUrl, nullptr, nullptr);
	});
}

void FAcceleratedWebViewHostManager::BroadcastGlobalConfig(bool bUseGpuSharedTexture, float /*RenderScaleOverride*/)
{
	for (auto& Kv : ActiveViews)
	{
		if (TSharedPtr<FAcceleratedWebViewSession> Session = Kv.Value.Pin())
		{
			Session->SetRenderConfig(bUseGpuSharedTexture, 10, 60);
		}
	}
}
