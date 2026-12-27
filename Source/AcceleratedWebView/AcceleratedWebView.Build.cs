// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;
using System.IO;

[SupportedPlatforms("Win64")]
public class AcceleratedWebView : ModuleRules
{
	public AcceleratedWebView(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicIncludePaths.Add(Path.Combine(PluginDirectory, "Source", "AcceleratedWebViewCommon", "Public"));

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"Slate",
			"SlateCore",
			"UMG",
			"InputCore",
			"DeveloperSettings",
			"AcceleratedWebViewRHI"
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"ApplicationCore",
			"Projects",
			"RHI",
			"RenderCore"
		});

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			string PrebuiltHostExe = Path.Combine(PluginDirectory, "Source", "AcceleratedWebViewHost", "Prebuilt", "Win64", "AcceleratedWebViewHost.exe");
			string LegacyHostExe = Path.Combine(PluginDirectory, "Binaries", "Win64", "CEF128Host", "AcceleratedWebViewHost.exe");
			string SourceHostExe = File.Exists(PrebuiltHostExe) ? PrebuiltHostExe : (File.Exists(LegacyHostExe) ? LegacyHostExe : "");
			if (!string.IsNullOrEmpty(SourceHostExe))
			{
				// Stage into Binaries/Win64/CEF128Host/ for packaged builds while keeping Source/Prebuilt tracked cleanly in Git.
				string StagedHostExe = Path.Combine(PluginDirectory, "Binaries", "Win64", "CEF128Host", "AcceleratedWebViewHost.exe");
				RuntimeDependencies.Add(StagedHostExe, SourceHostExe, StagedFileType.NonUFS);
			}

			// For packaged non-editor targets, stage bundled CEF 128 runtime automatically if present in plugin or local UE 5.8.
			if (!Target.bBuildEditor)
			{
				string BundledCefDir = Path.Combine(PluginDirectory, "Binaries", "Win64", "CEF128Runtime");
				string LocalUe58CefDir = @"F:\UnrealEngine\UE_5.8\Engine\Binaries\ThirdParty\CEF3\Win64\128.4.13+ge76af7e+chromium-128.0.6613.138+v2";
				string SourceCefDir = Directory.Exists(BundledCefDir) ? BundledCefDir : (Directory.Exists(LocalUe58CefDir) ? LocalUe58CefDir : "");
				if (!string.IsNullOrEmpty(SourceCefDir))
				{
					foreach (string SrcFile in Directory.EnumerateFiles(SourceCefDir, "*", SearchOption.AllDirectories))
					{
						string RelPath = Path.GetRelativePath(SourceCefDir, SrcFile);
						string StagedPath = Path.Combine(PluginDirectory, "Binaries", "Win64", "CEF128Runtime", RelPath);
						RuntimeDependencies.Add(StagedPath, SrcFile, StagedFileType.NonUFS);
					}
				}
			}
		}
	}
}
