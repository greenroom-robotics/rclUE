#include "NormalSceneCapture.h"

#include "Runtime/Engine/Classes/Engine/Engine.h"
// #include "Kismet/GameplayStatics.h"
#include "ShowFlags.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Materials/Material.h"
#include "Components/PrimitiveComponent.h"
#include "TimerManager.h"
#include "UObject/UObjectIterator.h"

DEFINE_LOG_CATEGORY(LogNormalSceneCapture);

UNormalSceneCapture::UNormalSceneCapture(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer)
{
  // Set this to call Tick() every frame.  You can turn this off to improve performance if you don't need it.
  // PrimaryComponentTick.bCanEverTick = true;
}

// Called when the game starts or when spawned
void UNormalSceneCapture::BeginPlay()
{
  Super::BeginPlay();
  if (bCreateTextureTarget)
  {
    TextureTarget = NewObject<UTextureRenderTarget2D>();
    // TRACE_CPUPROFILER_EVENT_SCOPE_STR("UNormalSceneCapture::SetupCaptureComponent")

    // Create RenderTargets
    TextureTarget->TargetGamma = GEngine->GetDisplayGamma();
    // TextureTarget->TargetGamma = 1.2f;
    // 1.2f; // for Vulkan //GEngine->GetDisplayGamma(); // for DX11/12

    TextureTarget->ClearColor = FLinearColor::Black;
    TextureTarget->bAutoGenerateMips = false;

    // TextureTarget->InitCustomFormat(FrameWidth, FrameHeight, PF_B8G8R8A8, true);
    // PF_B8G8R8A8 disables HDR which will boost storing to disk due to less image information

    // note: RTF_RGBA8 means the pixels are stored in FColor structs which are BGRA ordered.
    TextureTarget->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA8;
    TextureTarget->bGPUSharedFlag = true; // demand buffer on GPU
    TextureTarget->InitAutoFormat(FrameWidth, FrameHeight);
    TextureTarget->UpdateResourceImmediate(true);
  }

  // Set Camera Properties
  CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
  if (bEnableTemporalAA)
  {
    ShowFlags.SetTemporalAA(true);
  }
  else
  {
    // The TemporalAA show flag gates both TAA and TSR; with it off the view falls
    // back to spatial FXAA. Motion blur is also history-based, so it goes too.
    ShowFlags.SetTemporalAA(false);
    ShowFlags.SetMotionBlur(false);
    UE_LOG(LogNormalSceneCapture, Log, TEXT("Temporal AA disabled for this capture (spatial FXAA)"));
  }
  ShowFlags.SetLensFlares(true);

  if (!bEnableLumen)
  {
    // Component post-process settings override any level volume.
    PostProcessSettings.bOverride_DynamicGlobalIlluminationMethod = true;
    PostProcessSettings.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::None;
    PostProcessSettings.bOverride_ReflectionMethod = true;
    PostProcessSettings.ReflectionMethod = EReflectionMethod::ScreenSpace;
    UE_LOG(LogNormalSceneCapture, Log, TEXT("Lumen disabled for this capture (no GI, SSR)"));
  }

  // Helpers spawned in other BeginPlays exist by the next tick.
  // ponytail: helpers added after that stay visible. Rescan on a timer if one appears late.
  HideCaptureOnlyPrimitives();
  GetWorld()->GetTimerManager().SetTimerForNextTick(this, &UNormalSceneCapture::HideCaptureOnlyPrimitives);

  // Assign PostProcess Material if assigned
  if (PostProcessMaterial)
  {
    AddOrUpdateBlendable(PostProcessMaterial);
  }
  else
  {
    UE_LOG(LogNormalSceneCapture, Log, TEXT("No PostProcessMaterial is assigend"));
  }
}

void UNormalSceneCapture::HideCaptureOnlyPrimitives()
{
  const UWorld* const World = GetWorld();
  for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
  {
    if (It->bVisibleInSceneCaptureOnly && It->GetWorld() == World)
    {
      HideComponent(*It);
    }
  }
}
