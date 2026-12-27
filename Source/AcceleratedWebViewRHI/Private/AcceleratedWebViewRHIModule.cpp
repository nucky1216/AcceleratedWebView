// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewRHIModule.h"

#if PLATFORM_WINDOWS
#include "IVulkanDynamicRHI.h"
#endif

DEFINE_LOG_CATEGORY(LogAcceleratedWebViewRHI);

namespace
{
	bool GAwvVulkanExternalMemoryRegistered = false;
}

void FAcceleratedWebViewRHIModule::StartupModule()
{
#if PLATFORM_WINDOWS
	// Register VK_KHR_external_memory_win32 during PostConfigInit BEFORE VulkanRHI creates VkDevice!
	const TArray<const ANSICHAR*> DeviceExtensions = {
		VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
		VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME
	};
	const TArray<const ANSICHAR*> DeviceLayers;

	const TArray<const ANSICHAR*> InstanceExtensions = {
		VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME
	};
	const TArray<const ANSICHAR*> InstanceLayers;

	IVulkanDynamicRHI::AddEnabledDeviceExtensionsAndLayers(DeviceExtensions, DeviceLayers);
	IVulkanDynamicRHI::AddEnabledInstanceExtensionsAndLayers(InstanceExtensions, InstanceLayers);
	GAwvVulkanExternalMemoryRegistered = true;

	UE_LOG(LogAcceleratedWebViewRHI, Log, TEXT("AcceleratedWebViewRHI started (PostConfigInit): registered VK_KHR_external_memory_win32 extensions."));
#endif
}

void FAcceleratedWebViewRHIModule::ShutdownModule()
{
	GAwvVulkanExternalMemoryRegistered = false;
}

bool FAcceleratedWebViewRHIModule::IsVulkanExternalMemoryEnabled()
{
	return GAwvVulkanExternalMemoryRegistered;
}

IMPLEMENT_MODULE(FAcceleratedWebViewRHIModule, AcceleratedWebViewRHI)
