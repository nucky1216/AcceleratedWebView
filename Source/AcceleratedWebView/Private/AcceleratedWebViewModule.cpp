// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewModule.h"

DEFINE_LOG_CATEGORY(LogAcceleratedWebView);

void FAcceleratedWebViewModule::StartupModule()
{
	UE_LOG(LogAcceleratedWebView, Log, TEXT("AcceleratedWebView module started."));
}

void FAcceleratedWebViewModule::ShutdownModule()
{
	UE_LOG(LogAcceleratedWebView, Log, TEXT("AcceleratedWebView module shutdown."));
}

IMPLEMENT_MODULE(FAcceleratedWebViewModule, AcceleratedWebView)
