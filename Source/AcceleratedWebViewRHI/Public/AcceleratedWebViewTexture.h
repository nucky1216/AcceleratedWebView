// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/Texture.h"
#include "AcceleratedWebViewRHIBridge.h"
#include "AcceleratedWebViewTexture.generated.h"

class FAcceleratedWebViewTextureResource;

/**
 * Custom UTexture wrapping double-buffered cross-process GPU shared textures (D3D12/D3D11/Vulkan)
 * with seamless software fallback, enabling zero-copy Slate/UMG & 3D Material rendering.
 */
UCLASS(BlueprintType, HideCategories = (Adjustments, Compositing, LevelOfDetail, Object))
class ACCELERATEDWEBVIEWRHI_API UAcceleratedWebViewTexture : public UTexture
{
	GENERATED_BODY()

public:
	UAcceleratedWebViewTexture(const FObjectInitializer& ObjectInitializer);

	/** Imports two double-buffered DXGI NT shared handles from Host on RenderThread. */
	void ImportSharedSlots(uint32 InSlotGeneration, uint32 InWidth, uint32 InHeight, uint64 HandleSlot0, uint64 HandleSlot1);

	/** Atomically binds TextureReferenceRHI to Slot 0 or Slot 1 on RenderThread (zero copy, zero wait). */
	void SelectActiveSharedSlot(int32 SlotIndex);

	/** Fallback software frame upload when GPU shared textures are unavailable or disabled via CVar. */
	void UploadSoftwareFrame(const uint8* BgraData, uint32 InWidth, uint32 InHeight);

	/** Returns true when at least one GPU shared texture slot has been successfully imported. */
	bool HasValidGpuSharedSlots() const { return bHasValidGpuSlots.Load(); }

	/** Returns the last RHI import error (empty on success). */
	FString GetLastImportError() const;

	uint32 GetCurrentSlotGeneration() const { return ImportedGeneration.Load(); }

	//~ UTexture interface
	virtual FTextureResource* CreateResource() override;
	virtual EMaterialValueType GetMaterialType() const override { return MCT_Texture2D; }
	virtual float GetSurfaceWidth() const override { return static_cast<float>(SurfaceWidth); }
	virtual float GetSurfaceHeight() const override { return static_cast<float>(SurfaceHeight); }
	virtual float GetSurfaceDepth() const override { return 0.0f; }
	virtual uint32 GetSurfaceArraySize() const override { return 0; }
	virtual ETextureClass GetTextureClass() const override { return ETextureClass::Other2DNoSource; }
	virtual void BeginDestroy() override;

private:
	friend class FAcceleratedWebViewTextureResource;

	int32 SurfaceWidth = 2;
	int32 SurfaceHeight = 2;
	TAtomic<bool> bHasValidGpuSlots{ false };
	TAtomic<uint32> ImportedGeneration{ 0 };
	mutable FCriticalSection ErrorCS;
	FString LastImportError;
};
