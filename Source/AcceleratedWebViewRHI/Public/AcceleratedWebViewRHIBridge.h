// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "RHI.h"
#include "RHIResources.h"

struct FImportedSharedTextureSlot
{
	FTexture2DRHIRef TextureRHI;
	uint32 Width = 0;
	uint32 Height = 0;
	ERHIInterfaceType ImportedRHI = ERHIInterfaceType::Null;

	// Native owning handles released on RenderThread when slot is retired
	void* NativeD3DResource = nullptr;   // ID3D12Resource* or ID3D11Texture2D*
	uint64 NativeVkImage = 0;            // VkImage
	uint64 NativeVkDeviceMemory = 0;     // VkDeviceMemory

	bool IsValid() const { return TextureRHI.IsValid(); }
};

class ACCELERATEDWEBVIEWRHI_API FAcceleratedWebViewRHIBridge
{
public:
	/** Returns active UE RHI type name ("D3D12", "D3D11", "Vulkan", etc.). */
	static FString GetActiveRHIName();

	/** Returns the exact DXGI Adapter LUID used by UE's active RHI (supports D3D12, D3D11, Vulkan). */
	static uint64 GetActiveAdapterLuid();

	/** Returns whether the active RHI supports zero-copy import of D3D12 NT Shared Handles. */
	static bool SupportsSharedTextureImport();

	/**
	 * Imports a Win32 NT Shared Handle (created from D3D12_HEAP_FLAG_SHARED resource) into UE's active RHI
	 * (D3D12 OpenSharedHandle, D3D11 OpenSharedResource1, or Vulkan VK_KHR_external_memory_win32).
	 * Must be called on RenderThread.
	 * Note: Takes ownership of InSharedNtHandle and closes it via CloseHandle() after importing.
	 */
	static bool ImportSharedNtHandle_RenderThread(
		FRHICommandListImmediate& RHICmdList,
		uint64 InSharedNtHandle,
		uint32 Width,
		uint32 Height,
		FImportedSharedTextureSlot& OutSlot,
		FString& OutError);

	/** Releases RHI wrapper and underlying native D3D12/D3D11/Vulkan objects safely on RenderThread (waits for RHIThread & GPU idle before destroying native handles). */
	static void ReleaseImportedSlot_RenderThread(FRHICommandListImmediate& RHICmdList, FImportedSharedTextureSlot& InOutSlot);

	/** Releases an array of imported slots in a single RHI/GPU sync barrier (optimal for double-buffer resize/shutdown). */
	static void ReleaseImportedSlots_RenderThread(FRHICommandListImmediate& RHICmdList, TArrayView<FImportedSharedTextureSlot> InOutSlots);

	/** Closes an unimported NT Handle safely (e.g. if view was destroyed before RenderThread imported it). */
	static void CloseSharedNtHandle(uint64 InSharedNtHandle);
};
