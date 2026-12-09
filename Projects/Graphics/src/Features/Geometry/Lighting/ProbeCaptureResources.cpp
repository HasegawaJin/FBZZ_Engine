/// @file    ProbeCaptureResources.cpp
/// @brief   ProbeCaptureResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>

namespace fbzz::renderer {
void ProbeCaptureResources::CreateResources(ResourceManager& resources)
{
    // Light Probe Volume の焼き。ボリュームと面の RT は各コンポーネントが持つので、ここは共有の CS と定数だけ。
    // ライトプローブの焼きに使うコンピュートシェーダーと定数バッファーを作る。射影用 (6 面の絵を球面調和へ変換) と、膨張用 (壁に埋まったプローブを周りで埋める) がある。
    lightProbeProjectCS = resources.Shaders().Load("Assets/Shaders/IBL/LightProbeProject.cs.hlsl");
    lightProbeProjectCB = resources.Buffers().CreateConstant(kLightProbeProjectCBSize);
    lightProbeCaptureFrameCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    lightProbeCaptureAdvancedCB = resources.Buffers().CreateConstant(sizeof(AdvancedGraphicsCB));
    lightProbeDilateCS = resources.Shaders().Load("Assets/Shaders/IBL/LightProbeDilate.cs.hlsl");
    lightProbeDilateCB = resources.Buffers().CreateConstant(kLightProbeDilateCBSize);
    // 面の表裏を色で書き出すシェーダー。プローブが形状の内側にあるかを判定するために使う。
    lightProbeFacingShader = resources.Shaders().Load("Assets/Shaders/IBL/LightProbeFacing.hlsl");
    // DynamicScene の捕捉は主カメラの前フレームの atlas を読まず、現在の光源だけを独立して束縛する。
    // 撮影用の影の定数バッファー。撮影でメインカメラの影を使わず、現在の光源だけを使うために、独立して持つ。
    reflectionProbeCaptureShadowCB = resources.Buffers().CreateConstant(sizeof(ShadowConstantsCB));
    reflectionProbeCapturePunctualCB = resources.Buffers().CreateConstant(sizeof(PunctualShadowConstantsCB));
    surfaceCaptureAdvancedCB = resources.Buffers().CreateConstant(sizeof(AdvancedGraphicsCB));
}

void ProbeCaptureResources::ReleaseResources(ResourceManager& resources)
{
    // 撮影用の定数バッファーとシェーダーのハンドルを解放する。
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    ReleaseHandle(resources, reflectionProbeCaptureShadowCB);
    ReleaseHandle(resources, reflectionProbeCapturePunctualCB);
    ReleaseHandle(resources, surfaceCaptureAdvancedCB);
    lightProbeProjectCS = {};
    ReleaseHandle(resources, lightProbeProjectCB);
    ReleaseHandle(resources, lightProbeCaptureFrameCB);
    ReleaseHandle(resources, lightProbeCaptureAdvancedCB);
    lightProbeDilateCS = {};
    ReleaseHandle(resources, lightProbeDilateCB);
    lightProbeFacingShader = {};
}

void ProbeCaptureResources::Bind(RenderPassHandles& handles) const
{
    // 描画パスが使うハンドルの置き場へ、ここで持っているシェーダーと定数バッファーを渡す。
    handles.reflectionProbeCaptureShadowCB = reflectionProbeCaptureShadowCB;
    handles.reflectionProbeCapturePunctualCB = reflectionProbeCapturePunctualCB;
    handles.surfaceCaptureAdvancedCB = surfaceCaptureAdvancedCB;
    handles.lightProbeProjectCS = lightProbeProjectCS;
    handles.lightProbeProjectCB = lightProbeProjectCB;
    handles.lightProbeCaptureFrameCB = lightProbeCaptureFrameCB;
    handles.lightProbeCaptureAdvancedCB = lightProbeCaptureAdvancedCB;
    handles.lightProbeDilateCS = lightProbeDilateCS;
    handles.lightProbeDilateCB = lightProbeDilateCB;
    handles.lightProbeFacingShader = lightProbeFacingShader;
}

} // namespace fbzz::renderer
