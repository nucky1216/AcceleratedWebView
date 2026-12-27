// Out-of-process GPU Shared Texture & 1/8 Alpha Downsample Bridge for AcceleratedWebViewHost.exe.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

#include "AcceleratedWebViewIPCProtocol.h"

using Microsoft::WRL::ComPtr;

class FHostGpuDeviceContext
{
public:
	FHostGpuDeviceContext() = default;
	~FHostGpuDeviceContext();

	bool Initialize(uint64_t AdapterLuid);
	void Shutdown();

	bool IsValid() const { return bInitialized; }
	ID3D12Device* GetD3D12Device() const { return D3D12Device.Get(); }
	ID3D11Device* GetD3D11Device() const { return D3D11Device.Get(); }
	ID3D11Device1* GetD3D11Device1() const { return D3D11Device1.Get(); }
	ID3D11DeviceContext* GetD3D11Context() const { return D3D11Context.Get(); }
	ID3D11ComputeShader* GetAlphaDownsampleCS() const { return AlphaDownsampleCS.Get(); }
	ID3D11Buffer* GetAlphaParamsCB() const { return AlphaParamsCB.Get(); }
	const std::wstring& GetAdapterName() const { return AdapterName; }
	uint32_t GetLastErrorCode() const { return LastErrorCode; }

private:
	bool CompileAlphaDownsampleShader();

private:
	bool bInitialized = false;
	uint32_t LastErrorCode = 0;
	std::wstring AdapterName;

	ComPtr<IDXGIAdapter1> Adapter;
	ComPtr<ID3D12Device> D3D12Device;
	ComPtr<ID3D11Device> D3D11Device;
	ComPtr<ID3D11Device1> D3D11Device1;
	ComPtr<ID3D11DeviceContext> D3D11Context;
	ComPtr<ID3D11ComputeShader> AlphaDownsampleCS;
	ComPtr<ID3D11Buffer> AlphaParamsCB;
};

class FHostViewSurfaceBridge
{
public:
	FHostViewSurfaceBridge(FHostGpuDeviceContext& InGpuCtx, HANDLE InParentProcessHandle, const std::wstring& InSessionId, uint32_t InViewId);
	~FHostViewSurfaceBridge();

	bool InitializeSharedViewMemory(uint32_t InitialAlphaThreshold);
	void Shutdown();

	// Recreates double-buffered D3D12 shared textures and duplicates handles into ParentProcess.
	bool EnsureGpuBuffers(uint32_t Width, uint32_t Height, bool& bOutHandlesChanged);

	// Called from CefRenderHandler::OnAcceleratedPaint on CEF UI thread.
	// Copies full CEF shared texture into BackBuffer on GPU, dispatches 1/8 Alpha downsample,
	// flushes/waits copy completion, swaps ActiveSlot atomically, and non-blockingly reads previous staging Alpha mask.
	bool PublishAcceleratedFrame(HANDLE CefSharedHandle, uint32_t SourceWidth, uint32_t SourceHeight, bool& bOutHandlesChanged);

	// Fallback CPU OnPaint publisher (also updates 1/8 Alpha mask directly on CPU).
	bool PublishSoftwareFrame(const void* BgraPixels, uint32_t Width, uint32_t Height);

	// Non-blocking flush of any pending 1/8 Alpha staging readback (used for static pages / final resting frame).
	bool TryFlushPendingAlphaReadback();

	// Updates CSS pointer-events hit-test state & cursor shape into shared header.
	void UpdateCssHitState(AWVProtocol::ECssHitState State, int32_t QueryX, int32_t QueryY);
	void UpdateCursorShape(AWVProtocol::ECursorShape Shape);

	AWVProtocol::FSharedViewHeader* GetSharedHeader() const { return SharedHeader; }
	uint32_t GetSlotGeneration() const { return SlotGeneration; }
	uint32_t GetWidth() const { return BufferWidth; }
	uint32_t GetHeight() const { return BufferHeight; }
	uint64_t GetParentSharedHandle(int Slot) const { return ParentDuplicatedHandles[Slot & 1]; }
	AWVProtocol::ERenderMode GetCurrentRenderMode() const;

private:
	void ReleaseGpuBuffers();
	void ReleaseSoftwareBuffers();
	bool EnsureSoftwareBuffers(uint32_t Width, uint32_t Height);
	bool CreateAlphaDownsampleResources(uint32_t FullWidth, uint32_t FullHeight);
	void DispatchAlphaDownsampleAndReadback(ID3D11ShaderResourceView* SourceSrv, uint32_t FullWidth, uint32_t FullHeight);
	void UpdateFpsTelemetry(uint32_t GpuCopyMicros, uint32_t AlphaMicros, bool bAccelerated);

private:
	FHostGpuDeviceContext& GpuCtx;
	HANDLE ParentProcessHandle = nullptr;
	std::wstring SessionId;
	uint32_t ViewId = 0;

	HANDLE SharedViewMapHandle = nullptr;
	void* SharedViewBase = nullptr;
	AWVProtocol::FSharedViewHeader* SharedHeader = nullptr;

	// Double-buffered D3D12 shared textures (owned by host, opened in D3D11 for copy and duplicated to UE)
	uint32_t BufferWidth = 0;
	uint32_t BufferHeight = 0;
	uint32_t SlotGeneration = 0;
	ComPtr<ID3D12Resource> D3D12SharedBuffers[2];
	HANDLE LocalNtHandles[2] = { nullptr, nullptr };
	uint64_t ParentDuplicatedHandles[2] = { 0, 0 };
	ComPtr<ID3D11Texture2D> D3D11DestBuffers[2];
	ComPtr<ID3D11ShaderResourceView> D3D11DestSrvs[2];
	ComPtr<ID3D11Query> CopyDoneQuery;

	// 1/8 GPU Alpha downsample -> packed 1-bit uint32 structured buffer + double staging readback (100% D3D11.0 mandatory)
	uint32_t AlphaMaskWidth = 0;
	uint32_t AlphaMaskHeight = 0;
	uint32_t AlphaMaskStrideBytes = 0;
	uint32_t AlphaMaskWordStride = 0;
	ComPtr<ID3D11Buffer> AlphaMaskUavBuffer;
	ComPtr<ID3D11UnorderedAccessView> AlphaMaskUav;
	ComPtr<ID3D11Buffer> AlphaStagingBuffers[2];
	bool bStagingHasPendingData[2] = { false, false };
	uint32_t StagingWriteIdx = 0;

	// Software fallback shared memory (allocated on demand only when CPU path runs)
	HANDLE SoftwareFbMapHandle = nullptr;
	uint8_t* SoftwareFbBase = nullptr;
	uint32_t SoftwareFbWidth = 0;
	uint32_t SoftwareFbHeight = 0;
	uint32_t SoftwareFbGeneration = 0;

	// FPS telemetry
	LARGE_INTEGER PerfFreq = {};
	LARGE_INTEGER FpsWindowStart = {};
	uint32_t FramesInWindow = 0;
};
