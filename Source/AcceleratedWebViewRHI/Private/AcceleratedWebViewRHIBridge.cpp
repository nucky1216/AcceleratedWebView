// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewRHIBridge.h"
#include "AcceleratedWebViewRHIModule.h"

#include "RenderingThread.h"
#include "RHICommandList.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#if PLATFORM_WINDOWS
#include "ID3D11DynamicRHI.h"
#include "ID3D12DynamicRHI.h"
#include "IVulkanDynamicRHI.h"

#include "Windows/AllowWindowsPlatformTypes.h"
#include <d3d11_1.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>
#include "Windows/HideWindowsPlatformTypes.h"
#endif

namespace
{
#if PLATFORM_WINDOWS
	struct FVkExternalMemoryProcs
	{
		bool bLoaded = false;
		HMODULE VulkanDll = nullptr;
		PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
		PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties = nullptr;
		PFN_vkCreateImage vkCreateImage = nullptr;
		PFN_vkDestroyImage vkDestroyImage = nullptr;
		PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements = nullptr;
		PFN_vkAllocateMemory vkAllocateMemory = nullptr;
		PFN_vkFreeMemory vkFreeMemory = nullptr;
		PFN_vkBindImageMemory vkBindImageMemory = nullptr;
		PFN_vkGetMemoryWin32HandlePropertiesKHR vkGetMemoryWin32HandlePropertiesKHR = nullptr;

		bool EnsureLoaded(IVulkanDynamicRHI* VkRHI)
		{
			if (bLoaded)
			{
				return vkCreateImage && vkAllocateMemory && vkBindImageMemory && vkGetMemoryWin32HandlePropertiesKHR && vkGetPhysicalDeviceMemoryProperties;
			}
			bLoaded = true;
			if (!VkRHI)
			{
				return false;
			}

			VulkanDll = ::GetModuleHandleA("vulkan-1.dll");
			if (!VulkanDll)
			{
				VulkanDll = ::LoadLibraryA("vulkan-1.dll");
			}
			if (!VulkanDll)
			{
				return false;
			}

			vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(::GetProcAddress(VulkanDll, "vkGetInstanceProcAddr")));
			if (vkGetInstanceProcAddr)
			{
				VkInstance Instance = VkRHI->RHIGetVkInstance();
				vkGetPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(vkGetInstanceProcAddr(Instance, "vkGetPhysicalDeviceMemoryProperties"));
			}

			vkCreateImage = reinterpret_cast<PFN_vkCreateImage>(VkRHI->RHIGetVkDeviceProcAddr("vkCreateImage"));
			vkDestroyImage = reinterpret_cast<PFN_vkDestroyImage>(VkRHI->RHIGetVkDeviceProcAddr("vkDestroyImage"));
			vkGetImageMemoryRequirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(VkRHI->RHIGetVkDeviceProcAddr("vkGetImageMemoryRequirements"));
			vkAllocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(VkRHI->RHIGetVkDeviceProcAddr("vkAllocateMemory"));
			vkFreeMemory = reinterpret_cast<PFN_vkFreeMemory>(VkRHI->RHIGetVkDeviceProcAddr("vkFreeMemory"));
			vkBindImageMemory = reinterpret_cast<PFN_vkBindImageMemory>(VkRHI->RHIGetVkDeviceProcAddr("vkBindImageMemory"));
			vkGetMemoryWin32HandlePropertiesKHR = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(VkRHI->RHIGetVkDeviceProcAddr("vkGetMemoryWin32HandlePropertiesKHR"));

			return vkCreateImage && vkDestroyImage && vkGetImageMemoryRequirements && vkAllocateMemory && vkFreeMemory && vkBindImageMemory && vkGetMemoryWin32HandlePropertiesKHR && vkGetPhysicalDeviceMemoryProperties;
		}
	};

	static FVkExternalMemoryProcs& GetVkProcs()
	{
		static FVkExternalMemoryProcs Procs;
		return Procs;
	}

	uint32 FindMatchingVulkanMemoryType(const VkPhysicalDeviceMemoryProperties& MemProps, uint32 TypeBits, VkMemoryPropertyFlags PreferredFlags)
	{
		for (uint32 i = 0; i < MemProps.memoryTypeCount; ++i)
		{
			if ((TypeBits & (1u << i)) != 0 && (MemProps.memoryTypes[i].propertyFlags & PreferredFlags) == PreferredFlags)
			{
				return i;
			}
		}
		for (uint32 i = 0; i < MemProps.memoryTypeCount; ++i)
		{
			if ((TypeBits & (1u << i)) != 0)
			{
				return i;
			}
		}
		return UINT32_MAX;
	}
#endif
}

FString FAcceleratedWebViewRHIBridge::GetActiveRHIName()
{
	if (!GDynamicRHI)
	{
		return TEXT("None");
	}
	switch (GDynamicRHI->GetInterfaceType())
	{
	case ERHIInterfaceType::D3D12:  return TEXT("D3D12");
	case ERHIInterfaceType::D3D11:  return TEXT("D3D11");
	case ERHIInterfaceType::Vulkan: return TEXT("Vulkan");
	case ERHIInterfaceType::Null:   return TEXT("Null");
	default:                        return TEXT("Other");
	}
}

uint64 FAcceleratedWebViewRHIBridge::GetActiveAdapterLuid()
{
#if PLATFORM_WINDOWS
	if (!GDynamicRHI)
	{
		return 0;
	}

	const ERHIInterfaceType RHIType = GDynamicRHI->GetInterfaceType();
	if (RHIType == ERHIInterfaceType::D3D12)
	{
		if (ID3D12Device* Device = GetID3D12DynamicRHI()->RHIGetDevice(0))
		{
			const LUID Luid = Device->GetAdapterLuid();
			return (static_cast<uint64>(static_cast<uint32>(Luid.HighPart)) << 32) | static_cast<uint64>(Luid.LowPart);
		}
	}
	else if (RHIType == ERHIInterfaceType::D3D11)
	{
		if (IDXGIAdapter* Adapter = GetID3D11DynamicRHI()->RHIGetAdapter())
		{
			DXGI_ADAPTER_DESC Desc = {};
			if (SUCCEEDED(Adapter->GetDesc(&Desc)))
			{
				const LUID Luid = Desc.AdapterLuid;
				return (static_cast<uint64>(static_cast<uint32>(Luid.HighPart)) << 32) | static_cast<uint64>(Luid.LowPart);
			}
		}
	}
	else if (RHIType == ERHIInterfaceType::Vulkan)
	{
		IVulkanDynamicRHI* VkRHI = GetIVulkanDynamicRHI();
		if (VkRHI && VkRHI->RHIGetVkPhysicalDevice() != VK_NULL_HANDLE)
		{
			// Windows LUID memory layout: { DWORD LowPart; LONG HighPart; } -> little-endian uint64 matches (High << 32) | Low
			return VkRHI->RHIGetGraphicsAdapterLUID(VkRHI->RHIGetVkPhysicalDevice());
		}
	}
#endif
	return 0;
}

bool FAcceleratedWebViewRHIBridge::SupportsSharedTextureImport()
{
#if PLATFORM_WINDOWS
	if (!GDynamicRHI)
	{
		return false;
	}
	const ERHIInterfaceType RHIType = GDynamicRHI->GetInterfaceType();
	if (RHIType == ERHIInterfaceType::D3D12 || RHIType == ERHIInterfaceType::D3D11)
	{
		return true;
	}
	if (RHIType == ERHIInterfaceType::Vulkan)
	{
		IVulkanDynamicRHI* VkRHI = GetIVulkanDynamicRHI();
		return FAcceleratedWebViewRHIModule::IsVulkanExternalMemoryEnabled() && GetVkProcs().EnsureLoaded(VkRHI);
	}
#endif
	return false;
}

void FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(uint64 InSharedNtHandle)
{
#if PLATFORM_WINDOWS
	if (InSharedNtHandle != 0)
	{
		HANDLE Handle = reinterpret_cast<HANDLE>(InSharedNtHandle);
		if (Handle != INVALID_HANDLE_VALUE)
		{
			::CloseHandle(Handle);
		}
	}
#endif
}

bool FAcceleratedWebViewRHIBridge::ImportSharedNtHandle_RenderThread(
	FRHICommandListImmediate& RHICmdList,
	uint64 InSharedNtHandle,
	uint32 Width,
	uint32 Height,
	FImportedSharedTextureSlot& OutSlot,
	FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AWV_ImportSharedTexture);
	check(IsInRenderingThread());

	ReleaseImportedSlot_RenderThread(RHICmdList, OutSlot);

#if PLATFORM_WINDOWS
	if (InSharedNtHandle == 0 || Width == 0 || Height == 0 || !GDynamicRHI)
	{
		OutError = TEXT("Invalid shared handle, dimensions, or null GDynamicRHI");
		CloseSharedNtHandle(InSharedNtHandle);
		return false;
	}

	HANDLE NtHandle = reinterpret_cast<HANDLE>(InSharedNtHandle);
	const ERHIInterfaceType RHIType = GDynamicRHI->GetInterfaceType();

	if (RHIType == ERHIInterfaceType::D3D12)
	{
		ID3D12DynamicRHI* D3D12RHI = GetID3D12DynamicRHI();
		ID3D12Device* Device = D3D12RHI ? D3D12RHI->RHIGetDevice(0) : nullptr;
		if (!Device)
		{
			OutError = TEXT("D3D12 device is null");
			::CloseHandle(NtHandle);
			return false;
		}

		ID3D12Resource* SharedResource = nullptr;
		const HRESULT Hr = Device->OpenSharedHandle(NtHandle, IID_PPV_ARGS(&SharedResource));
		::CloseHandle(NtHandle);

		if (FAILED(Hr) || !SharedResource)
		{
			OutError = FString::Printf(TEXT("ID3D12Device::OpenSharedHandle failed: 0x%08X"), static_cast<uint32>(Hr));
			return false;
		}

		// Wrap native ID3D12Resource into UE RHI texture.
		// CRITICAL: Include ETextureCreateFlags::Shared so UE 5.3 FD3D12DynamicRHI::CreateTextureFromResource
		// initializes the tracked state to D3D12_RESOURCE_STATE_COMMON (matching the cross-API shared heap state)
		// instead of wrongly assuming D3D12_RESOURCE_STATE_RENDER_TARGET!
		const ETextureCreateFlags Flags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SRGB | ETextureCreateFlags::Shared;
		FTexture2DRHIRef WrappedTex = D3D12RHI->RHICreateTexture2DFromResource(PF_B8G8R8A8, Flags, FClearValueBinding::Transparent, SharedResource);
		if (!WrappedTex.IsValid())
		{
			SharedResource->Release();
			OutError = TEXT("ID3D12DynamicRHI::RHICreateTexture2DFromResource returned null");
			return false;
		}

		OutSlot.TextureRHI = WrappedTex;
		OutSlot.NativeD3DResource = SharedResource;
		OutSlot.Width = Width;
		OutSlot.Height = Height;
		OutSlot.ImportedRHI = ERHIInterfaceType::D3D12;
		return true;
	}
	else if (RHIType == ERHIInterfaceType::D3D11)
	{
		ID3D11DynamicRHI* D3D11RHI = GetID3D11DynamicRHI();
		ID3D11Device* Device = D3D11RHI ? D3D11RHI->RHIGetDevice() : nullptr;
		if (!Device)
		{
			OutError = TEXT("D3D11 device is null");
			::CloseHandle(NtHandle);
			return false;
		}

		ID3D11Device1* Device1 = nullptr;
		HRESULT Hr = Device->QueryInterface(IID_PPV_ARGS(&Device1));
		if (FAILED(Hr) || !Device1)
		{
			OutError = FString::Printf(TEXT("ID3D11Device::QueryInterface(ID3D11Device1) failed: 0x%08X"), static_cast<uint32>(Hr));
			::CloseHandle(NtHandle);
			return false;
		}

		ID3D11Texture2D* SharedTex11 = nullptr;
		Hr = Device1->OpenSharedResource1(NtHandle, IID_PPV_ARGS(&SharedTex11));
		Device1->Release();
		::CloseHandle(NtHandle);

		if (FAILED(Hr) || !SharedTex11)
		{
			OutError = FString::Printf(TEXT("ID3D11Device1::OpenSharedResource1 failed: 0x%08X"), static_cast<uint32>(Hr));
			return false;
		}

		const ETextureCreateFlags Flags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SRGB | ETextureCreateFlags::Shared;
		FTexture2DRHIRef WrappedTex = D3D11RHI->RHICreateTexture2DFromResource(PF_B8G8R8A8, Flags, FClearValueBinding::Transparent, SharedTex11);
		if (!WrappedTex.IsValid())
		{
			SharedTex11->Release();
			OutError = TEXT("ID3D11DynamicRHI::RHICreateTexture2DFromResource returned null");
			return false;
		}

		OutSlot.TextureRHI = WrappedTex;
		OutSlot.NativeD3DResource = SharedTex11;
		OutSlot.Width = Width;
		OutSlot.Height = Height;
		OutSlot.ImportedRHI = ERHIInterfaceType::D3D11;
		return true;
	}
	else if (RHIType == ERHIInterfaceType::Vulkan)
	{
		IVulkanDynamicRHI* VkRHI = GetIVulkanDynamicRHI();
		FVkExternalMemoryProcs& Procs = GetVkProcs();
		if (!VkRHI || !Procs.EnsureLoaded(VkRHI))
		{
			OutError = TEXT("Vulkan VK_KHR_external_memory_win32 functions unavailable (ensure module loaded at PostConfigInit)");
			::CloseHandle(NtHandle);
			return false;
		}

		VkDevice Device = VkRHI->RHIGetVkDevice();
		VkPhysicalDevice PhysDevice = VkRHI->RHIGetVkPhysicalDevice();

		VkExternalMemoryImageCreateInfo ExtImageInfo = {};
		ExtImageInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
		ExtImageInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;

		VkImageCreateInfo ImageInfo = {};
		ImageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		ImageInfo.pNext = &ExtImageInfo;
		// MUTABLE_FORMAT allows UE VulkanRHI to create an SRGB VkImageView over the UNORM imported D3D12 image!
		ImageInfo.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
		ImageInfo.imageType = VK_IMAGE_TYPE_2D;
		ImageInfo.format = VK_FORMAT_B8G8R8A8_UNORM;
		ImageInfo.extent.width = Width;
		ImageInfo.extent.height = Height;
		ImageInfo.extent.depth = 1;
		ImageInfo.mipLevels = 1;
		ImageInfo.arrayLayers = 1;
		ImageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
		ImageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
		ImageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		ImageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		ImageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

		VkImage ImportedImage = VK_NULL_HANDLE;
		VkResult VkRes = Procs.vkCreateImage(Device, &ImageInfo, VkRHI->RHIGetVkAllocationCallbacks(), &ImportedImage);
		if (VkRes != VK_SUCCESS || ImportedImage == VK_NULL_HANDLE)
		{
			OutError = FString::Printf(TEXT("vkCreateImage(external D3D12) failed: VkResult=%d"), static_cast<int32>(VkRes));
			::CloseHandle(NtHandle);
			return false;
		}

		VkMemoryRequirements MemReqs = {};
		Procs.vkGetImageMemoryRequirements(Device, ImportedImage, &MemReqs);

		VkMemoryWin32HandlePropertiesKHR HandleProps = {};
		HandleProps.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR;
		VkRes = Procs.vkGetMemoryWin32HandlePropertiesKHR(Device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, NtHandle, &HandleProps);
		if (VkRes != VK_SUCCESS)
		{
			OutError = FString::Printf(TEXT("vkGetMemoryWin32HandlePropertiesKHR failed: VkResult=%d"), static_cast<int32>(VkRes));
			Procs.vkDestroyImage(Device, ImportedImage, VkRHI->RHIGetVkAllocationCallbacks());
			::CloseHandle(NtHandle);
			return false;
		}

		VkPhysicalDeviceMemoryProperties PhysMemProps = {};
		Procs.vkGetPhysicalDeviceMemoryProperties(PhysDevice, &PhysMemProps);

		const uint32 CombinedBits = MemReqs.memoryTypeBits & HandleProps.memoryTypeBits;
		const uint32 MemTypeIndex = FindMatchingVulkanMemoryType(
			PhysMemProps,
			CombinedBits != 0 ? CombinedBits : HandleProps.memoryTypeBits,
			VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

		if (MemTypeIndex == UINT32_MAX)
		{
			OutError = TEXT("No compatible Vulkan memoryTypeIndex found for imported D3D12 NT handle");
			Procs.vkDestroyImage(Device, ImportedImage, VkRHI->RHIGetVkAllocationCallbacks());
			::CloseHandle(NtHandle);
			return false;
		}

		VkMemoryDedicatedAllocateInfo DedicatedInfo = {};
		DedicatedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
		DedicatedInfo.image = ImportedImage;

		VkImportMemoryWin32HandleInfoKHR ImportInfo = {};
		ImportInfo.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
		ImportInfo.pNext = &DedicatedInfo;
		ImportInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
		ImportInfo.handle = NtHandle;

		VkMemoryAllocateInfo AllocInfo = {};
		AllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		AllocInfo.pNext = &ImportInfo;
		AllocInfo.allocationSize = MemReqs.size;
		AllocInfo.memoryTypeIndex = MemTypeIndex;

		VkDeviceMemory ImportedMemory = VK_NULL_HANDLE;
		VkRes = Procs.vkAllocateMemory(Device, &AllocInfo, VkRHI->RHIGetVkAllocationCallbacks(), &ImportedMemory);
		// Per Vulkan Win32 external memory spec, importing a Win32 NT handle does NOT transfer ownership; caller still closes it.
		::CloseHandle(NtHandle);

		if (VkRes != VK_SUCCESS || ImportedMemory == VK_NULL_HANDLE)
		{
			OutError = FString::Printf(TEXT("vkAllocateMemory(import D3D12 NT handle) failed: VkResult=%d"), static_cast<int32>(VkRes));
			Procs.vkDestroyImage(Device, ImportedImage, VkRHI->RHIGetVkAllocationCallbacks());
			return false;
		}

		VkRes = Procs.vkBindImageMemory(Device, ImportedImage, ImportedMemory, 0);
		if (VkRes != VK_SUCCESS)
		{
			OutError = FString::Printf(TEXT("vkBindImageMemory failed: VkResult=%d"), static_cast<int32>(VkRes));
			Procs.vkFreeMemory(Device, ImportedMemory, VkRHI->RHIGetVkAllocationCallbacks());
			Procs.vkDestroyImage(Device, ImportedImage, VkRHI->RHIGetVkAllocationCallbacks());
			return false;
		}

		// CRITICAL: Never call VkRHI->RHISetImageLayout directly on RenderThread!
		// FVulkanDynamicRHI::RHISetImageLayout writes directly into the active VkCommandBuffer, which crashes
		// nvoglv64.dll if RHIThread is concurrently recording commands. Enqueue onto RHIThread via RHICmdList!
		VkImageSubresourceRange SubRange = {};
		SubRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		SubRange.baseMipLevel = 0;
		SubRange.levelCount = 1;
		SubRange.baseArrayLayer = 0;
		SubRange.layerCount = 1;
		RHICmdList.EnqueueLambda(TEXT("AWV_VulkanTransitionImportedImage"), [VkRHI, ImportedImage, SubRange](FRHICommandListImmediate&)
		{
			VkRHI->RHISetUploadImageLayout(ImportedImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, SubRange);
			VkRHI->RHISubmitUploadCommandBuffer();
		});

		const ETextureCreateFlags Flags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SRGB;
		FTexture2DRHIRef WrappedTex = VkRHI->RHICreateTexture2DFromResource(
			PF_B8G8R8A8,
			Width,
			Height,
			1,
			1,
			ImportedImage,
			Flags,
			FClearValueBinding::Transparent);

		if (!WrappedTex.IsValid())
		{
			OutError = TEXT("IVulkanDynamicRHI::RHICreateTexture2DFromResource returned null");
			RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			Procs.vkFreeMemory(Device, ImportedMemory, VkRHI->RHIGetVkAllocationCallbacks());
			Procs.vkDestroyImage(Device, ImportedImage, VkRHI->RHIGetVkAllocationCallbacks());
			return false;
		}

		OutSlot.TextureRHI = WrappedTex;
		OutSlot.NativeVkImage = reinterpret_cast<uint64>(ImportedImage);
		OutSlot.NativeVkDeviceMemory = reinterpret_cast<uint64>(ImportedMemory);
		OutSlot.Width = Width;
		OutSlot.Height = Height;
		OutSlot.ImportedRHI = ERHIInterfaceType::Vulkan;
		return true;
	}

	::CloseHandle(NtHandle);
	OutError = FString::Printf(TEXT("Unsupported RHI for shared texture import: %s"), *GetActiveRHIName());
	return false;
#else
	OutError = TEXT("Shared texture import only implemented on Win64");
	return false;
#endif
}

void FAcceleratedWebViewRHIBridge::ReleaseImportedSlot_RenderThread(FRHICommandListImmediate& RHICmdList, FImportedSharedTextureSlot& InOutSlot)
{
	FImportedSharedTextureSlot* Ptr = &InOutSlot;
	ReleaseImportedSlots_RenderThread(RHICmdList, MakeArrayView(Ptr, 1));
}

void FAcceleratedWebViewRHIBridge::ReleaseImportedSlots_RenderThread(FRHICommandListImmediate& RHICmdList, TArrayView<FImportedSharedTextureSlot> InOutSlots)
{
	check(IsInRenderingThread());

	bool bHasNativeResourcesToDestroy = false;
	for (FImportedSharedTextureSlot& Slot : InOutSlots)
	{
		if (Slot.TextureRHI.IsValid())
		{
			Slot.TextureRHI.SafeRelease();
			bHasNativeResourcesToDestroy = true;
		}
		if (Slot.NativeD3DResource != nullptr || Slot.NativeVkImage != 0 || Slot.NativeVkDeviceMemory != 0)
		{
			bHasNativeResourcesToDestroy = true;
		}
	}

	if (!bHasNativeResourcesToDestroy)
	{
		for (FImportedSharedTextureSlot& Slot : InOutSlots)
		{
			Slot.Width = 0;
			Slot.Height = 0;
			Slot.ImportedRHI = ERHIInterfaceType::Null;
		}
		return;
	}

	// CRITICAL: Follow UE 5.3's official RenderThread drain order (NEVER call RHIBlockUntilGPUIdle inside EnqueueLambda/RHIThread!):
	// 1) Flush RHIThread + resources so TextureReference switch & TextureRHI SafeRelease are submitted.
	// 2) Call RHICmdList.BlockUntilGPUIdle() directly on RenderThread to wait for GPU queues to finish sampling old slots.
	// 3) Flush deferred deletion queues once more before releasing the underlying native D3D12/D3D11/Vulkan handles.
	// Only runs on rare Resize / Shutdown events, zero impact on per-frame 60/120 FPS rendering.
	RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
	RHICmdList.BlockUntilGPUIdle();
	RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);

#if PLATFORM_WINDOWS
	for (FImportedSharedTextureSlot& Slot : InOutSlots)
	{
		if (Slot.ImportedRHI == ERHIInterfaceType::D3D12 && Slot.NativeD3DResource)
		{
			static_cast<ID3D12Resource*>(Slot.NativeD3DResource)->Release();
			Slot.NativeD3DResource = nullptr;
		}
		else if (Slot.ImportedRHI == ERHIInterfaceType::D3D11 && Slot.NativeD3DResource)
		{
			static_cast<ID3D11Texture2D*>(Slot.NativeD3DResource)->Release();
			Slot.NativeD3DResource = nullptr;
		}
		else if (Slot.ImportedRHI == ERHIInterfaceType::Vulkan)
		{
			if (GDynamicRHI && GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::Vulkan)
			{
				IVulkanDynamicRHI* VkRHI = GetIVulkanDynamicRHI();
				FVkExternalMemoryProcs& Procs = GetVkProcs();
				if (VkRHI && Procs.EnsureLoaded(VkRHI))
				{
					VkDevice Device = VkRHI->RHIGetVkDevice();
					if (Slot.NativeVkImage != 0)
					{
						Procs.vkDestroyImage(Device, reinterpret_cast<VkImage>(Slot.NativeVkImage), VkRHI->RHIGetVkAllocationCallbacks());
					}
					if (Slot.NativeVkDeviceMemory != 0)
					{
						Procs.vkFreeMemory(Device, reinterpret_cast<VkDeviceMemory>(Slot.NativeVkDeviceMemory), VkRHI->RHIGetVkAllocationCallbacks());
					}
				}
			}
			Slot.NativeVkImage = 0;
			Slot.NativeVkDeviceMemory = 0;
		}

		Slot.Width = 0;
		Slot.Height = 0;
		Slot.ImportedRHI = ERHIInterfaceType::Null;
	}
#endif
}
