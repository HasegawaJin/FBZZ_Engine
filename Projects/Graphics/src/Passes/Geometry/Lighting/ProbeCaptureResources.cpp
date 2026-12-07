/// @file    ProbeCaptureResources.cpp
/// @brief   ProbeCaptureResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/RenderData/RenderProbeInput.hpp>

namespace fbzz::renderer {
void ProbeCaptureResources::CreateResources(ResourceManager& resources)
{
    // Light Probe Volume の焼き。ボリュームと面の RT は各コンポーネントが持つので、ここは共有の CS と定数だけ。
    lightProbeProjectCS = resources.Shaders().Load("Assets/Shaders/IBL/LightProbeProject.cs.hlsl");
    lightProbeProjectCB = resources.Buffers().CreateConstant(kLightProbeProjectCBSize);
    lightProbeCaptureFrameCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    lightProbeCaptureAdvancedCB = resources.Buffers().CreateConstant(sizeof(AdvancedGraphicsCB));
    lightProbeDilateCS = resources.Shaders().Load("Assets/Shaders/IBL/LightProbeDilate.cs.hlsl");
    lightProbeDilateCB = resources.Buffers().CreateConstant(kLightProbeDilateCBSize);
    lightProbeFacingShader = resources.Shaders().Load("Assets/Shaders/IBL/LightProbeFacing.hlsl");
    // DynamicScene の捕捉は主カメラの前フレームの atlas を読まず、現在の光源だけを独立して束縛する。
    reflectionProbeCaptureShadowCB = resources.Buffers().CreateConstant(sizeof(ShadowConstantsCB));
    reflectionProbeCapturePunctualCB = resources.Buffers().CreateConstant(sizeof(PunctualShadowConstantsCB));
    surfaceCaptureAdvancedCB = resources.Buffers().CreateConstant(sizeof(AdvancedGraphicsCB));
}

void ProbeCaptureResources::ReleaseResources(ResourceManager& resources)
{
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
