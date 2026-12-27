// Copyright Epic Games, Inc. All Rights Reserved.

#include "AcceleratedWebViewTexture.h"
#include "AcceleratedWebViewRHIModule.h"

#include "RenderUtils.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "TextureResource.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

class FAcceleratedWebViewTextureResource final : public FTextureResource
{
public:
	explicit FAcceleratedWebViewTextureResource(UAcceleratedWebViewTexture& InOwner)
		: Owner(InOwner)
	{
	}

	virtual uint32 GetSizeX() const override { return CurrentWidth; }
	virtual uint32 GetSizeY() const override { return CurrentHeight; }

	virtual void InitRHI(FRHICommandListBase& RHICmdList) override
	{
		FSamplerStateInitializerRHI SamplerInit(SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp);
		SamplerStateRHI = RHICreateSamplerState(SamplerInit);

		// Create a tiny 2x2 fully transparent placeholder texture so Slate never samples null before the first CEF frame arrives.
		const FRHITextureCreateDesc PlaceholderDesc = FRHITextureCreateDesc::Create2D(TEXT("AWV_PlaceholderTexture"))
			.SetExtent(2, 2)
			.SetFormat(PF_B8G8R8A8)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SRGB)
			.SetInitialState(ERHIAccess::SRVGraphics)
			.SetClearValue(FClearValueBinding::Transparent);

		PlaceholderTextureRHI = RHICreateTexture(PlaceholderDesc);
		if (PlaceholderTextureRHI.IsValid())
		{
			const uint32 ZeroPixels[4] = { 0, 0, 0, 0 };
			const FUpdateTextureRegion2D Region(0, 0, 0, 0, 2, 2);
			RHIUpdateTexture2D(PlaceholderTextureRHI.GetReference(), 0, Region, 2 * 4, reinterpret_cast<const uint8*>(ZeroPixels));
		}

		BindActiveTexture(PlaceholderTextureRHI.GetReference(), 2, 2);
	}

	virtual void ReleaseRHI() override
	{
		BindActiveTexture(nullptr, 2, 2);
		FRHICommandListImmediate& RHICmdList = FRHICommandListExecutor::GetImmediateCommandList();
		FAcceleratedWebViewRHIBridge::ReleaseImportedSlots_RenderThread(RHICmdList, MakeArrayView(SharedSlots, 2));
		SoftwareTextureRHI.SafeRelease();
		PlaceholderTextureRHI.SafeRelease();
		TextureRHI.SafeRelease();
	}

	void ImportSharedSlots_RenderThread(
		FRHICommandListImmediate& RHICmdList,
		uint32 InGeneration,
		uint32 InWidth,
		uint32 InHeight,
		uint64 Handle0,
		uint64 Handle1)
	{
		check(IsInRenderingThread());

		// Detach TextureReference first so Slate switches to placeholder, then safely drain RHIThread + GPU before freeing old slots
		BindActiveTexture(PlaceholderTextureRHI.GetReference(), 2, 2);
		FAcceleratedWebViewRHIBridge::ReleaseImportedSlots_RenderThread(RHICmdList, MakeArrayView(SharedSlots, 2));

		FString Error0, Error1;
		const bool bOk0 = FAcceleratedWebViewRHIBridge::ImportSharedNtHandle_RenderThread(RHICmdList, Handle0, InWidth, InHeight, SharedSlots[0], Error0);
		const bool bOk1 = FAcceleratedWebViewRHIBridge::ImportSharedNtHandle_RenderThread(RHICmdList, Handle1, InWidth, InHeight, SharedSlots[1], Error1);

		if (bOk0 && bOk1)
		{
			Owner.bHasValidGpuSlots.Store(true);
			Owner.ImportedGeneration.Store(InGeneration);
			{
				FScopeLock Lock(&Owner.ErrorCS);
				Owner.LastImportError.Reset();
			}
			BindActiveTexture(SharedSlots[0].TextureRHI.GetReference(), InWidth, InHeight);
			UE_LOG(LogAcceleratedWebViewRHI, Log, TEXT("Imported double-buffered GPU shared textures (%ux%u, Gen=%u) via %s RHI."),
				InWidth, InHeight, InGeneration, *FAcceleratedWebViewRHIBridge::GetActiveRHIName());
		}
		else
		{
			FAcceleratedWebViewRHIBridge::ReleaseImportedSlots_RenderThread(RHICmdList, MakeArrayView(SharedSlots, 2));
			Owner.bHasValidGpuSlots.Store(false);
			const FString CombinedError = FString::Printf(TEXT("Slot0=[%s] Slot1=[%s]"), *Error0, *Error1);
			{
				FScopeLock Lock(&Owner.ErrorCS);
				Owner.LastImportError = CombinedError;
			}
			UE_LOG(LogAcceleratedWebViewRHI, Warning, TEXT("Failed to import GPU shared textures via %s RHI (%s). Software fallback remains available."),
				*FAcceleratedWebViewRHIBridge::GetActiveRHIName(), *CombinedError);
		}
	}

	void SelectActiveSharedSlot_RenderThread(int32 SlotIndex)
	{
		check(IsInRenderingThread());
		const int32 ClampedSlot = SlotIndex & 1;
		if (SharedSlots[ClampedSlot].IsValid())
		{
			BindActiveTexture(SharedSlots[ClampedSlot].TextureRHI.GetReference(), SharedSlots[ClampedSlot].Width, SharedSlots[ClampedSlot].Height);
		}
	}

	void UploadSoftwareFrame_RenderThread(FRHICommandListImmediate& /*RHICmdList*/, const TArray<uint8>& PixelCopy, uint32 InWidth, uint32 InHeight)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(AWV_UploadSoftwareFrame_RT);
		check(IsInRenderingThread());
		if (InWidth == 0 || InHeight == 0 || PixelCopy.Num() < static_cast<int32>(InWidth * InHeight * 4))
		{
			return;
		}

		if (!SoftwareTextureRHI.IsValid() || SoftwareTextureRHI->GetSizeX() != InWidth || SoftwareTextureRHI->GetSizeY() != InHeight)
		{
			const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(TEXT("AWV_SoftwareFallbackTex"))
				.SetExtent(static_cast<int32>(InWidth), static_cast<int32>(InHeight))
				.SetFormat(PF_B8G8R8A8)
				.SetFlags(ETextureCreateFlags::Dynamic | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SRGB)
				.SetInitialState(ERHIAccess::SRVGraphics);
			SoftwareTextureRHI = RHICreateTexture(Desc);
		}

		if (SoftwareTextureRHI.IsValid())
		{
			const FUpdateTextureRegion2D Region(0, 0, 0, 0, InWidth, InHeight);
			RHIUpdateTexture2D(SoftwareTextureRHI.GetReference(), 0, Region, InWidth * 4, PixelCopy.GetData());
			BindActiveTexture(SoftwareTextureRHI.GetReference(), InWidth, InHeight);
		}
	}

private:
	void BindActiveTexture(FRHITexture* NewTex, uint32 NewWidth, uint32 NewHeight)
	{
		TextureRHI = NewTex;
		CurrentWidth = FMath::Max<uint32>(1u, NewWidth);
		CurrentHeight = FMath::Max<uint32>(1u, NewHeight);
		Owner.SurfaceWidth = static_cast<int32>(CurrentWidth);
		Owner.SurfaceHeight = static_cast<int32>(CurrentHeight);
		RHIUpdateTextureReference(Owner.TextureReference.TextureReferenceRHI, NewTex);
	}

private:
	UAcceleratedWebViewTexture& Owner;
	uint32 CurrentWidth = 2;
	uint32 CurrentHeight = 2;
	FTexture2DRHIRef PlaceholderTextureRHI;
	FTexture2DRHIRef SoftwareTextureRHI;
	FImportedSharedTextureSlot SharedSlots[2];
};

// ---------------------------------------------------------------------------
// UAcceleratedWebViewTexture
// ---------------------------------------------------------------------------

UAcceleratedWebViewTexture::UAcceleratedWebViewTexture(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SRGB = true;
	NeverStream = true;
	LODGroup = TEXTUREGROUP_UI;
}

FTextureResource* UAcceleratedWebViewTexture::CreateResource()
{
	return new FAcceleratedWebViewTextureResource(*this);
}

void UAcceleratedWebViewTexture::BeginDestroy()
{
	Super::BeginDestroy();
}

void UAcceleratedWebViewTexture::ImportSharedSlots(uint32 InSlotGeneration, uint32 InWidth, uint32 InHeight, uint64 HandleSlot0, uint64 HandleSlot1)
{
	FAcceleratedWebViewTextureResource* Res = static_cast<FAcceleratedWebViewTextureResource*>(GetResource());
	if (!Res)
	{
		FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(HandleSlot0);
		FAcceleratedWebViewRHIBridge::CloseSharedNtHandle(HandleSlot1);
		return;
	}

	SurfaceWidth = FMath::Max<int32>(1, static_cast<int32>(InWidth));
	SurfaceHeight = FMath::Max<int32>(1, static_cast<int32>(InHeight));

	ENQUEUE_RENDER_COMMAND(AWV_ImportSharedSlots)(
		[Res, InSlotGeneration, InWidth, InHeight, HandleSlot0, HandleSlot1](FRHICommandListImmediate& RHICmdList)
		{
			Res->ImportSharedSlots_RenderThread(RHICmdList, InSlotGeneration, InWidth, InHeight, HandleSlot0, HandleSlot1);
		});
}

void UAcceleratedWebViewTexture::SelectActiveSharedSlot(int32 SlotIndex)
{
	FAcceleratedWebViewTextureResource* Res = static_cast<FAcceleratedWebViewTextureResource*>(GetResource());
	if (!Res)
	{
		return;
	}

	ENQUEUE_RENDER_COMMAND(AWV_SelectSharedSlot)(
		[Res, SlotIndex](FRHICommandListImmediate& /*RHICmdList*/)
		{
			Res->SelectActiveSharedSlot_RenderThread(SlotIndex);
		});
}

void UAcceleratedWebViewTexture::UploadSoftwareFrame(const uint8* BgraData, uint32 InWidth, uint32 InHeight)
{
	FAcceleratedWebViewTextureResource* Res = static_cast<FAcceleratedWebViewTextureResource*>(GetResource());
	if (!Res || !BgraData || InWidth == 0 || InHeight == 0)
	{
		return;
	}

	const int32 NumBytes = static_cast<int32>(InWidth * InHeight * 4u);
	TArray<uint8> PixelCopy;
	PixelCopy.SetNumUninitialized(NumBytes);
	FMemory::Memcpy(PixelCopy.GetData(), BgraData, NumBytes);

	ENQUEUE_RENDER_COMMAND(AWV_UploadSoftwareFrame)(
		[Res, Data = MoveTemp(PixelCopy), InWidth, InHeight](FRHICommandListImmediate& RHICmdList)
		{
			Res->UploadSoftwareFrame_RenderThread(RHICmdList, Data, InWidth, InHeight);
		});
}

FString UAcceleratedWebViewTexture::GetLastImportError() const
{
	FScopeLock Lock(&ErrorCS);
	return LastImportError;
}
