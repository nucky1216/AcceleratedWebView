// Out-of-process GPU Shared Texture & 1/8 Alpha Downsample Bridge implementation.

#include "HostGpuBridge.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace
{
	struct FAlphaDownsampleCB
	{
		uint32_t SrcWidth;
		uint32_t SrcHeight;
		uint32_t MaskWidth;
		uint32_t MaskHeight;
		uint32_t WordStride;
		float ThresholdNorm;
		uint32_t Pad0;
		uint32_t Pad1;
	};

	// Lightweight HLSL compute shader (cs_5_0, 100% mandatory RWStructuredBuffer<uint>):
	// Each thread packs 32 horizontal 8x8 tiles directly into 1 uint32 word of the 1-bit Alpha bitmask!
	// Zero typed-UAV format quirks, 8x smaller GPU->CPU transfer (4K = 16 KB total), zero CPU bit-packing loop.
	static const char* kAlphaDownsampleHlsl = R"(
Texture2D<float4> SrcTex : register(t0);
RWStructuredBuffer<uint> DstBitmaskWords : register(u0);

cbuffer Params : register(b0)
{
    uint SrcWidth;
    uint SrcHeight;
    uint MaskWidth;
    uint MaskHeight;
    uint WordStride;
    float ThresholdNorm;
    uint Pad0;
    uint Pad1;
};

[numthreads(8, 8, 1)]
void CSMain(uint3 DTid : SV_DispatchThreadID)
{
    uint wordX = DTid.x;
    uint maskY = DTid.y;
    if (wordX >= WordStride || maskY >= MaskHeight)
        return;

    uint packedBits = 0u;
    uint baseY = maskY * 8u;

    for (uint bit = 0u; bit < 32u; ++bit)
    {
        uint maskX = wordX * 32u + bit;
        if (maskX >= MaskWidth)
            break;

        uint baseX = maskX * 8u;
        float maxAlpha = 0.0f;

        // 4 strided taps inside the 8x8 tile
        uint x0 = min(baseX + 1u, SrcWidth - 1u);
        uint x1 = min(baseX + 5u, SrcWidth - 1u);
        uint y0 = min(baseY + 1u, SrcHeight - 1u);
        uint y1 = min(baseY + 5u, SrcHeight - 1u);

        maxAlpha = max(maxAlpha, SrcTex.Load(int3(x0, y0, 0)).a);
        maxAlpha = max(maxAlpha, SrcTex.Load(int3(x1, y0, 0)).a);
        maxAlpha = max(maxAlpha, SrcTex.Load(int3(x0, y1, 0)).a);
        maxAlpha = max(maxAlpha, SrcTex.Load(int3(x1, y1, 0)).a);

        if (maxAlpha > ThresholdNorm)
        {
            packedBits |= (1u << bit);
        }
    }

    DstBitmaskWords[maskY * WordStride + wordX] = packedBits;
}
)";
}

FHostGpuDeviceContext::~FHostGpuDeviceContext()
{
	Shutdown();
}

bool FHostGpuDeviceContext::Initialize(uint64_t AdapterLuid)
{
	Shutdown();

	ComPtr<IDXGIFactory4> Factory;
	HRESULT Hr = CreateDXGIFactory1(IID_PPV_ARGS(&Factory));
	if (FAILED(Hr))
	{
		LastErrorCode = static_cast<uint32_t>(Hr);
		return false;
	}

	if (AdapterLuid != 0)
	{
		LUID TargetLuid;
		TargetLuid.HighPart = static_cast<LONG>(AdapterLuid >> 32);
		TargetLuid.LowPart = static_cast<DWORD>(AdapterLuid & 0xFFFFFFFFull);
		Hr = Factory->EnumAdapterByLuid(TargetLuid, IID_PPV_ARGS(&Adapter));
		if (FAILED(Hr))
		{
			Adapter.Reset();
		}
	}

	if (!Adapter)
	{
		Hr = Factory->EnumAdapters1(0, &Adapter);
		if (FAILED(Hr))
		{
			LastErrorCode = static_cast<uint32_t>(Hr);
			return false;
		}
	}

	DXGI_ADAPTER_DESC1 Desc = {};
	if (SUCCEEDED(Adapter->GetDesc1(&Desc)))
	{
		AdapterName = Desc.Description;
	}

	// Create D3D12 device on the exact UE adapter for creating D3D12_HEAP_FLAG_SHARED NT textures
	// (compatible with D3D12 OpenSharedHandle, D3D11 OpenSharedResource1, and Vulkan VK_KHR_external_memory_win32).
	Hr = D3D12CreateDevice(Adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&D3D12Device));
	if (FAILED(Hr))
	{
		LastErrorCode = static_cast<uint32_t>(Hr);
		Shutdown();
		return false;
	}

	// Create companion D3D11.1 device on the exact same adapter for opening CEF OnAcceleratedPaint shared textures
	// and copying them via CopyResource into our D3D12 shared double-buffers.
	const D3D_FEATURE_LEVEL FeatureLevels[] = {
		D3D_FEATURE_LEVEL_11_1,
		D3D_FEATURE_LEVEL_11_0
	};
	Hr = D3D11CreateDevice(
		Adapter.Get(),
		D3D_DRIVER_TYPE_UNKNOWN,
		nullptr,
		D3D11_CREATE_DEVICE_BGRA_SUPPORT,
		FeatureLevels,
		static_cast<UINT>(sizeof(FeatureLevels) / sizeof(FeatureLevels[0])),
		D3D11_SDK_VERSION,
		&D3D11Device,
		nullptr,
		&D3D11Context);
	if (FAILED(Hr))
	{
		LastErrorCode = static_cast<uint32_t>(Hr);
		Shutdown();
		return false;
	}

	Hr = D3D11Device.As(&D3D11Device1);
	if (FAILED(Hr))
	{
		LastErrorCode = static_cast<uint32_t>(Hr);
		Shutdown();
		return false;
	}

	CompileAlphaDownsampleShader();
	bInitialized = true;
	LastErrorCode = 0;
	return true;
}

void FHostGpuDeviceContext::Shutdown()
{
	AlphaParamsCB.Reset();
	AlphaDownsampleCS.Reset();
	D3D11Context.Reset();
	D3D11Device1.Reset();
	D3D11Device.Reset();
	D3D12Device.Reset();
	Adapter.Reset();
	bInitialized = false;
}

bool FHostGpuDeviceContext::CompileAlphaDownsampleShader()
{
	ComPtr<ID3DBlob> ShaderBlob;
	ComPtr<ID3DBlob> ErrorBlob;
	HRESULT Hr = D3DCompile(
		kAlphaDownsampleHlsl,
		std::strlen(kAlphaDownsampleHlsl),
		"AlphaDownsample.hlsl",
		nullptr,
		nullptr,
		"CSMain",
		"cs_5_0",
		D3DCOMPILE_OPTIMIZATION_LEVEL3,
		0,
		&ShaderBlob,
		&ErrorBlob);
	if (FAILED(Hr) || !ShaderBlob)
	{
		return false;
	}

	Hr = D3D11Device->CreateComputeShader(ShaderBlob->GetBufferPointer(), ShaderBlob->GetBufferSize(), nullptr, &AlphaDownsampleCS);
	if (FAILED(Hr))
	{
		return false;
	}

	D3D11_BUFFER_DESC CbDesc = {};
	CbDesc.ByteWidth = sizeof(FAlphaDownsampleCB);
	CbDesc.Usage = D3D11_USAGE_DYNAMIC;
	CbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	CbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	Hr = D3D11Device->CreateBuffer(&CbDesc, nullptr, &AlphaParamsCB);
	return SUCCEEDED(Hr);
}

// ---------------------------------------------------------------------------
// FHostViewSurfaceBridge
// ---------------------------------------------------------------------------

FHostViewSurfaceBridge::FHostViewSurfaceBridge(FHostGpuDeviceContext& InGpuCtx, HANDLE InParentProcessHandle, const std::wstring& InSessionId, uint32_t InViewId)
	: GpuCtx(InGpuCtx)
	, ParentProcessHandle(InParentProcessHandle)
	, SessionId(InSessionId)
	, ViewId(InViewId)
{
	QueryPerformanceFrequency(&PerfFreq);
	QueryPerformanceCounter(&FpsWindowStart);
}

FHostViewSurfaceBridge::~FHostViewSurfaceBridge()
{
	Shutdown();
}

bool FHostViewSurfaceBridge::InitializeSharedViewMemory(uint32_t InitialAlphaThreshold)
{
	if (SharedViewBase)
	{
		return true;
	}

	const std::wstring MapName = L"Local\\AWV_View_" + SessionId + L"_" + std::to_wstring(ViewId);
	SharedViewMapHandle = CreateFileMappingW(
		INVALID_HANDLE_VALUE,
		nullptr,
		PAGE_READWRITE,
		0,
		AWVProtocol::kSharedViewTotalBytes,
		MapName.c_str());
	if (!SharedViewMapHandle)
	{
		return false;
	}

	SharedViewBase = MapViewOfFile(SharedViewMapHandle, FILE_MAP_ALL_ACCESS, 0, 0, AWVProtocol::kSharedViewTotalBytes);
	if (!SharedViewBase)
	{
		CloseHandle(SharedViewMapHandle);
		SharedViewMapHandle = nullptr;
		return false;
	}

	std::memset(SharedViewBase, 0, AWVProtocol::kSharedViewTotalBytes);
	SharedHeader = static_cast<AWVProtocol::FSharedViewHeader*>(SharedViewBase);
	SharedHeader->Magic = AWVProtocol::kMagic;
	SharedHeader->ProtocolVersion = AWVProtocol::kProtocolVersion;
	SharedHeader->AlphaThreshold = InitialAlphaThreshold;
	SharedHeader->ActiveSlot = 0;
	SharedHeader->ActiveAlphaSlot = 0;
	SharedHeader->CssHitState = static_cast<int32_t>(AWVProtocol::ECssHitState::Unknown);
	SharedHeader->CurrentCursorShape = static_cast<int32_t>(AWVProtocol::ECursorShape::Default);
	return true;
}

void FHostViewSurfaceBridge::Shutdown()
{
	ReleaseGpuBuffers();
	ReleaseSoftwareBuffers();

	if (SharedViewBase)
	{
		UnmapViewOfFile(SharedViewBase);
		SharedViewBase = nullptr;
		SharedHeader = nullptr;
	}
	if (SharedViewMapHandle)
	{
		CloseHandle(SharedViewMapHandle);
		SharedViewMapHandle = nullptr;
	}
}

void FHostViewSurfaceBridge::ReleaseGpuBuffers()
{
	CopyDoneQuery.Reset();
	AlphaMaskUav.Reset();
	AlphaMaskUavBuffer.Reset();
	for (int i = 0; i < 2; ++i)
	{
		AlphaStagingBuffers[i].Reset();
		bStagingHasPendingData[i] = false;
		D3D11DestSrvs[i].Reset();
		D3D11DestBuffers[i].Reset();
		D3D12SharedBuffers[i].Reset();
		if (LocalNtHandles[i])
		{
			CloseHandle(LocalNtHandles[i]);
			LocalNtHandles[i] = nullptr;
		}
		ParentDuplicatedHandles[i] = 0;
	}
	BufferWidth = 0;
	BufferHeight = 0;
}

void FHostViewSurfaceBridge::ReleaseSoftwareBuffers()
{
	if (SoftwareFbBase)
	{
		UnmapViewOfFile(SoftwareFbBase);
		SoftwareFbBase = nullptr;
	}
	if (SoftwareFbMapHandle)
	{
		CloseHandle(SoftwareFbMapHandle);
		SoftwareFbMapHandle = nullptr;
	}
	SoftwareFbWidth = 0;
	SoftwareFbHeight = 0;
}

bool FHostViewSurfaceBridge::EnsureGpuBuffers(uint32_t Width, uint32_t Height, bool& bOutHandlesChanged)
{
	bOutHandlesChanged = false;
	if (!GpuCtx.IsValid() || Width == 0 || Height == 0)
	{
		return false;
	}

	if (BufferWidth == Width && BufferHeight == Height && D3D11DestBuffers[0] && D3D11DestBuffers[1])
	{
		return true;
	}

	ReleaseGpuBuffers();

	ID3D12Device* Dev12 = GpuCtx.GetD3D12Device();
	ID3D11Device1* Dev11 = GpuCtx.GetD3D11Device1();

	D3D12_HEAP_PROPERTIES HeapProps = {};
	HeapProps.Type = D3D12_HEAP_TYPE_DEFAULT;
	HeapProps.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
	HeapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
	HeapProps.CreationNodeMask = 1;
	HeapProps.VisibleNodeMask = 1;

	D3D12_RESOURCE_DESC ResDesc = {};
	ResDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	ResDesc.Alignment = 0;
	ResDesc.Width = Width;
	ResDesc.Height = Height;
	ResDesc.DepthOrArraySize = 1;
	ResDesc.MipLevels = 1;
	ResDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	ResDesc.SampleDesc.Count = 1;
	ResDesc.SampleDesc.Quality = 0;
	ResDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	// ALLOW_RENDER_TARGET + ALLOW_SIMULTANEOUS_ACCESS is required so D3D11, D3D12, and Vulkan can all open & sample safely.
	ResDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;

	for (int i = 0; i < 2; ++i)
	{
		HRESULT Hr = Dev12->CreateCommittedResource(
			&HeapProps,
			D3D12_HEAP_FLAG_SHARED,
			&ResDesc,
			D3D12_RESOURCE_STATE_COMMON,
			nullptr,
			IID_PPV_ARGS(&D3D12SharedBuffers[i]));
		if (FAILED(Hr))
		{
			if (SharedHeader)
			{
				SharedHeader->LastHostErrorCode = static_cast<uint32_t>(Hr);
			}
			ReleaseGpuBuffers();
			return false;
		}

		Hr = Dev12->CreateSharedHandle(D3D12SharedBuffers[i].Get(), nullptr, GENERIC_ALL, nullptr, &LocalNtHandles[i]);
		if (FAILED(Hr) || !LocalNtHandles[i])
		{
			if (SharedHeader)
			{
				SharedHeader->LastHostErrorCode = static_cast<uint32_t>(Hr);
			}
			ReleaseGpuBuffers();
			return false;
		}

		// Open our own D3D12 shared resource inside our companion D3D11.1 device for fast VRAM CopyResource.
		Hr = Dev11->OpenSharedResource1(LocalNtHandles[i], IID_PPV_ARGS(&D3D11DestBuffers[i]));
		if (FAILED(Hr) || !D3D11DestBuffers[i])
		{
			if (SharedHeader)
			{
				SharedHeader->LastHostErrorCode = static_cast<uint32_t>(Hr);
			}
			ReleaseGpuBuffers();
			return false;
		}

		// Create SRV for 1/8 Alpha downsample compute shader.
		D3D11_SHADER_RESOURCE_VIEW_DESC SrvDesc = {};
		SrvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		SrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		SrvDesc.Texture2D.MostDetailedMip = 0;
		SrvDesc.Texture2D.MipLevels = 1;
		Dev11->CreateShaderResourceView(D3D11DestBuffers[i].Get(), &SrvDesc, &D3D11DestSrvs[i]);

		// Duplicate NT handle directly into UE parent process so UE can open it immediately with zero extra privileges.
		HANDLE DupHandle = nullptr;
		if (ParentProcessHandle)
		{
			if (!DuplicateHandle(
				GetCurrentProcess(),
				LocalNtHandles[i],
				ParentProcessHandle,
				&DupHandle,
				0,
				FALSE,
				DUPLICATE_SAME_ACCESS))
			{
				if (SharedHeader)
				{
					SharedHeader->LastHostErrorCode = GetLastError();
				}
				ReleaseGpuBuffers();
				return false;
			}
		}
		ParentDuplicatedHandles[i] = reinterpret_cast<uint64_t>(DupHandle);
	}

	D3D11_QUERY_DESC QueryDesc = {};
	QueryDesc.Query = D3D11_QUERY_EVENT;
	Dev11->CreateQuery(&QueryDesc, &CopyDoneQuery);

	CreateAlphaDownsampleResources(Width, Height);

	BufferWidth = Width;
	BufferHeight = Height;
	++SlotGeneration;

	if (SharedHeader)
	{
		SharedHeader->Width = Width;
		SharedHeader->Height = Height;
		SharedHeader->SlotSharedHandles[0] = ParentDuplicatedHandles[0];
		SharedHeader->SlotSharedHandles[1] = ParentDuplicatedHandles[1];
		SharedHeader->RenderMode = static_cast<uint32_t>(AWVProtocol::ERenderMode::GpuSharedD3D12NT);
		InterlockedExchange(reinterpret_cast<volatile LONG*>(&SharedHeader->SlotGeneration), static_cast<LONG>(SlotGeneration));
	}

	bOutHandlesChanged = true;
	return true;
}

bool FHostViewSurfaceBridge::CreateAlphaDownsampleResources(uint32_t FullWidth, uint32_t FullHeight)
{
	AlphaMaskUav.Reset();
	AlphaMaskUavBuffer.Reset();
	AlphaStagingBuffers[0].Reset();
	AlphaStagingBuffers[1].Reset();
	bStagingHasPendingData[0] = false;
	bStagingHasPendingData[1] = false;
	StagingWriteIdx = 0;

	const uint32_t Div = AWVProtocol::kAlphaDownsampleDivisor;
	AlphaMaskWidth = std::max(1u, (FullWidth + Div - 1u) / Div);
	AlphaMaskHeight = std::max(1u, (FullHeight + Div - 1u) / Div);
	AlphaMaskWordStride = (AlphaMaskWidth + 31u) / 32u;
	AlphaMaskStrideBytes = AlphaMaskWordStride * 4u;

	while (AlphaMaskStrideBytes * AlphaMaskHeight > AWVProtocol::kAlphaMaskSlotBytes && AlphaMaskWidth > 1 && AlphaMaskHeight > 1)
	{
		AlphaMaskWidth = std::max(1u, AlphaMaskWidth / 2u);
		AlphaMaskHeight = std::max(1u, AlphaMaskHeight / 2u);
		AlphaMaskWordStride = (AlphaMaskWidth + 31u) / 32u;
		AlphaMaskStrideBytes = AlphaMaskWordStride * 4u;
	}

	if (SharedHeader)
	{
		SharedHeader->AlphaMaskWidth = AlphaMaskWidth;
		SharedHeader->AlphaMaskHeight = AlphaMaskHeight;
		SharedHeader->AlphaMaskStrideBytes = AlphaMaskStrideBytes;
	}

	ID3D11Device* Dev11 = GpuCtx.GetD3D11Device();
	if (!Dev11 || !GpuCtx.GetAlphaDownsampleCS())
	{
		if (SharedHeader) SharedHeader->LastHostErrorCode = 0xE0010001u;
		return false;
	}

	const uint32_t TotalWords = std::max(1u, AlphaMaskWordStride * AlphaMaskHeight);
	D3D11_BUFFER_DESC UavBufDesc = {};
	UavBufDesc.ByteWidth = TotalWords * sizeof(uint32_t);
	UavBufDesc.Usage = D3D11_USAGE_DEFAULT;
	UavBufDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	UavBufDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	UavBufDesc.StructureByteStride = sizeof(uint32_t);

	HRESULT Hr = Dev11->CreateBuffer(&UavBufDesc, nullptr, &AlphaMaskUavBuffer);
	if (FAILED(Hr))
	{
		if (SharedHeader) SharedHeader->LastHostErrorCode = static_cast<uint32_t>(Hr);
		return false;
	}

	D3D11_UNORDERED_ACCESS_VIEW_DESC UavDesc = {};
	UavDesc.Format = DXGI_FORMAT_UNKNOWN;
	UavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	UavDesc.Buffer.FirstElement = 0;
	UavDesc.Buffer.NumElements = TotalWords;
	Hr = Dev11->CreateUnorderedAccessView(AlphaMaskUavBuffer.Get(), &UavDesc, &AlphaMaskUav);
	if (FAILED(Hr))
	{
		if (SharedHeader) SharedHeader->LastHostErrorCode = static_cast<uint32_t>(Hr);
		return false;
	}

	D3D11_BUFFER_DESC StagingDesc = {};
	StagingDesc.ByteWidth = TotalWords * sizeof(uint32_t);
	StagingDesc.Usage = D3D11_USAGE_STAGING;
	StagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	for (int i = 0; i < 2; ++i)
	{
		Hr = Dev11->CreateBuffer(&StagingDesc, nullptr, &AlphaStagingBuffers[i]);
		if (FAILED(Hr))
		{
			if (SharedHeader) SharedHeader->LastHostErrorCode = static_cast<uint32_t>(Hr);
			return false;
		}
	}
	return true;
}

bool FHostViewSurfaceBridge::PublishAcceleratedFrame(HANDLE CefSharedHandle, uint32_t SourceWidth, uint32_t SourceHeight, bool& bOutHandlesChanged)
{
	bOutHandlesChanged = false;
	if (!CefSharedHandle || !GpuCtx.IsValid() || !SharedHeader)
	{
		return false;
	}

	LARGE_INTEGER StartTick = {};
	QueryPerformanceCounter(&StartTick);

	ID3D11Device1* Dev11 = GpuCtx.GetD3D11Device1();
	ID3D11DeviceContext* Ctx11 = GpuCtx.GetD3D11Context();

	ComPtr<ID3D11Texture2D> SourceTex;
	HRESULT Hr = Dev11->OpenSharedResource1(CefSharedHandle, IID_PPV_ARGS(&SourceTex));
	if (FAILED(Hr))
	{
		Hr = Dev11->OpenSharedResource(CefSharedHandle, IID_PPV_ARGS(&SourceTex));
		if (FAILED(Hr))
		{
			SharedHeader->LastHostErrorCode = static_cast<uint32_t>(Hr);
			return false;
		}
	}

	D3D11_TEXTURE2D_DESC SrcDesc = {};
	SourceTex->GetDesc(&SrcDesc);
	const uint32_t ActualWidth = SrcDesc.Width > 0 ? SrcDesc.Width : SourceWidth;
	const uint32_t ActualHeight = SrcDesc.Height > 0 ? SrcDesc.Height : SourceHeight;
	if (!EnsureGpuBuffers(ActualWidth, ActualHeight, bOutHandlesChanged))
	{
		return false;
	}

	// Write into back buffer (never overwrite the slot currently being sampled by UE!)
	const uint32_t CurrentActiveSlot = static_cast<uint32_t>(SharedHeader->ActiveSlot) & 1u;
	const uint32_t WriteSlot = CurrentActiveSlot ^ 1u;

	// Full-frame GPU VRAM-to-VRAM copy: ~0.03ms @ 1080p, ~0.1ms @ 4K, eliminates double-buffer dirty-rect flicker.
	Ctx11->CopyResource(D3D11DestBuffers[WriteSlot].Get(), SourceTex.Get());

	// Issue event query right after CopyResource (before alpha downsample) so UE can present asap once copy lands.
	if (CopyDoneQuery)
	{
		Ctx11->End(CopyDoneQuery.Get());
	}
	Ctx11->Flush();

	// Wait for VRAM copy completion inside isolated Host process (UE GameThread/RenderThread NEVER waits!).
	// Required by CEF OnAcceleratedPaint contract because Chromium recycles SourceTex immediately upon return.
	if (CopyDoneQuery)
	{
		BOOL bDone = FALSE;
		for (int Spin = 0; Spin < 50000; ++Spin)
		{
			Hr = Ctx11->GetData(CopyDoneQuery.Get(), &bDone, sizeof(bDone), 0);
			if (Hr == S_OK && bDone)
			{
				break;
			}
			if (FAILED(Hr))
			{
				break;
			}
			if (!SwitchToThread())
			{
				Sleep(0);
			}
		}
	}

	LARGE_INTEGER CopyEndTick = {};
	QueryPerformanceCounter(&CopyEndTick);
	const uint32_t GpuCopyMicros = static_cast<uint32_t>(((CopyEndTick.QuadPart - StartTick.QuadPart) * 1000000ll) / PerfFreq.QuadPart);

	// Atomically flip active slot for UE!
	SharedHeader->RenderMode = static_cast<uint32_t>(AWVProtocol::ERenderMode::GpuSharedD3D12NT);
	InterlockedExchange(reinterpret_cast<volatile LONG*>(&SharedHeader->ActiveSlot), static_cast<LONG>(WriteSlot));
	InterlockedIncrement64(&SharedHeader->FrameSeq);
	InterlockedIncrement(reinterpret_cast<volatile LONG*>(&SharedHeader->TotalAcceleratedFrames));

	// Non-blocking 1/8 GPU alpha downsample & 1-frame-delayed staging readback
	LARGE_INTEGER AlphaStartTick = {};
	QueryPerformanceCounter(&AlphaStartTick);
	ID3D11ShaderResourceView* SrvForAlpha = D3D11DestSrvs[WriteSlot].Get();
	ComPtr<ID3D11ShaderResourceView> TransientSourceSrv;
	if (!SrvForAlpha && SourceTex)
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC SrcSrvDesc = {};
		SrcSrvDesc.Format = SrcDesc.Format;
		SrcSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		SrcSrvDesc.Texture2D.MostDetailedMip = 0;
		SrcSrvDesc.Texture2D.MipLevels = 1;
		if (SUCCEEDED(Dev11->CreateShaderResourceView(SourceTex.Get(), &SrcSrvDesc, &TransientSourceSrv)))
		{
			SrvForAlpha = TransientSourceSrv.Get();
		}
	}
	if (SrvForAlpha)
	{
		DispatchAlphaDownsampleAndReadback(SrvForAlpha, ActualWidth, ActualHeight);
	}
	else
	{
		SharedHeader->LastHostErrorCode = 0xE0020001u;
	}
	LARGE_INTEGER AlphaEndTick = {};
	QueryPerformanceCounter(&AlphaEndTick);
	const uint32_t AlphaMicros = static_cast<uint32_t>(((AlphaEndTick.QuadPart - AlphaStartTick.QuadPart) * 1000000ll) / PerfFreq.QuadPart);

	UpdateFpsTelemetry(GpuCopyMicros, AlphaMicros, true);
	return true;
}

void FHostViewSurfaceBridge::DispatchAlphaDownsampleAndReadback(ID3D11ShaderResourceView* SourceSrv, uint32_t FullWidth, uint32_t FullHeight)
{
	ID3D11DeviceContext* Ctx11 = GpuCtx.GetD3D11Context();
	ID3D11ComputeShader* Cs = GpuCtx.GetAlphaDownsampleCS();
	ID3D11Buffer* ParamsCb = GpuCtx.GetAlphaParamsCB();
	if (!Ctx11 || !Cs || !ParamsCb || !AlphaMaskUav || !AlphaMaskUavBuffer || !AlphaStagingBuffers[0] || !AlphaStagingBuffers[1])
	{
		return;
	}

	// 1. Update constant buffer with live UE AlphaThreshold
	D3D11_MAPPED_SUBRESOURCE MappedCb = {};
	if (SUCCEEDED(Ctx11->Map(ParamsCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &MappedCb)))
	{
		FAlphaDownsampleCB* Cb = static_cast<FAlphaDownsampleCB*>(MappedCb.pData);
		Cb->SrcWidth = FullWidth;
		Cb->SrcHeight = FullHeight;
		Cb->MaskWidth = AlphaMaskWidth;
		Cb->MaskHeight = AlphaMaskHeight;
		Cb->WordStride = AlphaMaskWordStride;
		Cb->ThresholdNorm = static_cast<float>(std::min<uint32_t>(255u, static_cast<uint32_t>(SharedHeader->AlphaThreshold))) / 255.0f;
		Cb->Pad0 = 0;
		Cb->Pad1 = 0;
		Ctx11->Unmap(ParamsCb, 0);
	}

	// 2. Dispatch 1/8 bit-packed compute shader (at 4K: 15x270 words -> 2x34 groups -> ~10us on GPU!)
	ID3D11ShaderResourceView* Srvs[] = { SourceSrv };
	ID3D11UnorderedAccessView* Uavs[] = { AlphaMaskUav.Get() };
	ID3D11Buffer* Cbs[] = { ParamsCb };
	Ctx11->CSSetShader(Cs, nullptr, 0);
	Ctx11->CSSetConstantBuffers(0, 1, Cbs);
	Ctx11->CSSetShaderResources(0, 1, Srvs);
	Ctx11->CSSetUnorderedAccessViews(0, 1, Uavs, nullptr);
	Ctx11->Dispatch((AlphaMaskWordStride + 7u) / 8u, (AlphaMaskHeight + 7u) / 8u, 1u);

	ID3D11ShaderResourceView* NullSrvs[] = { nullptr };
	ID3D11UnorderedAccessView* NullUavs[] = { nullptr };
	Ctx11->CSSetShaderResources(0, 1, NullSrvs);
	Ctx11->CSSetUnorderedAccessViews(0, 1, NullUavs, nullptr);

	// 3. Copy 1-bit bitmask buffer (<=16 KB at 4K) into current staging buffer
	const uint32_t CurrWrite = StagingWriteIdx & 1u;
	const uint32_t PrevRead = CurrWrite ^ 1u;
	Ctx11->CopyResource(AlphaStagingBuffers[CurrWrite].Get(), AlphaMaskUavBuffer.Get());
	Ctx11->Flush();
	bStagingHasPendingData[CurrWrite] = true;
	StagingWriteIdx = PrevRead;

	// 4. Non-blocking readback of previous frame's staging buffer (zero GPU stall!)
	TryFlushPendingAlphaReadback();
}

bool FHostViewSurfaceBridge::TryFlushPendingAlphaReadback()
{
	ID3D11DeviceContext* Ctx11 = GpuCtx.GetD3D11Context();
	if (!Ctx11 || !SharedHeader || !SharedViewBase)
	{
		return false;
	}

	const uint32_t OlderSlot = StagingWriteIdx & 1u;
	const uint32_t NewerSlot = OlderSlot ^ 1u;
	const uint32_t CandidateSlots[2] = { OlderSlot, NewerSlot };

	for (uint32_t Slot : CandidateSlots)
	{
		if (!bStagingHasPendingData[Slot] || !AlphaStagingBuffers[Slot])
		{
			continue;
		}

		D3D11_MAPPED_SUBRESOURCE MappedAlpha = {};
		const HRESULT MapHr = Ctx11->Map(AlphaStagingBuffers[Slot].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &MappedAlpha);
		if (SUCCEEDED(MapHr) && MappedAlpha.pData)
		{
			const uint32_t AlphaWriteSlot = (static_cast<uint32_t>(SharedHeader->ActiveAlphaSlot) & 1u) ^ 1u;
			uint8_t* OutBits = AWVProtocol::GetAlphaMaskSlotPtr(SharedViewBase, AlphaWriteSlot);
			const uint32_t TotalMaskBytes = std::min<uint32_t>(AWVProtocol::kAlphaMaskSlotBytes, AlphaMaskStrideBytes * AlphaMaskHeight);
			std::memcpy(OutBits, MappedAlpha.pData, TotalMaskBytes);

			Ctx11->Unmap(AlphaStagingBuffers[Slot].Get(), 0);
			bStagingHasPendingData[Slot] = false;

			InterlockedExchange(reinterpret_cast<volatile LONG*>(&SharedHeader->ActiveAlphaSlot), static_cast<LONG>(AlphaWriteSlot));
			InterlockedIncrement64(&SharedHeader->AlphaMaskSeq);
			return true;
		}
	}
	return false;
}

bool FHostViewSurfaceBridge::EnsureSoftwareBuffers(uint32_t Width, uint32_t Height)
{
	if (SoftwareFbBase && SoftwareFbWidth == Width && SoftwareFbHeight == Height)
	{
		return true;
	}

	ReleaseSoftwareBuffers();

	const uint64_t SingleFrameBytes = static_cast<uint64_t>(Width) * static_cast<uint64_t>(Height) * 4ull;
	const uint64_t TotalBytes = SingleFrameBytes * 2ull;
	if (TotalBytes == 0 || TotalBytes > 256ull * 1024ull * 1024ull)
	{
		return false;
	}

	++SoftwareFbGeneration;
	const std::wstring MapName = L"Local\\AWV_SwFb_" + SessionId + L"_" + std::to_wstring(ViewId) + L"_" + std::to_wstring(SoftwareFbGeneration);
	SoftwareFbMapHandle = CreateFileMappingW(
		INVALID_HANDLE_VALUE,
		nullptr,
		PAGE_READWRITE,
		static_cast<DWORD>(TotalBytes >> 32),
		static_cast<DWORD>(TotalBytes & 0xFFFFFFFFull),
		MapName.c_str());
	if (!SoftwareFbMapHandle)
	{
		return false;
	}

	SoftwareFbBase = static_cast<uint8_t*>(MapViewOfFile(SoftwareFbMapHandle, FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(TotalBytes)));
	if (!SoftwareFbBase)
	{
		CloseHandle(SoftwareFbMapHandle);
		SoftwareFbMapHandle = nullptr;
		return false;
	}

	SoftwareFbWidth = Width;
	SoftwareFbHeight = Height;

	// Setup alpha mask dimensions for CPU fallback as well
	const uint32_t Div = AWVProtocol::kAlphaDownsampleDivisor;
	AlphaMaskWidth = std::max(1u, (Width + Div - 1u) / Div);
	AlphaMaskHeight = std::max(1u, (Height + Div - 1u) / Div);
	AlphaMaskStrideBytes = (AlphaMaskWidth + 7u) / 8u;
	while (AlphaMaskStrideBytes * AlphaMaskHeight > AWVProtocol::kAlphaMaskSlotBytes && AlphaMaskWidth > 1 && AlphaMaskHeight > 1)
	{
		AlphaMaskWidth = std::max(1u, AlphaMaskWidth / 2u);
		AlphaMaskHeight = std::max(1u, AlphaMaskHeight / 2u);
		AlphaMaskStrideBytes = (AlphaMaskWidth + 7u) / 8u;
	}

	if (SharedHeader)
	{
		SharedHeader->Width = Width;
		SharedHeader->Height = Height;
		SharedHeader->AlphaMaskWidth = AlphaMaskWidth;
		SharedHeader->AlphaMaskHeight = AlphaMaskHeight;
		SharedHeader->AlphaMaskStrideBytes = AlphaMaskStrideBytes;
		InterlockedExchange(reinterpret_cast<volatile LONG*>(&SharedHeader->SoftwareBufferGeneration), static_cast<LONG>(SoftwareFbGeneration));
	}
	return true;
}

bool FHostViewSurfaceBridge::PublishSoftwareFrame(const void* BgraPixels, uint32_t Width, uint32_t Height)
{
	if (!BgraPixels || Width == 0 || Height == 0 || !SharedHeader)
	{
		return false;
	}

	LARGE_INTEGER StartTick = {};
	QueryPerformanceCounter(&StartTick);

	if (!EnsureSoftwareBuffers(Width, Height))
	{
		return false;
	}

	const uint32_t SingleFrameBytes = Width * Height * 4u;
	const uint32_t WriteSlot = (static_cast<uint32_t>(SharedHeader->SoftwareActiveSlot) & 1u) ^ 1u;
	std::memcpy(SoftwareFbBase + static_cast<size_t>(WriteSlot) * SingleFrameBytes, BgraPixels, SingleFrameBytes);

	// Downsample alpha mask directly from CPU pixels (strided 4-point max inside 8x8 tile)
	const uint32_t AlphaWriteSlot = (static_cast<uint32_t>(SharedHeader->ActiveAlphaSlot) & 1u) ^ 1u;
	uint8_t* OutBits = AWVProtocol::GetAlphaMaskSlotPtr(SharedViewBase, AlphaWriteSlot);
	std::memset(OutBits, 0, AlphaMaskStrideBytes * AlphaMaskHeight);

	const uint8_t Threshold = static_cast<uint8_t>(std::min<uint32_t>(255u, static_cast<uint32_t>(SharedHeader->AlphaThreshold)));
	const uint8_t* Src = static_cast<const uint8_t*>(BgraPixels);
	const uint32_t StepX = std::max(1u, Width / AlphaMaskWidth);
	const uint32_t StepY = std::max(1u, Height / AlphaMaskHeight);

	for (uint32_t MY = 0; MY < AlphaMaskHeight; ++MY)
	{
		const uint32_t BaseY = std::min(Height - 1u, MY * StepY);
		uint8_t* DstRow = OutBits + MY * AlphaMaskStrideBytes;
		for (uint32_t MX = 0; MX < AlphaMaskWidth; ++MX)
		{
			const uint32_t BaseX = std::min(Width - 1u, MX * StepX);
			// Sample center & corner of block to catch thin lines cheaply
			const uint32_t MidX = std::min(Width - 1u, BaseX + StepX / 2u);
			const uint32_t MidY = std::min(Height - 1u, BaseY + StepY / 2u);
			const uint8_t A0 = Src[(BaseY * Width + BaseX) * 4u + 3u];
			const uint8_t A1 = Src[(MidY * Width + MidX) * 4u + 3u];
			if (A0 > Threshold || A1 > Threshold)
			{
				DstRow[MX >> 3u] |= static_cast<uint8_t>(1u << (MX & 7u));
			}
		}
	}

	LARGE_INTEGER EndTick = {};
	QueryPerformanceCounter(&EndTick);
	const uint32_t CopyMicros = static_cast<uint32_t>(((EndTick.QuadPart - StartTick.QuadPart) * 1000000ll) / PerfFreq.QuadPart);

	SharedHeader->RenderMode = static_cast<uint32_t>(AWVProtocol::ERenderMode::CpuSharedMemory);
	InterlockedExchange(reinterpret_cast<volatile LONG*>(&SharedHeader->SoftwareActiveSlot), static_cast<LONG>(WriteSlot));
	InterlockedExchange(reinterpret_cast<volatile LONG*>(&SharedHeader->ActiveAlphaSlot), static_cast<LONG>(AlphaWriteSlot));
	InterlockedIncrement64(&SharedHeader->AlphaMaskSeq);
	InterlockedIncrement64(&SharedHeader->FrameSeq);
	InterlockedIncrement(reinterpret_cast<volatile LONG*>(&SharedHeader->TotalSoftwareFrames));

	UpdateFpsTelemetry(CopyMicros, 0, false);
	return true;
}

void FHostViewSurfaceBridge::UpdateCssHitState(AWVProtocol::ECssHitState State, int32_t QueryX, int32_t QueryY)
{
	if (!SharedHeader)
	{
		return;
	}
	SharedHeader->LastCssQueryX = QueryX;
	SharedHeader->LastCssQueryY = QueryY;
	InterlockedExchange(reinterpret_cast<volatile LONG*>(&SharedHeader->CssHitState), static_cast<LONG>(State));
}

void FHostViewSurfaceBridge::UpdateCursorShape(AWVProtocol::ECursorShape Shape)
{
	if (!SharedHeader)
	{
		return;
	}
	InterlockedExchange(reinterpret_cast<volatile LONG*>(&SharedHeader->CurrentCursorShape), static_cast<LONG>(Shape));
}

AWVProtocol::ERenderMode FHostViewSurfaceBridge::GetCurrentRenderMode() const
{
	if (!SharedHeader)
	{
		return AWVProtocol::ERenderMode::None;
	}
	return static_cast<AWVProtocol::ERenderMode>(SharedHeader->RenderMode);
}

void FHostViewSurfaceBridge::UpdateFpsTelemetry(uint32_t GpuCopyMicros, uint32_t AlphaMicros, bool /*bAccelerated*/)
{
	if (!SharedHeader)
	{
		return;
	}
	SharedHeader->LastGpuCopyMicros = GpuCopyMicros;
	SharedHeader->LastAlphaDownsampleMicros = AlphaMicros;

	++FramesInWindow;
	LARGE_INTEGER Now = {};
	QueryPerformanceCounter(&Now);
	const double ElapsedSec = static_cast<double>(Now.QuadPart - FpsWindowStart.QuadPart) / static_cast<double>(PerfFreq.QuadPart);
	if (ElapsedSec >= 0.5)
	{
		const uint32_t FpsX10 = static_cast<uint32_t>((static_cast<double>(FramesInWindow) / ElapsedSec) * 10.0);
		SharedHeader->HostMeasuredFpsX10 = FpsX10;
		FramesInWindow = 0;
		FpsWindowStart = Now;
	}
}
