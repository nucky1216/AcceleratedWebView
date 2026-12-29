// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "AcceleratedWebViewTypes.h"
#include "AcceleratedWebViewIPCProtocol.h"
#include "Containers/Queue.h"
#include "HAL/Runnable.h"

class UAcceleratedWebViewTexture;
class FAcceleratedWebViewHostManager;
class FRunnableThread;

DECLARE_DELEGATE_OneParam(FAwvOnUrlChanged, const FString& /*NewUrl*/);
DECLARE_DELEGATE_OneParam(FAwvOnTitleChanged, const FString& /*NewTitle*/);
DECLARE_DELEGATE_FourParams(FAwvOnLoadStateChanged, bool /*bIsLoading*/, bool /*bCanGoBack*/, bool /*bCanGoForward*/, int32 /*HttpStatusCode*/);
DECLARE_DELEGATE_FourParams(FAwvOnConsoleMessage, int32 /*Severity*/, int32 /*LineNumber*/, const FString& /*Source*/, const FString& /*Message*/);
DECLARE_DELEGATE_TwoParams(FAwvOnJsMessage, const FString& /*EventName*/, const FString& /*JsonPayload*/);
DECLARE_DELEGATE_TwoParams(FAwvOnImeFocusChanged, bool /*bIsEditable*/, const FIntRect& /*ElementBounds*/);
DECLARE_DELEGATE_ThreeParams(FAwvOnImeCompositionRangeChanged, uint32 /*SelectionFrom*/, uint32 /*SelectionTo*/, const TArray<FIntRect>& /*CharacterBounds*/);
DECLARE_DELEGATE_TwoParams(FAwvOnImeTextSelectionChanged, uint32 /*SelectionFrom*/, uint32 /*SelectionTo*/);
DECLARE_DELEGATE_OneParam(FAwvOnTooltipChanged, const FString& /*TooltipText*/);

/**
 * Per-view proxy linking a Slate/UMG WebView to its shared-memory view header, alpha bitmask,
 * double-buffered UAcceleratedWebViewTexture, and the shared CEF 128 Host process.
 */
class ACCELERATEDWEBVIEW_API FAcceleratedWebViewSession : public TSharedFromThis<FAcceleratedWebViewSession>
{
public:
	FAcceleratedWebViewSession(
		TWeakPtr<FAcceleratedWebViewHostManager> InManager,
		const FString& InSessionId,
		uint32 InViewId,
		UAcceleratedWebViewTexture* InTexture);
	~FAcceleratedWebViewSession();

	void Close();
	bool IsClosed() const { return bClosed; }
	uint32 GetViewId() const { return ViewId; }

	// Navigation & JS commands (non-blocking, enqueued to background pipe writer)
	void Resize(uint32 PhysicalWidth, uint32 PhysicalHeight, float DeviceScaleFactor);
	void LoadUrl(const FString& Url);
	void LoadHtml(const FString& Html);
	void Reload();
	void StopLoad();
	void GoBack();
	void GoForward();
	void ExecuteJavascript(const FString& Script);
	void SendJsonMessage(const FString& EventName, const FString& JsonPayload);
	void SetRenderConfig(bool bUseGpuSharedTexture, uint32 AlphaThreshold, uint32 TargetFrameRate, float ZoomFactor = 1.0f, bool bMuteAudio = false, bool bAllowContextMenu = false);
	void SetZoomFactor(float ZoomFactor);
	void SetAudioMuted(bool bMuted);
	void SetAllowContextMenu(bool bAllow);
	void OpenDevTools();

	/** Returns the localhost Chrome Remote DevTools index URL (e.g. "http://127.0.0.1:9222") if enabled, else empty. */
	FString GetRemoteDevToolsIndexUrl() const;

	/** Queries localhost /json/list synchronously (with short timeout) to resolve the direct inspector URL for this view. */
	FString ResolveRemoteDevToolsDirectUrl(int32 TimeoutMs = 250, FString* OutRawJson = nullptr) const;

	const FString& GetCurrentUrl() const { return CurrentUrl; }
	const FString& GetCurrentTitle() const { return CurrentTitle; }
	bool IsLoading() const { return bIsLoading; }
	bool CanGoBack() const { return bCanGoBack; }
	bool CanGoForward() const { return bCanGoForward; }

	// Input forwarding
	void SendMouseMove(int32 CssX, int32 CssY, uint32 CefModifiers, bool bQueryCssHitTest);
	void SendMouseLeave();
	void SendMouseButton(int32 CssX, int32 CssY, AWVProtocol::EMouseButtonKind Button, bool bMouseUp, int32 ClickCount, uint32 CefModifiers);
	void SendMouseWheel(int32 CssX, int32 CssY, int32 DeltaX, int32 DeltaY, uint32 CefModifiers);
	void SendKeyEvent(AWVProtocol::EKeyEventKind Kind, int32 WindowsKeyCode, int32 NativeKeyCode, uint32 Character, uint32 CefModifiers, bool bIsSystemKey);
	void SendFocusChange(bool bFocused);

	// Slate IME forwarding
	void SendImeSetComposition(const FString& Text, uint32 SelectionFrom, uint32 SelectionTo);
	void SendImeCommitText(const FString& Text);
	void SendImeCancelComposition();

	/**
	 * Zero-latency synchronous O(1) hit-test evaluation on GameThread using lock-free shared memory
	 * (1/8 GPU-downsampled Alpha bitmask + CSS pointer-events state).
	 * Returns true if point hits opaque/interactive web UI (should consume mouse), false if transparent passthrough.
	 */
	bool EvaluateHitTest(float NormalizedU, float NormalizedV, EWebViewHitTestMode Mode, int32 CssX, int32 CssY, bool bAllowCssFallback = true) const;

	/** Maps host-reported CEF cursor shape to Slate EMouseCursor::Type. */
	EMouseCursor::Type GetCurrentSlateCursor() const;

	/** Called on GameThread during Slate Tick/Paint to swap active GPU slot or upload software fallback if FrameSeq advanced. Returns true when a new frame was bound. */
	bool SyncLatestFrameToTexture();

	/** Returns live runtime telemetry (FPS, GPU copy micros, RHI mode, resolution, etc.). */
	FAcceleratedWebViewStats GetRuntimeStats(bool bCurrentCursorOverUi) const;

	/** Diagnostics helper: returns AlphaMaskSeq and count of opaque bits in active alpha mask. */
	void GetAlphaMaskDiagnostics(int64& OutAlphaMaskSeq, int32& OutOpaqueBits, int32& OutTotalBits, uint32& OutHostErr) const;

	/** Pure unit-testable helper for hit-test fusion logic. */
	static bool CombineAlphaAndCssHitTest(EWebViewHitTestMode Mode, bool bHasAlphaMask, bool bAlphaOpaque, AWVProtocol::ECssHitState CssState);

	// Delegates invoked on GameThread
	FAwvOnUrlChanged OnUrlChanged;
	FAwvOnTitleChanged OnTitleChanged;
	FAwvOnLoadStateChanged OnLoadStateChanged;
	FAwvOnConsoleMessage OnConsoleMessage;
	FAwvOnJsMessage OnJsMessage;
	FAwvOnImeFocusChanged OnImeFocusChanged;
	FAwvOnImeCompositionRangeChanged OnImeCompositionRangeChanged;
	FAwvOnImeTextSelectionChanged OnImeTextSelectionChanged;
	FAwvOnTooltipChanged OnTooltipChanged;

private:
	friend class FAcceleratedWebViewHostManager;

	void HandleViewHandlesUpdated(const AWVProtocol::FViewHandlesUpdatedPayload& Payload);
	bool EnsureSharedViewMapped();
	void UnmapSharedView();
	bool EnsureSoftwareFbMapped(uint32 Generation, uint32 Width, uint32 Height);
	void UnmapSoftwareFb();

private:
	TWeakPtr<FAcceleratedWebViewHostManager> HostManagerWeak;
	FString SessionId;
	uint32 ViewId = 0;
	TWeakObjectPtr<UAcceleratedWebViewTexture> TextureWeak;
	bool bClosed = false;

	// Shared view memory (132 KB: 4KB header + 2x64KB 1-bit Alpha bitmask)
	void* SharedViewMapHandle = nullptr;
	void* SharedViewBase = nullptr;
	AWVProtocol::FSharedViewHeader* SharedHeader = nullptr;

	// Optional software fallback framebuffer mapping
	void* SoftwareFbMapHandle = nullptr;
	const uint8* SoftwareFbBase = nullptr;
	uint32 MappedSoftwareGeneration = 0;
	uint32 MappedSoftwareWidth = 0;
	uint32 MappedSoftwareHeight = 0;

	// Tracking state for lock-free frame sync
	int64 LastConsumedFrameSeq = 0;
	int32 LastBoundGpuSlot = -1;
	uint32 LastImportedSlotGen = 0;

	// Cached navigation state synced from Host callbacks
	FString CurrentUrl;
	FString CurrentTitle;
	bool bIsLoading = false;
	bool bCanGoBack = false;
	bool bCanGoForward = false;
};

/**
 * Manages the single out-of-process CEF 128 Host executable, full-duplex overlapped NamedPipe I/O threads,
 * and GameThread message dispatch for all active WebView sessions.
 */
class ACCELERATEDWEBVIEW_API FAcceleratedWebViewHostManager : public TSharedFromThis<FAcceleratedWebViewHostManager>
{
public:
	FAcceleratedWebViewHostManager();
	~FAcceleratedWebViewHostManager();

	bool EnsureHostStarted();
	void Shutdown();

	bool IsHostReady() const { return bHostReady.Load(); }
	bool IsHostProcessRunning() const;
	FString GetLastStartupError() const { return LastStartupError; }
	int32 GetActiveDevToolsPort() const { return ActiveDevToolsPort; }
	FString ResolveRemoteDevToolsDirectUrl(const FString& PreferredPageUrl, int32 TimeoutMs = 250, FString* OutRawJson = nullptr) const;
	void OpenRemoteDevToolsInExternalBrowser(const FString& PreferredPageUrl) const;

	TSharedPtr<FAcceleratedWebViewSession> CreateView(const FAcceleratedWebViewCreateOptions& Options, UAcceleratedWebViewTexture* TargetTexture);
	void DestroyView(uint32 ViewId);

	/** Pumps incoming Host->UE messages on GameThread. Called by UAcceleratedWebViewSubsystem ticker. */
	void PumpIncomingMessages_GameThread();

	/** Enqueues a packet for background overlapped pipe writer (non-blocking). */
	void SendPacket(AWVProtocol::EPipeMessageType MsgType, uint32 ViewId, const void* Data, uint32 Size);

	int32 GetActiveViewCount() const { return ActiveViews.Num(); }
	void BroadcastGlobalConfig(bool bUseGpuSharedTexture, float RenderScaleOverride);

private:
	struct FOutgoingPacket
	{
		TArray<uint8> Bytes;
	};

	struct FIncomingPacket
	{
		AWVProtocol::EPipeMessageType MsgType = AWVProtocol::EPipeMessageType::HostReady;
		uint32 ViewId = 0;
		TArray<uint8> Payload;
	};

	class FPipeIoWorker : public FRunnable
	{
	public:
		explicit FPipeIoWorker(FAcceleratedWebViewHostManager& InOwner, bool InbIsWriter)
			: Owner(InOwner), bIsWriter(InbIsWriter) {}
		virtual uint32 Run() override;
	private:
		FAcceleratedWebViewHostManager& Owner;
		bool bIsWriter = false;
	};

	void RunReaderLoop();
	void RunWriterLoop();
	void HandleIncomingPacket_GameThread(FIncomingPacket&& Packet);

private:
	FString SessionId;
	FString PipeName;
	FString CacheDir;
	FString LastStartupError;

	void* PipeHandle = nullptr;
	void* HostProcessHandle = nullptr;
	uint32 HostPid = 0;
	int32 ActiveDevToolsPort = 0;
	void* WriteWakeEvent = nullptr;

	TAtomic<bool> bStopThreads{ false };
	TAtomic<bool> bPipeConnected{ false };
	TAtomic<bool> bHostReady{ false };
	TAtomic<uint32> NextViewId{ 1 };

	TUniquePtr<FPipeIoWorker> ReaderWorker;
	TUniquePtr<FPipeIoWorker> WriterWorker;
	FRunnableThread* ReaderThread = nullptr;
	FRunnableThread* WriterThread = nullptr;

	TQueue<FOutgoingPacket, EQueueMode::Mpsc> OutgoingQueue;
	TQueue<FIncomingPacket, EQueueMode::Mpsc> IncomingQueue;

	TMap<uint32, TWeakPtr<FAcceleratedWebViewSession>> ActiveViews;
};
