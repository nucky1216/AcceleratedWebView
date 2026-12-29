// Out-of-process CEF 128 GPU Shared Texture Host Executable for UE 5.3 AcceleratedWebView plugin.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "AcceleratedWebViewIPCProtocol.h"
#include "HostCefClient.h"
#include "HostGpuBridge.h"
#include "HostLocalScheme.h"

#include "include/cef_app.h"
#include "include/cef_browser.h"
#include "include/cef_parser.h"
#include "include/cef_scheme.h"
#include "include/cef_task.h"
#include "include/cef_version.h"
#include "include/base/cef_callback.h"
#include "include/wrapper/cef_closure_task.h"
#include "include/wrapper/cef_helpers.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace
{
	struct FHostLaunchArgs
	{
		std::wstring CefRuntimeDir;
		std::wstring SessionId;
		std::wstring CacheDir;
		std::wstring ProjectDir;
		DWORD ParentPid = 0;
		uint64_t AdapterLuid = 0;
		int DevToolsPort = 0;
		bool bDisableGpu = false;
		bool bDisableLocalMediaScheme = false;
	};

	bool ParseArgValue(const std::wstring& Arg, const wchar_t* Prefix, std::wstring& OutVal)
	{
		const size_t PrefixLen = wcslen(Prefix);
		if (Arg.size() >= PrefixLen && _wcsnicmp(Arg.c_str(), Prefix, PrefixLen) == 0)
		{
			OutVal = Arg.substr(PrefixLen);
			return true;
		}
		return false;
	}

	FHostLaunchArgs ParseCommandLineArgs()
	{
		FHostLaunchArgs Result;
		int Argc = 0;
		LPWSTR* Argv = CommandLineToArgvW(GetCommandLineW(), &Argc);
		if (!Argv)
		{
			return Result;
		}

		for (int i = 1; i < Argc; ++i)
		{
			std::wstring Arg = Argv[i];
			std::wstring Val;
			if (ParseArgValue(Arg, L"--cef-runtime-dir=", Val))
			{
				Result.CefRuntimeDir = Val;
			}
			else if (ParseArgValue(Arg, L"--session-id=", Val))
			{
				Result.SessionId = Val;
			}
			else if (ParseArgValue(Arg, L"--cache-dir=", Val))
			{
				Result.CacheDir = Val;
			}
			else if (ParseArgValue(Arg, L"--project-dir=", Val))
			{
				Result.ProjectDir = Val;
			}
			else if (ParseArgValue(Arg, L"--parent-pid=", Val))
			{
				Result.ParentPid = static_cast<DWORD>(wcstoul(Val.c_str(), nullptr, 10));
			}
			else if (ParseArgValue(Arg, L"--adapter-luid=", Val))
			{
				const size_t Comma = Val.find(L',');
				if (Comma != std::wstring::npos)
				{
					const uint64_t High = _wcstoui64(Val.substr(0, Comma).c_str(), nullptr, 10);
					const uint64_t Low = _wcstoui64(Val.substr(Comma + 1).c_str(), nullptr, 10);
					Result.AdapterLuid = (High << 32) | (Low & 0xFFFFFFFFull);
				}
			}
			else if (ParseArgValue(Arg, L"--devtools-port=", Val))
			{
				Result.DevToolsPort = _wtoi(Val.c_str());
			}
			else if (_wcsicmp(Arg.c_str(), L"--disable-gpu") == 0)
			{
				Result.bDisableGpu = true;
			}
			else if (_wcsicmp(Arg.c_str(), L"--disable-local-media-scheme") == 0)
			{
				Result.bDisableLocalMediaScheme = true;
			}
		}

		LocalFree(Argv);
		return Result;
	}

	std::wstring GetSelfExecutablePath()
	{
		wchar_t Buf[MAX_PATH * 4] = {};
		const DWORD Len = GetModuleFileNameW(nullptr, Buf, static_cast<DWORD>(sizeof(Buf) / sizeof(Buf[0])));
		return std::wstring(Buf, Len);
	}

	bool ReadExactFromPipe(HANDLE Pipe, HANDLE IoEvent, void* Dst, uint32_t Size)
	{
		uint8_t* Ptr = static_cast<uint8_t*>(Dst);
		uint32_t Remaining = Size;
		while (Remaining > 0)
		{
			ResetEvent(IoEvent);
			OVERLAPPED Ov = {};
			Ov.hEvent = IoEvent;
			DWORD BytesRead = 0;
			BOOL bOk = ReadFile(Pipe, Ptr, Remaining, &BytesRead, &Ov);
			if (!bOk)
			{
				const DWORD Err = GetLastError();
				if (Err != ERROR_IO_PENDING)
				{
					return false;
				}
				if (!GetOverlappedResult(Pipe, &Ov, &BytesRead, TRUE))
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
		return true;
	}

	bool WriteExactToPipe(HANDLE Pipe, HANDLE IoEvent, const void* Src, uint32_t Size)
	{
		const uint8_t* Ptr = static_cast<const uint8_t*>(Src);
		uint32_t Remaining = Size;
		while (Remaining > 0)
		{
			ResetEvent(IoEvent);
			OVERLAPPED Ov = {};
			Ov.hEvent = IoEvent;
			DWORD BytesWritten = 0;
			BOOL bOk = WriteFile(Pipe, Ptr, Remaining, &BytesWritten, &Ov);
			if (!bOk)
			{
				const DWORD Err = GetLastError();
				if (Err != ERROR_IO_PENDING)
				{
					return false;
				}
				if (!GetOverlappedResult(Pipe, &Ov, &BytesWritten, TRUE))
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
		return true;
	}

	std::string EscapeJsString(const std::string& Input)
	{
		std::string Out;
		Out.reserve(Input.size() + 16);
		for (char C : Input)
		{
			switch (C)
			{
			case '\\': Out += "\\\\"; break;
			case '\'': Out += "\\'"; break;
			case '\"': Out += "\\\""; break;
			case '\n': Out += "\\n"; break;
			case '\r': Out += "\\r"; break;
			case '\t': Out += "\\t"; break;
			default:   Out += C; break;
			}
		}
		return Out;
	}

	class FHostSessionController
	{
	public:
		FHostSessionController(const FHostLaunchArgs& InArgs, HANDLE InParentProc, FHostGpuDeviceContext& InGpuCtx)
			: Args(InArgs)
			, ParentProcessHandle(InParentProc)
			, GpuCtx(InGpuCtx)
		{
		}

		~FHostSessionController()
		{
			Stop();
		}

		bool ConnectPipe()
		{
			const std::wstring PipeName = L"\\\\.\\pipe\\AWV_Ctrl_" + Args.SessionId;
			for (int Attempt = 0; Attempt < 100; ++Attempt)
			{
				PipeHandle = CreateFileW(
					PipeName.c_str(),
					GENERIC_READ | GENERIC_WRITE,
					0,
					nullptr,
					OPEN_EXISTING,
					FILE_FLAG_OVERLAPPED,
					nullptr);
				if (PipeHandle != INVALID_HANDLE_VALUE)
				{
					break;
				}
				Sleep(25);
			}
			if (PipeHandle == INVALID_HANDLE_VALUE)
			{
				return false;
			}

			bRunning.store(true);
			WriteThread = std::thread([this]() { RunPipeWriter(); });
			ReadThread = std::thread([this]() { RunPipeReader(); });

			// Notify UE that Host & CEF 128 are initialized and ready
			AWVProtocol::FHostReadyPayload Ready = {};
			Ready.bGpuBridgeAvailable = GpuCtx.IsValid() ? 1u : 0u;
			Ready.HostPid = GetCurrentProcessId();
			Ready.AdapterLuidHigh = static_cast<uint32_t>(Args.AdapterLuid >> 32);
			Ready.AdapterLuidLow = static_cast<uint32_t>(Args.AdapterLuid & 0xFFFFFFFFull);
			EnqueuePipeSend(AWVProtocol::EPipeMessageType::HostReady, 0, &Ready, sizeof(Ready));
			return true;
		}

		void RequestShutdown()
		{
			if (!bShutdownRequested.exchange(true))
			{
				CefPostTask(TID_UI, base::BindOnce(&FHostSessionController::ShutdownOnUiThread, base::Unretained(this)));
			}
		}

		void Stop()
		{
			bRunning.store(false);
			WriteCv.notify_all();

			if (PipeHandle != INVALID_HANDLE_VALUE)
			{
				CancelIoEx(PipeHandle, nullptr);
				CloseHandle(PipeHandle);
				PipeHandle = INVALID_HANDLE_VALUE;
			}

			if (ReadThread.joinable())
			{
				ReadThread.join();
			}
			if (WriteThread.joinable())
			{
				WriteThread.join();
			}
		}

		void EnqueuePipeSend(AWVProtocol::EPipeMessageType MsgType, uint32_t ViewId, const void* Data, uint32_t Size)
		{
			if (!bRunning.load())
			{
				return;
			}
			std::vector<uint8_t> Packet(sizeof(AWVProtocol::FPipePacketHeader) + Size);
			auto* Header = reinterpret_cast<AWVProtocol::FPipePacketHeader*>(Packet.data());
			Header->MessageType = static_cast<uint32_t>(MsgType);
			Header->ViewId = ViewId;
			Header->PayloadSize = Size;
			Header->Flags = 0;
			if (Size > 0 && Data)
			{
				std::memcpy(Packet.data() + sizeof(AWVProtocol::FPipePacketHeader), Data, Size);
			}

			{
				std::lock_guard<std::mutex> Lock(WriteMutex);
				WriteQueue.push(std::move(Packet));
			}
			WriteCv.notify_one();
		}

	private:
		void RunPipeWriter()
		{
			HANDLE WriteEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			while (bRunning.load())
			{
				std::vector<uint8_t> Packet;
				{
					std::unique_lock<std::mutex> Lock(WriteMutex);
					WriteCv.wait(Lock, [this]() { return !bRunning.load() || !WriteQueue.empty(); });
					if (!bRunning.load())
					{
						break;
					}
					Packet = std::move(WriteQueue.front());
					WriteQueue.pop();
				}

				if (PipeHandle == INVALID_HANDLE_VALUE || !WriteExactToPipe(PipeHandle, WriteEvent, Packet.data(), static_cast<uint32_t>(Packet.size())))
				{
					RequestShutdown();
					break;
				}
			}
			if (WriteEvent)
			{
				CloseHandle(WriteEvent);
			}
		}

		void RunPipeReader()
		{
			HANDLE ReadEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			while (bRunning.load())
			{
				AWVProtocol::FPipePacketHeader Header = {};
				if (!ReadExactFromPipe(PipeHandle, ReadEvent, &Header, sizeof(Header)))
				{
					RequestShutdown();
					break;
				}

				if (Header.PayloadSize > 32u * 1024u * 1024u)
				{
					RequestShutdown();
					break;
				}

				std::vector<uint8_t> Payload(Header.PayloadSize);
				if (Header.PayloadSize > 0 && !ReadExactFromPipe(PipeHandle, ReadEvent, Payload.data(), Header.PayloadSize))
				{
					RequestShutdown();
					break;
				}

				// Coalesce rapid MouseMove packets directly in the pipe reader so Chromium's UI thread
				// ALWAYS processes the latest cursor coordinate with zero backlog/stutter when sweeping across tooltips!
				const auto MsgType = static_cast<AWVProtocol::EPipeMessageType>(Header.MessageType);
				if (MsgType == AWVProtocol::EPipeMessageType::MouseMove && Payload.size() >= sizeof(AWVProtocol::FMouseMovePayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FMouseMovePayload*>(Payload.data());
					bool bShouldPost = false;
					{
						std::lock_guard<std::mutex> Lock(PendingMoveMutex);
						FPendingMouseMoveState& Pending = PendingMouseMoves[Header.ViewId];
						Pending.X = P->X;
						Pending.Y = P->Y;
						Pending.Modifiers = P->Modifiers;
						Pending.bHasPending = true;
						if (!Pending.bTaskPosted)
						{
							Pending.bTaskPosted = true;
							bShouldPost = true;
						}
					}
					if (bShouldPost)
					{
						CefPostTask(TID_UI, base::BindOnce(
							&FHostSessionController::FlushPendingMouseMoveOnUiThread,
							base::Unretained(this),
							Header.ViewId));
					}
					continue;
				}

				CefPostTask(TID_UI, base::BindOnce(
					&FHostSessionController::HandleCommandOnUiThread,
					base::Unretained(this),
					MsgType,
					Header.ViewId,
					std::move(Payload)));
			}
			if (ReadEvent)
			{
				CloseHandle(ReadEvent);
			}
		}

		void FlushPendingMouseMoveOnUiThread(uint32_t ViewId)
		{
			CEF_REQUIRE_UI_THREAD();

			int32_t X = 0;
			int32_t Y = 0;
			uint32_t Modifiers = 0;
			bool bSend = false;
			{
				std::lock_guard<std::mutex> Lock(PendingMoveMutex);
				auto It = PendingMouseMoves.find(ViewId);
				if (It != PendingMouseMoves.end())
				{
					bSend = It->second.bHasPending;
					X = It->second.X;
					Y = It->second.Y;
					Modifiers = It->second.Modifiers;
					It->second.bHasPending = false;
					It->second.bTaskPosted = false;
				}
			}

			if (bSend)
			{
				if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
				{
					CefMouseEvent Ev;
					Ev.x = X;
					Ev.y = Y;
					Ev.modifiers = Modifiers;
					It->second->GetBrowser()->GetHost()->SendMouseMoveEvent(Ev, false);
				}
			}
		}

		void HandleCommandOnUiThread(AWVProtocol::EPipeMessageType MsgType, uint32_t ViewId, std::vector<uint8_t> Payload)
		{
			CEF_REQUIRE_UI_THREAD();

			using AWVProtocol::EPipeMessageType;
			switch (MsgType)
			{
			case EPipeMessageType::CreateView:
				HandleCreateView(ViewId, Payload);
				break;
			case EPipeMessageType::DestroyView:
				HandleDestroyView(ViewId);
				break;
			case EPipeMessageType::ResizeView:
				if (Payload.size() >= sizeof(AWVProtocol::FResizeViewPayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FResizeViewPayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end())
					{
						It->second->Resize(P->Width, P->Height, P->DeviceScaleFactor);
					}
				}
				break;
			case EPipeMessageType::LoadUrl:
				if (auto It = Views.find(ViewId); It != Views.end())
				{
					std::string Url(reinterpret_cast<const char*>(Payload.data()), Payload.size());
					if (It->second->GetBrowser() && It->second->GetBrowser()->GetMainFrame())
					{
						It->second->GetBrowser()->GetMainFrame()->LoadURL(Url);
					}
					else
					{
						It->second->SetPendingUrl(Url);
					}
				}
				break;
			case EPipeMessageType::LoadHtml:
				if (auto It = Views.find(ViewId); It != Views.end())
				{
					std::string Html(reinterpret_cast<const char*>(Payload.data()), Payload.size());
					if (It->second->GetBrowser() && It->second->GetBrowser()->GetMainFrame())
					{
						const std::string DataUrl = "data:text/html;charset=utf-8," + CefURIEncode(Html, false).ToString();
						It->second->GetBrowser()->GetMainFrame()->LoadURL(DataUrl);
					}
					else
					{
						It->second->SetPendingHtml(Html);
					}
				}
				break;
			case EPipeMessageType::Reload:
				if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser())
				{
					It->second->GetBrowser()->Reload();
				}
				break;
			case EPipeMessageType::GoBack:
				if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser())
				{
					It->second->GetBrowser()->GoBack();
				}
				break;
			case EPipeMessageType::GoForward:
				if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser())
				{
					It->second->GetBrowser()->GoForward();
				}
				break;
			case EPipeMessageType::MouseMove:
				if (Payload.size() >= sizeof(AWVProtocol::FMouseMovePayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FMouseMovePayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
					{
						CefMouseEvent Ev;
						Ev.x = P->X;
						Ev.y = P->Y;
						Ev.modifiers = P->Modifiers;
						It->second->GetBrowser()->GetHost()->SendMouseMoveEvent(Ev, false);
					}
				}
				break;
			case EPipeMessageType::MouseLeave:
				if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
				{
					CefMouseEvent Ev;
					Ev.x = -1;
					Ev.y = -1;
					Ev.modifiers = 0;
					It->second->GetBrowser()->GetHost()->SendMouseMoveEvent(Ev, true);
				}
				break;
			case EPipeMessageType::MouseButton:
				if (Payload.size() >= sizeof(AWVProtocol::FMouseButtonPayload))
				{
					// Flush latest coalesced hover position before dispatching click
					FlushPendingMouseMoveOnUiThread(ViewId);
					const auto* P = reinterpret_cast<const AWVProtocol::FMouseButtonPayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
					{
						CefMouseEvent Ev;
						Ev.x = P->X;
						Ev.y = P->Y;
						Ev.modifiers = P->Modifiers;
						CefBrowserHost::MouseButtonType Btn = MBT_LEFT;
						if (P->Button == AWVProtocol::MouseBtn_Middle) Btn = MBT_MIDDLE;
						else if (P->Button == AWVProtocol::MouseBtn_Right) Btn = MBT_RIGHT;
						It->second->GetBrowser()->GetHost()->SendMouseClickEvent(Ev, Btn, P->bMouseUp != 0, std::max(1, P->ClickCount));
					}
				}
				break;
			case EPipeMessageType::MouseWheel:
				if (Payload.size() >= sizeof(AWVProtocol::FMouseWheelPayload))
				{
					FlushPendingMouseMoveOnUiThread(ViewId);
					const auto* P = reinterpret_cast<const AWVProtocol::FMouseWheelPayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
					{
						CefMouseEvent Ev;
						Ev.x = P->X;
						Ev.y = P->Y;
						Ev.modifiers = P->Modifiers;
						It->second->GetBrowser()->GetHost()->SendMouseWheelEvent(Ev, P->DeltaX, P->DeltaY);
					}
				}
				break;
			case EPipeMessageType::KeyEvent:
				if (Payload.size() >= sizeof(AWVProtocol::FKeyEventPayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FKeyEventPayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
					{
						CefKeyEvent Ev;
						if (P->Kind == AWVProtocol::KeyEvent_RawKeyDown) Ev.type = KEYEVENT_RAWKEYDOWN;
						else if (P->Kind == AWVProtocol::KeyEvent_KeyUp) Ev.type = KEYEVENT_KEYUP;
						else Ev.type = KEYEVENT_CHAR;
						Ev.windows_key_code = P->WindowsKeyCode;
						Ev.native_key_code = P->NativeKeyCode;
						Ev.character = static_cast<char16_t>(P->Character);
						Ev.unmodified_character = static_cast<char16_t>(P->Character);
						Ev.modifiers = P->Modifiers;
						Ev.is_system_key = P->bIsSystemKey != 0;
						It->second->GetBrowser()->GetHost()->SendKeyEvent(Ev);
					}
				}
				break;
			case EPipeMessageType::FocusChange:
				if (Payload.size() >= sizeof(AWVProtocol::FFocusChangePayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FFocusChangePayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
					{
						It->second->GetBrowser()->GetHost()->SetFocus(P->bFocused != 0);
					}
				}
				break;
			case EPipeMessageType::ExecuteJs:
				if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetMainFrame())
				{
					std::string Code(reinterpret_cast<const char*>(Payload.data()), Payload.size());
					It->second->GetBrowser()->GetMainFrame()->ExecuteJavaScript(Code, "awv://ue-exec.js", 0);
				}
				break;
			case EPipeMessageType::SendJsonMessage:
				if (Payload.size() >= sizeof(AWVProtocol::FJsonMessagePayloadHeader))
				{
					const auto* H = reinterpret_cast<const AWVProtocol::FJsonMessagePayloadHeader*>(Payload.data());
					if (sizeof(*H) + H->EventNameByteLength + H->JsonByteLength <= Payload.size())
					{
						std::string EventName(reinterpret_cast<const char*>(Payload.data() + sizeof(*H)), H->EventNameByteLength);
						std::string JsonStr(reinterpret_cast<const char*>(Payload.data() + sizeof(*H) + H->EventNameByteLength), H->JsonByteLength);
						if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetMainFrame())
						{
							const std::string Js = "if(window.ue && window.ue._dispatchMessage){window.ue._dispatchMessage('" +
								EscapeJsString(EventName) + "','" + EscapeJsString(JsonStr) + "');}";
							It->second->GetBrowser()->GetMainFrame()->ExecuteJavaScript(Js, "awv://ue-msg.js", 0);
						}
					}
				}
				break;
			case EPipeMessageType::SetRenderConfig:
				if (Payload.size() >= sizeof(AWVProtocol::FSetRenderConfigPayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FSetRenderConfigPayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end())
					{
						It->second->UpdateRenderConfig(
							P->bUseGpuSharedTexture != 0,
							P->AlphaThreshold,
							P->TargetFrameRate,
							P->ZoomFactor,
							P->bMuteAudio != 0,
							P->bAllowContextMenu != 0);
					}
				}
				break;
			case EPipeMessageType::StopLoad:
				if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser())
				{
					It->second->GetBrowser()->StopLoad();
				}
				break;
			case EPipeMessageType::SetZoomFactor:
				if (Payload.size() >= sizeof(AWVProtocol::FSetZoomFactorPayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FSetZoomFactorPayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end())
					{
						It->second->SetZoomFactor(P->ZoomFactor);
					}
				}
				break;
			case EPipeMessageType::SetAudioMuted:
				if (Payload.size() >= sizeof(AWVProtocol::FSetBoolFlagPayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FSetBoolFlagPayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end())
					{
						It->second->SetAudioMuted(P->bEnabled != 0);
					}
				}
				break;
			case EPipeMessageType::SetContextMenuEnabled:
				if (Payload.size() >= sizeof(AWVProtocol::FSetBoolFlagPayload))
				{
					const auto* P = reinterpret_cast<const AWVProtocol::FSetBoolFlagPayload*>(Payload.data());
					if (auto It = Views.find(ViewId); It != Views.end())
					{
						It->second->SetAllowContextMenu(P->bEnabled != 0);
					}
				}
				break;
			case EPipeMessageType::OpenDevTools:
				// NOTE: In CEF 128+ OSR (windowless Alloy) hosts, spawning a native popup via ShowDevTools(SetAsPopup(nullptr))
				// can crash in packaged builds or trigger Chromium's "Last Browser Window Shutdown" bug when closed.
				// When remote debugging is enabled (default), UE opens the full Chrome DevTools in the external browser instead.
				// Only fall back to in-process ShowDevTools if remote debugging was explicitly disabled (DevToolsPort == 0),
				// and always isolate it with a dedicated CefClient so it never interferes with the main OSR view.
				if (Args.DevToolsPort <= 0)
				{
					if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
					{
						class FDevToolsIsolatedClient final : public CefClient
						{
							IMPLEMENT_REFCOUNTING(FDevToolsIsolatedClient);
						};
						CefWindowInfo DevWinInfo;
						DevWinInfo.SetAsPopup(nullptr, "AcceleratedWebView DevTools");
						CefBrowserSettings DevSettings;
						It->second->GetBrowser()->GetHost()->ShowDevTools(DevWinInfo, new FDevToolsIsolatedClient(), DevSettings, CefPoint());
					}
				}
				break;
			case EPipeMessageType::ImeSetComposition:
				if (Payload.size() >= sizeof(AWVProtocol::FImeSetCompositionPayloadHeader))
				{
					const auto* H = reinterpret_cast<const AWVProtocol::FImeSetCompositionPayloadHeader*>(Payload.data());
					if (sizeof(*H) + H->TextByteLength <= Payload.size())
					{
						if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
						{
							std::string Utf8Text(reinterpret_cast<const char*>(Payload.data() + sizeof(*H)), H->TextByteLength);
							CefString CefText;
							CefText.FromString(Utf8Text);

							std::vector<CefCompositionUnderline> Underlines;
							if (!CefText.empty())
							{
								CefCompositionUnderline Ul = {};
								Ul.range = CefRange(0, static_cast<uint32_t>(CefText.length()));
								Ul.color = 0xFF000000;
								Ul.background_color = 0x00000000;
								Ul.thick = 0;
								Ul.style = CEF_CUS_SOLID;
								Underlines.push_back(Ul);
							}

							const uint32_t MaxLen = static_cast<uint32_t>(CefText.length());
							const uint32_t SelFrom = std::min(H->SelectionFrom, MaxLen);
							const uint32_t SelTo = std::min(H->SelectionTo, MaxLen);
							It->second->GetBrowser()->GetHost()->ImeSetComposition(
								CefText,
								Underlines,
								CefRange(UINT32_MAX, UINT32_MAX),
								CefRange(SelFrom, SelTo));
						}
					}
				}
				break;
			case EPipeMessageType::ImeCommitText:
				if (Payload.size() >= sizeof(AWVProtocol::FImeCommitTextPayloadHeader))
				{
					const auto* H = reinterpret_cast<const AWVProtocol::FImeCommitTextPayloadHeader*>(Payload.data());
					if (sizeof(*H) + H->TextByteLength <= Payload.size())
					{
						if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
						{
							std::string Utf8Text(reinterpret_cast<const char*>(Payload.data() + sizeof(*H)), H->TextByteLength);
							CefString CefText;
							CefText.FromString(Utf8Text);
							It->second->GetBrowser()->GetHost()->ImeCommitText(CefText, CefRange(UINT32_MAX, UINT32_MAX), 0);
						}
					}
				}
				break;
			case EPipeMessageType::ImeCancelComposition:
				if (auto It = Views.find(ViewId); It != Views.end() && It->second->GetBrowser() && It->second->GetBrowser()->GetHost())
				{
					It->second->GetBrowser()->GetHost()->ImeCancelComposition();
				}
				break;
			case EPipeMessageType::ShutdownHost:
				RequestShutdown();
				break;
			default:
				break;
			}
		}

		void HandleCreateView(uint32_t ViewId, const std::vector<uint8_t>& Payload)
		{
			if (Payload.size() < sizeof(AWVProtocol::FCreateViewPayload))
			{
				return;
			}

			const auto* P = reinterpret_cast<const AWVProtocol::FCreateViewPayload*>(Payload.data());
			if (sizeof(*P) + P->UrlByteLength + P->HtmlByteLength > Payload.size())
			{
				return;
			}

			std::string InitialUrl(reinterpret_cast<const char*>(Payload.data() + sizeof(*P)), P->UrlByteLength);
			std::string InitialHtml(reinterpret_cast<const char*>(Payload.data() + sizeof(*P) + P->UrlByteLength), P->HtmlByteLength);

			// Destroy existing view with same ID if any
			HandleDestroyView(ViewId);

			auto Bridge = std::make_unique<FHostViewSurfaceBridge>(GpuCtx, ParentProcessHandle, Args.SessionId, ViewId);
			if (!Bridge->InitializeSharedViewMemory(P->AlphaThreshold))
			{
				return;
			}

			const bool bWantGpu = (P->bUseGpuSharedTexture != 0) && GpuCtx.IsValid() && !Args.bDisableGpu;
			bool bHandlesChanged = false;
			if (bWantGpu)
			{
				Bridge->EnsureGpuBuffers(std::max(1u, P->Width), std::max(1u, P->Height), bHandlesChanged);
			}

			auto PipeCallback = [this](AWVProtocol::EPipeMessageType MsgType, uint32_t Id, const void* Data, uint32_t Size)
			{
				EnqueuePipeSend(MsgType, Id, Data, Size);
			};

			CefRefPtr<FAwvCefClient> Client = new FAwvCefClient(
				ViewId,
				std::max(1u, P->Width),
				std::max(1u, P->Height),
				std::max(0.25f, P->DeviceScaleFactor),
				bWantGpu,
				P->ZoomFactor > 0.0f ? P->ZoomFactor : 1.0f,
				P->bMuteAudio != 0,
				P->bAllowContextMenu != 0,
				std::move(Bridge),
				PipeCallback);

			if (!InitialHtml.empty())
			{
				Client->SetPendingHtml(InitialHtml);
				if (InitialUrl.empty())
				{
					InitialUrl = "about:blank";
				}
			}
			else if (InitialUrl.empty())
			{
				InitialUrl = "about:blank";
			}

			Views[ViewId] = Client;

			if (bHandlesChanged && Client->GetSurfaceBridge())
			{
				AWVProtocol::FViewHandlesUpdatedPayload HandleMsg = {};
				HandleMsg.SlotGeneration = Client->GetSurfaceBridge()->GetSlotGeneration();
				HandleMsg.Width = Client->GetSurfaceBridge()->GetWidth();
				HandleMsg.Height = Client->GetSurfaceBridge()->GetHeight();
				HandleMsg.RenderMode = static_cast<uint32_t>(Client->GetSurfaceBridge()->GetCurrentRenderMode());
				HandleMsg.SlotHandles[0] = Client->GetSurfaceBridge()->GetParentSharedHandle(0);
				HandleMsg.SlotHandles[1] = Client->GetSurfaceBridge()->GetParentSharedHandle(1);
				EnqueuePipeSend(AWVProtocol::EPipeMessageType::ViewHandlesUpdated, ViewId, &HandleMsg, sizeof(HandleMsg));
			}

			CefWindowInfo WindowInfo;
			WindowInfo.SetAsWindowless(kNullWindowHandle);
			WindowInfo.shared_texture_enabled = bWantGpu ? 1 : 0;
#if CEF_VERSION_MAJOR >= 125
			WindowInfo.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
#endif

			CefBrowserSettings BrowserSettings;
			BrowserSettings.windowless_frame_rate = static_cast<int>(std::clamp(P->TargetFrameRate > 0 ? P->TargetFrameRate : 60u, 1u, 240u));
			BrowserSettings.background_color = (P->bTransparentBackground != 0) ? CefColorSetARGB(0, 0, 0, 0) : CefColorSetARGB(255, 16, 18, 22);

			CefBrowserHost::CreateBrowser(WindowInfo, Client, InitialUrl, BrowserSettings, nullptr, nullptr);
		}

		void HandleDestroyView(uint32_t ViewId)
		{
			{
				std::lock_guard<std::mutex> Lock(PendingMoveMutex);
				PendingMouseMoves.erase(ViewId);
			}
			auto It = Views.find(ViewId);
			if (It != Views.end())
			{
				It->second->CloseBrowser(true);
				Views.erase(It);
			}
		}

		void ShutdownOnUiThread()
		{
			CEF_REQUIRE_UI_THREAD();
			for (auto& Kv : Views)
			{
				Kv.second->CloseBrowser(true);
			}
			Views.clear();
			CefQuitMessageLoop();
		}

	private:
		FHostLaunchArgs Args;
		HANDLE ParentProcessHandle = nullptr;
		FHostGpuDeviceContext& GpuCtx;

		HANDLE PipeHandle = INVALID_HANDLE_VALUE;
		std::atomic<bool> bRunning{ false };
		std::atomic<bool> bShutdownRequested{ false };
		std::thread ReadThread;
		std::thread WriteThread;
		std::mutex WriteMutex;
		std::condition_variable WriteCv;
		std::queue<std::vector<uint8_t>> WriteQueue;

		struct FPendingMouseMoveState
		{
			int32_t X = 0;
			int32_t Y = 0;
			uint32_t Modifiers = 0;
			bool bHasPending = false;
			bool bTaskPosted = false;
		};

		std::mutex PendingMoveMutex;
		std::unordered_map<uint32_t, FPendingMouseMoveState> PendingMouseMoves;
		std::unordered_map<uint32_t, CefRefPtr<FAwvCefClient>> Views;
	};
}

int APIENTRY wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, LPWSTR /*lpCmdLine*/, int /*nCmdShow*/)
{
	const FHostLaunchArgs Args = ParseCommandLineArgs();

	// Configure delay-loaded CEF 128 runtime DLL search path BEFORE touching any CEF symbol!
	if (!Args.CefRuntimeDir.empty())
	{
		SetDllDirectoryW(Args.CefRuntimeDir.c_str());
	}

	CefMainArgs MainArgs(hInstance);
	CefRefPtr<FAwvCefApp> App = new FAwvCefApp(Args.AdapterLuid, !Args.bDisableGpu, Args.DevToolsPort > 0);

	// Sub-processes (GPU / Renderer / Utility) execute and exit here cleanly.
	const int SubExitCode = CefExecuteProcess(MainArgs, App, nullptr);
	if (SubExitCode >= 0)
	{
		return SubExitCode;
	}

	// Host Browser process startup
	HANDLE ParentProcessHandle = nullptr;
	if (Args.ParentPid != 0)
	{
		ParentProcessHandle = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, Args.ParentPid);
	}

	// Initialize same-adapter D3D12 + D3D11 shared texture bridge
	FHostGpuDeviceContext GpuCtx;
	if (!Args.bDisableGpu)
	{
		GpuCtx.Initialize(Args.AdapterLuid);
	}

	CefSettings Settings;
	Settings.no_sandbox = 1;
	Settings.windowless_rendering_enabled = 1;
	Settings.multi_threaded_message_loop = 0;
	Settings.external_message_pump = 0; // Native high-frequency Chrome message loop, completely decoupled from UE FPS!
	Settings.background_color = CefColorSetARGB(0, 0, 0, 0);
	Settings.log_severity = LOGSEVERITY_WARNING;
	if (Args.DevToolsPort > 0)
	{
		Settings.remote_debugging_port = Args.DevToolsPort;
	}

	const std::wstring SelfExe = GetSelfExecutablePath();
	CefString(&Settings.browser_subprocess_path) = SelfExe;

	if (!Args.CefRuntimeDir.empty())
	{
		CefString(&Settings.resources_dir_path) = Args.CefRuntimeDir;
		// Support both standard CEF distribution layout (<dir>\locales) and UE 5.8 layout (<dir>\Resources\locales)
		const std::wstring FlatLocalesDir = Args.CefRuntimeDir + L"\\locales";
		const DWORD FlatAttr = GetFileAttributesW(FlatLocalesDir.c_str());
		if (FlatAttr != INVALID_FILE_ATTRIBUTES && (FlatAttr & FILE_ATTRIBUTE_DIRECTORY) != 0)
		{
			CefString(&Settings.locales_dir_path) = FlatLocalesDir;
		}
		else
		{
			const std::wstring NestedLocalesDir = Args.CefRuntimeDir + L"\\Resources\\locales";
			CefString(&Settings.locales_dir_path) = NestedLocalesDir;
		}
	}

	if (!Args.CacheDir.empty())
	{
		CreateDirectoryW(Args.CacheDir.c_str(), nullptr);
		CefString(&Settings.root_cache_path) = Args.CacheDir;
		CefString(&Settings.cache_path) = Args.CacheDir;
		const std::wstring LogFile = Args.CacheDir + L"\\awv_cef.log";
		CefString(&Settings.log_file) = LogFile;
	}

	if (!CefInitialize(MainArgs, Settings, App, nullptr))
	{
		if (ParentProcessHandle)
		{
			CloseHandle(ParentProcessHandle);
		}
		return 2;
	}

	if (!Args.bDisableLocalMediaScheme)
	{
		CefRegisterSchemeHandlerFactory("awvlocal", "", new FAwvLocalSchemeHandlerFactory(Args.ProjectDir));
	}

	FHostSessionController Controller(Args, ParentProcessHandle, GpuCtx);
	if (!Controller.ConnectPipe())
	{
		CefShutdown();
		if (ParentProcessHandle)
		{
			CloseHandle(ParentProcessHandle);
		}
		return 3;
	}

	// Parent process watchdog thread: if UE crashes or exits abruptly, tear down Host & Chromium subprocesses cleanly.
	std::atomic<bool> bHostExiting{ false };
	std::thread WatchdogThread;
	if (ParentProcessHandle)
	{
		WatchdogThread = std::thread([ParentProcessHandle, &Controller, &bHostExiting]()
		{
			while (!bHostExiting.load())
			{
				const DWORD WaitRes = WaitForSingleObject(ParentProcessHandle, 200);
				if (WaitRes == WAIT_OBJECT_0)
				{
					Controller.RequestShutdown();
					// Give CEF 1.5s to close gracefully, then hard-exit so no orphan process remains.
					Sleep(1500);
					if (!bHostExiting.load())
					{
						ExitProcess(0);
					}
					break;
				}
			}
		});
	}

	CefRunMessageLoop();

	bHostExiting.store(true);
	Controller.Stop();
	CefShutdown();
	GpuCtx.Shutdown();

	if (WatchdogThread.joinable())
	{
		WatchdogThread.join();
	}
	if (ParentProcessHandle)
	{
		CloseHandle(ParentProcessHandle);
	}

	return 0;
}
