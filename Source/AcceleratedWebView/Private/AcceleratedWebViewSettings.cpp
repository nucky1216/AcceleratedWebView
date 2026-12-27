// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewSettings.h"

#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"

UAcceleratedWebViewSettings::UAcceleratedWebViewSettings()
{
	CategoryName = TEXT("Plugins");
	SectionName = TEXT("AcceleratedWebView");
}

FString UAcceleratedWebViewSettings::ResolveCefRuntimeDirectory() const
{
	auto IsValidCefDir = [](const FString& Candidate) -> bool
	{
		return !Candidate.IsEmpty() && FPaths::FileExists(FPaths::Combine(Candidate, TEXT("libcef.dll")));
	};

	if (IsValidCefDir(CustomCefRuntimeDirectory.Path))
	{
		return FPaths::ConvertRelativePathToFull(CustomCefRuntimeDirectory.Path);
	}

	if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("AcceleratedWebView")))
	{
		const FString BundledDir = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(Plugin->GetBaseDir(), TEXT("Binaries/Win64/CEF128Runtime")));
		if (IsValidCefDir(BundledDir))
		{
			return BundledDir;
		}
	}

	// Fallback: check local UE 5.8 CEF 128 binaries directly during development (zero 330MB duplication in Git!)
	const TArray<FString> KnownLocalDirs = {
		TEXT("F:/UnrealEngine/UE_5.8/Engine/Binaries/ThirdParty/CEF3/Win64/128.4.13+ge76af7e+chromium-128.0.6613.138+v2"),
		TEXT("C:/Program Files/Epic Games/UE_5.8/Engine/Binaries/ThirdParty/CEF3/Win64/128.4.13+ge76af7e+chromium-128.0.6613.138+v2")
	};
	for (const FString& Dir : KnownLocalDirs)
	{
		if (IsValidCefDir(Dir))
		{
			return Dir;
		}
	}

	return FString();
}

FString UAcceleratedWebViewSettings::ResolveHostExecutablePath() const
{
	if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("AcceleratedWebView")))
	{
		const FString BaseDir = Plugin->GetBaseDir();
		// Prefer Git-tracked Source/Prebuilt path in Editor/dev, and support staged Binaries/Win64/CEF128Host in packaged builds.
		const TArray<FString> CandidatePaths = {
			FPaths::Combine(BaseDir, TEXT("Source/AcceleratedWebViewHost/Prebuilt/Win64/AcceleratedWebViewHost.exe")),
			FPaths::Combine(BaseDir, TEXT("Binaries/Win64/CEF128Host/AcceleratedWebViewHost.exe"))
		};
		for (const FString& Candidate : CandidatePaths)
		{
			const FString FullPath = FPaths::ConvertRelativePathToFull(Candidate);
			if (FPaths::FileExists(FullPath))
			{
				return FullPath;
			}
		}
	}
	return FString();
}
