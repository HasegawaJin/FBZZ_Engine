/// @file    CommonRenderResources.cpp
/// @brief   CommonRenderResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Pipeline/Resources/CommonRenderResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Renderer/View/Lighting/LightSystem.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>

namespace fbzz::renderer {
void CommonRenderResources::CreateResources(ResourceManager& resources)
{
    copyColorShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    depthCopyShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    frameCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    objectCB = resources.Buffers().CreateConstant(sizeof(PerObjectCB));
    lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
    // Manager の Reset で PSO ごと破棄し、CreateResources で作り直す。
    // これによりデバイスロスト復帰時も旧ネイティブリソースへ触らない。
    defaultPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_ON
    });
    wireframePSO = resources.Pipelines().Create({
        renderer::RasterizerMode::WIREFRAME,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_ON
    });
    postprocPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });
    causticsPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::ADDITIVE,
        renderer::DepthMode::DEPTH_OFF
    });
    m_recreated = true;
}

void CommonRenderResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    ReleaseHandle(resources, frameCB);
    ReleaseHandle(resources, objectCB);
    ReleaseHandle(resources, lightCB);
    ReleaseHandle(resources, defaultPSO);
    ReleaseHandle(resources, wireframePSO);
    ReleaseHandle(resources, postprocPSO);
    ReleaseHandle(resources, causticsPSO);
    copyColorShader = {};
    depthCopyShader = {};
    // 拡張の共有状態は、GPU 資源を返してから状態ごと捨てる。次に GetOrCreate した拡張から作り直す。
    extensionState.ReleaseAll(resources);
    extensionState = RenderExtensionState{};
}

bool CommonRenderResources::PrepareFrame(ResourceManager& resources)
{
    // GPU リソースが «増え続けていないか» をフレーム単位で見張る。
    resources.Diagnostics().TickLeakWatchdog();

    const bool recreated = m_recreated;
    m_recreated = false;
    return recreated;
}

void CommonRenderResources::Bind(RenderPassHandles& handles) const
{
    handles.frameCB = frameCB;
    handles.objectCB = objectCB;
    handles.lightCB = lightCB;
    handles.defaultPSO = defaultPSO;
    handles.wireframePSO = wireframePSO;
    handles.postprocPSO = postprocPSO;
    handles.cookieBlitPSO = postprocPSO;
    handles.causticsPSO = causticsPSO;
    handles.copyColorShader = copyColorShader;
    handles.depthCopyShader = depthCopyShader;
}

} // namespace fbzz::renderer
