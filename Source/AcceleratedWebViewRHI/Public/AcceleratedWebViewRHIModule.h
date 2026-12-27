// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

DECLARE_LOG_CATEGORY_EXTERN(LogAcceleratedWebViewRHI, Log, All);

class ACCELERATEDWEBVIEWRHI_API FAcceleratedWebViewRHIModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	static bool IsVulkanExternalMemoryEnabled();
};
