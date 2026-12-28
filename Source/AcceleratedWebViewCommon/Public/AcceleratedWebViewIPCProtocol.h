// Copyright Epic Games, Inc. All Rights Reserved.
// Shared pure C++ POD IPC & Shared-Memory protocol between UE 5.3 AcceleratedWebView plugin and AcceleratedWebViewHost.exe.

#pragma once

#include <cstdint>
#include <cstring>

namespace AWVProtocol
{
	constexpr uint32_t kMagic = 0x41575631u; // 'AWV1'
	constexpr uint32_t kProtocolVersion = 1u;
	constexpr uint32_t kHeaderSizeBytes = 4096u;
	constexpr uint32_t kAlphaMaskSlotBytes = 65536u; // 64 KB per slot -> up to 524,288 bits (e.g. 1024x512 at 1/8 scale covers 8K)
	constexpr uint32_t kAlphaDownsampleDivisor = 8u;
	constexpr uint32_t kSharedViewTotalBytes = kHeaderSizeBytes + kAlphaMaskSlotBytes * 2u;

	enum class ERenderMode : uint32_t
	{
		None = 0,
		GpuSharedD3D12NT = 1,
		CpuSharedMemory = 2
	};

	enum class ECssHitState : int32_t
	{
		Unknown = 0,
		Passthrough = 1,
		Interactive = 2
	};

	enum class ECursorShape : int32_t
	{
		Default = 0,
		Hand = 1,
		TextEditBeam = 2,
		Crosshairs = 3,
		ResizeLeftRight = 4,
		ResizeUpDown = 5,
		ResizeSouthEast = 6,
		ResizeSouthWest = 7,
		CardinalCross = 8,
		GrabHand = 9,
		GrabHandClosed = 10,
		SlashedCircle = 11,
		None = 12
	};

	enum class EPipeMessageType : uint32_t
	{
		// UE -> Host
		CreateView = 1,
		DestroyView = 2,
		ResizeView = 3,
		LoadUrl = 4,
		LoadHtml = 5,
		Reload = 6,
		GoBack = 7,
		GoForward = 8,
		MouseMove = 9,
		MouseButton = 10,
		MouseWheel = 11,
		MouseLeave = 12,
		KeyEvent = 13,
		FocusChange = 14,
		ExecuteJs = 15,
		SendJsonMessage = 16,
		SetRenderConfig = 17,
		OpenDevTools = 18,
		ShutdownHost = 19,
		StopLoad = 20,
		SetZoomFactor = 21,
		SetAudioMuted = 22,
		SetContextMenuEnabled = 23,
		ImeSetComposition = 24,
		ImeCommitText = 25,
		ImeCancelComposition = 26,

		// Host -> UE
		HostReady = 100,
		ViewHandlesUpdated = 101,
		UrlChanged = 102,
		TitleChanged = 103,
		LoadStateChanged = 104,
		ConsoleMessage = 105,
		JsMessage = 106,
		HostLog = 107,
		ImeFocusChanged = 108,
		ImeCompositionRangeChanged = 109,
		ImeTextSelectionChanged = 110,
		TooltipChanged = 111
	};

	enum EKeyEventKind : uint32_t
	{
		KeyEvent_RawKeyDown = 0,
		KeyEvent_KeyUp = 1,
		KeyEvent_Char = 2
	};

	enum EMouseButtonKind : uint32_t
	{
		MouseBtn_Left = 0,
		MouseBtn_Middle = 1,
		MouseBtn_Right = 2
	};

#pragma pack(push, 8)
	struct FPipePacketHeader
	{
		uint32_t MessageType;
		uint32_t ViewId;
		uint32_t PayloadSize;
		uint32_t Flags;
	};

	struct FCreateViewPayload
	{
		uint32_t Width;
		uint32_t Height;
		float DeviceScaleFactor;
		uint32_t TargetFrameRate;
		uint32_t bTransparentBackground;
		uint32_t bUseGpuSharedTexture;
		uint32_t AlphaThreshold;
		float ZoomFactor;
		uint32_t bMuteAudio;
		uint32_t bAllowContextMenu;
		uint32_t UrlByteLength;
		uint32_t HtmlByteLength;
		// Followed by UTF-8 Url bytes (no null terminator needed) + UTF-8 Html bytes
	};

	struct FResizeViewPayload
	{
		uint32_t Width;
		uint32_t Height;
		float DeviceScaleFactor;
	};

	struct FMouseMovePayload
	{
		int32_t X;
		int32_t Y;
		uint32_t Modifiers;
		uint32_t bQueryCssHitTest;
	};

	struct FMouseButtonPayload
	{
		int32_t X;
		int32_t Y;
		uint32_t Button; // EMouseButtonKind
		uint32_t bMouseUp;
		int32_t ClickCount;
		uint32_t Modifiers;
	};

	struct FMouseWheelPayload
	{
		int32_t X;
		int32_t Y;
		int32_t DeltaX;
		int32_t DeltaY;
		uint32_t Modifiers;
	};

	struct FKeyEventPayload
	{
		uint32_t Kind; // EKeyEventKind
		int32_t WindowsKeyCode;
		int32_t NativeKeyCode;
		uint32_t Character;
		uint32_t Modifiers;
		uint32_t bIsSystemKey;
	};

	struct FFocusChangePayload
	{
		uint32_t bFocused;
	};

	struct FSetRenderConfigPayload
	{
		uint32_t bUseGpuSharedTexture;
		uint32_t AlphaThreshold;
		uint32_t TargetFrameRate;
		float ZoomFactor;
		uint32_t bMuteAudio;
		uint32_t bAllowContextMenu;
	};

	struct FSetZoomFactorPayload
	{
		float ZoomFactor;
	};

	struct FSetBoolFlagPayload
	{
		uint32_t bEnabled;
	};

	struct FJsonMessagePayloadHeader
	{
		uint32_t EventNameByteLength;
		uint32_t JsonByteLength;
		// Followed by UTF-8 EventName + UTF-8 JsonPayload
	};

	struct FHostReadyPayload
	{
		uint32_t bGpuBridgeAvailable;
		uint32_t HostPid;
		uint32_t AdapterLuidHigh;
		uint32_t AdapterLuidLow;
	};

	struct FViewHandlesUpdatedPayload
	{
		uint32_t SlotGeneration;
		uint32_t Width;
		uint32_t Height;
		uint32_t RenderMode; // ERenderMode
		uint64_t SlotHandles[2]; // Valid NT handles in UE process (duplicated by host) when RenderMode == GpuSharedD3D12NT
	};

	struct FLoadStateChangedPayload
	{
		uint32_t bIsLoading;
		uint32_t bCanGoBack;
		uint32_t bCanGoForward;
		int32_t HttpStatusCode;
	};

	struct FConsoleMessagePayloadHeader
	{
		int32_t Severity;
		int32_t LineNumber;
		uint32_t SourceByteLength;
		uint32_t MessageByteLength;
		// Followed by UTF-8 Source + UTF-8 Message
	};

	struct FImeRect
	{
		int32_t X;
		int32_t Y;
		int32_t Width;
		int32_t Height;
	};

	struct FImeSetCompositionPayloadHeader
	{
		uint32_t TextByteLength;
		uint32_t SelectionFrom;
		uint32_t SelectionTo;
		uint32_t Reserved;
		// Followed by UTF-8 composition text
	};

	struct FImeCommitTextPayloadHeader
	{
		uint32_t TextByteLength;
		uint32_t Reserved;
		// Followed by UTF-8 committed text
	};

	struct FImeFocusChangedPayload
	{
		uint32_t bIsEditable;
		FImeRect ElementBounds; // CSS/DIP coordinates of focused editable element for immediate candidate window placement
	};

	struct FImeCompositionRangeChangedHeader
	{
		uint32_t SelectionFrom;
		uint32_t SelectionTo;
		uint32_t RectCount;
		uint32_t Reserved;
		// Followed by RectCount * FImeRect
	};

	struct FImeTextSelectionChangedPayload
	{
		uint32_t SelectionFrom;
		uint32_t SelectionTo;
	};

	struct FSharedViewHeader
	{
		uint32_t Magic;
		uint32_t ProtocolVersion;

		volatile int32_t ActiveSlot;          // 0 or 1
		volatile int32_t ActiveAlphaSlot;     // 0 or 1
		volatile int64_t FrameSeq;            // Incremented after GPU/CPU frame publish
		volatile int64_t AlphaMaskSeq;        // Incremented after 1-bit Alpha mask update

		volatile uint32_t SlotGeneration;     // Incremented whenever buffers are recreated on resize
		volatile uint32_t RenderMode;         // ERenderMode
		volatile uint32_t Width;
		volatile uint32_t Height;

		volatile uint32_t AlphaThreshold;     // Written by UE (0..255)
		volatile uint32_t AlphaMaskWidth;
		volatile uint32_t AlphaMaskHeight;
		volatile uint32_t AlphaMaskStrideBytes;

		volatile uint64_t SlotSharedHandles[2];

		volatile int32_t CssHitState;         // ECssHitState
		volatile int32_t LastCssQueryX;
		volatile int32_t LastCssQueryY;
		volatile int32_t CurrentCursorShape;  // ECursorShape

		// Telemetry / Diagnostics
		volatile uint32_t HostMeasuredFpsX10;
		volatile uint32_t LastGpuCopyMicros;
		volatile uint32_t LastAlphaDownsampleMicros;
		volatile uint32_t TotalAcceleratedFrames;
		volatile uint32_t TotalSoftwareFrames;
		volatile uint32_t LastHostErrorCode;

		// Software fallback frame metadata (backing data stored in separate mapping Local\AWV_SwFb_<Session>_<View>_<Gen>)
		volatile uint32_t SoftwareBufferGeneration;
		volatile uint32_t SoftwareActiveSlot; // 0 or 1
	};
#pragma pack(pop)

	static_assert(sizeof(FSharedViewHeader) <= kHeaderSizeBytes, "FSharedViewHeader exceeds reserved 4096-byte header page");

	inline uint8_t* GetAlphaMaskSlotPtr(void* SharedViewBase, uint32_t SlotIndex)
	{
		uint8_t* Base = static_cast<uint8_t*>(SharedViewBase);
		return Base + kHeaderSizeBytes + (SlotIndex & 1u) * kAlphaMaskSlotBytes;
	}

	inline const uint8_t* GetAlphaMaskSlotPtr(const void* SharedViewBase, uint32_t SlotIndex)
	{
		const uint8_t* Base = static_cast<const uint8_t*>(SharedViewBase);
		return Base + kHeaderSizeBytes + (SlotIndex & 1u) * kAlphaMaskSlotBytes;
	}

	inline bool SampleAlphaMaskBit(const uint8_t* Bitmask, uint32_t MaskWidth, uint32_t MaskHeight, uint32_t StrideBytes, float NormalizedU, float NormalizedV)
	{
		if (!Bitmask || MaskWidth == 0 || MaskHeight == 0 || StrideBytes == 0)
		{
			return false;
		}
		if (NormalizedU < 0.0f || NormalizedU > 1.0f || NormalizedV < 0.0f || NormalizedV > 1.0f)
		{
			return false;
		}
		const uint32_t X = static_cast<uint32_t>(NormalizedU * static_cast<float>(MaskWidth));
		const uint32_t Y = static_cast<uint32_t>(NormalizedV * static_cast<float>(MaskHeight));
		const uint32_t ClampedX = (X >= MaskWidth) ? (MaskWidth - 1u) : X;
		const uint32_t ClampedY = (Y >= MaskHeight) ? (MaskHeight - 1u) : Y;
		const uint32_t ByteIndex = ClampedY * StrideBytes + (ClampedX >> 3u);
		const uint32_t BitMask = 1u << (ClampedX & 7u);
		return (Bitmask[ByteIndex] & BitMask) != 0;
	}
}
