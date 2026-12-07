/// @file    WaterDrawResources.cpp
/// @brief   水面描画パス群が共有する GPU 資源の作成・解放と、カメラ定数の更新・標準シェーダー判定・描画先ごとの PSO 要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Passes/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/WaterConstantsCB.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/Shaders/ShaderPathResolver.hpp>
#include <Graphics/Renderer/View/Camera.hpp>
#include <Core/Util/StringUtils.hpp>
#include <filesystem>
#include <system_error>
namespace fbzz::renderer {
void WaterDrawResources::ReleaseResources(ResourceManager& resources)
{
    for (auto handle : {cameraCB, waterCB, effectCB, mediumCaptureCB, zoneAppearanceCB}) {
        resources.Release(handle);
    }
    for (auto handle : {waterPSO, wireframePSO, selectionPSO, mediumAtlasPSO, interfacePSO, crestSprayPSO}) {
        resources.Release(handle);
    }
    resources.Release(black);
    resources.Release(neutralRipple);
    patchInstances.ReleaseAll(resources);
    geometrySelection.reset();
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    waterShader = {};
    selectionShader = {};
    copyColorShader = {};
    depthCopyShader = {};
    mediumAtlasShader = {};
    interfaceShader = {};
    crestSprayShader = {};
    waterPSO = {};
    wireframePSO = {};
    selectionPSO = {};
    mediumAtlasPSO = {};
    interfacePSO = {};
    crestSprayPSO = {};
    cameraCB = {};
    waterCB = {};
    effectCB = {};
    mediumCaptureCB = {};
    zoneAppearanceCB = {};
    black = {};
    neutralRipple = {};
    indirectPathReported = false;
    rejectedGeometryWarnings.clear();
    appearanceShaderVersion = 0;
    defaultWaterAppearances.clear();
}

void WaterDrawResources::CreateResources(ResourceManager& resources)
{
    waterShader = resources.Shaders().Load("Assets/Shaders/Water/Water.hlsl");
    selectionShader = resources.Shaders().Load("Assets/Shaders/Water/WaterSelection.hlsl");
    copyColorShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    depthCopyShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    mediumAtlasShader = resources.Shaders().Load("Assets/Shaders/Water/WaterMediumAtlas.hlsl");
    interfaceShader = resources.Shaders().Load("Assets/Shaders/Water/WaterInterface.hlsl");
    crestSprayShader = resources.Shaders().Load("Assets/Shaders/Water/WaterCrestSpray.hlsl");
    // 波の裏側とチャンク順で水面を上塗りしないよう、本描画は深度を書く。
    waterPSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::ALPHA_BLEND, DepthMode::DEPTH_ON});
    wireframePSO = resources.Pipelines().Create({RasterizerMode::WIREFRAME_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    selectionPSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    mediumAtlasPSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    interfacePSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    crestSprayPSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::ALPHA_BLEND, DepthMode::DEPTH_READ});
    cameraCB = resources.Buffers().CreateConstant(sizeof(WaterCameraCB));
    waterCB = resources.Buffers().CreateConstant(sizeof(WaterCB));
    effectCB = resources.Buffers().CreateConstant(sizeof(WaterEffectParams));
    mediumCaptureCB = resources.Buffers().CreateConstant(sizeof(math::Vector4));
    zoneAppearanceCB = resources.Buffers().CreateConstant(sizeof(WaterMaterialBlendTarget) * 32);
    geometrySelection = std::make_unique<GpuGeometrySelection>();
    const uint8_t blackPixel[4] = {0, 0, 0, 255};
    const uint8_t ripplePixel[4] = {128, 128, 128, 255};
    black = resources.Textures().Create(blackPixel, 1, 1);
    neutralRipple = resources.Textures().Create(ripplePixel, 1, 1);
}

WaterDrawResources& GetWaterDrawResources(ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<WaterDrawResources>();
}

bool WaterDrawResources::IsDefaultAppearance(ResourceManager& resources, ResourceHandle<ShaderTag> appearance)
{
    if (appearance == waterShader) {
        return true;
    }
    const uint64_t shaderVersion = resources.Shaders().Version();
    if (appearanceShaderVersion != shaderVersion) {
        appearanceShaderVersion = shaderVersion;
        defaultWaterAppearances.clear();
    }
    const uint64_t key = (static_cast<uint64_t>(appearance.gen) << 32) | appearance.id;
    const auto [cached, inserted] = defaultWaterAppearances.try_emplace(key, false);
    if (!inserted) {
        return cached->second;
    }

    const auto* shader = resources.Get(appearance);
    const auto* standard = resources.Get(waterShader);
    if (!shader || !standard) {
        return false;
    }
    std::error_code error;
    cached->second = shader->GetPath() == standard->GetPath() || std::filesystem::equivalent(
        ResolveShaderFilePath(util::StringUtils::ToWide(shader->GetPath())),
        ResolveShaderFilePath(util::StringUtils::ToWide(standard->GetPath())), error);
    return cached->second;
}

void WaterDrawResources::UpdateCamera(RenderPassContext& ctx, const Camera* cameraOverride) const
{
    const Camera& camera = cameraOverride ? *cameraOverride : ctx.camera;
    WaterCameraCB data{};
    data.view = camera.GetViewMatrix();
    data.projection = MakeJitteredProjection(camera, cameraOverride ? 0.0f : ctx.taaJitterNdcX,
        cameraOverride ? 0.0f : ctx.taaJitterNdcY);
    data.viewProjection = data.projection * data.view;
    if (cameraOverride && camera.m_projection == ProjectionMode::Orthographic) {
        // 広域 atlas の正常な平行投影も determinant は小さい。対角投影を解析的に反転し、一般逆行列の特異判定を避ける。
        auto inverseProjection = data.projection;
        for (int axis = 0; axis < 3; ++axis) {
            inverseProjection.m[axis][axis] = 1.0f / data.projection.m[axis][axis];
            inverseProjection.m[axis][3] = -data.projection.m[axis][3] * inverseProjection.m[axis][axis];
        }
        data.invViewProjection = math::Matrix4::Inverse(data.view) * inverseProjection;
    } else {
        data.invViewProjection = math::Matrix4::Inverse(data.viewProjection);
    }
    data.cameraPos = camera.m_position;
    data.nearZ = camera.m_near;
    data.farZ = camera.m_far;
    data.isOrthographic = camera.m_projection == ProjectionMode::Orthographic ? 1.0f : 0.0f;

    // 別カメラで描くときはメインビューの画面空間反射と診断表示を適用しない。
    if (!cameraOverride) {
        data.waterSsrEnabled = ctx.isDeferred && ctx.settings.ssr.enabled ? 1.0f : 0.0f;
        if (ctx.settings.IsWireframe()) {
            data.wireframeMode = ctx.settings.IsUnlit() ? 2.0f : 1.0f;
        }
    }

    ctx.resources.Update(cameraCB, &data, sizeof(data));
}

void WaterDrawResources::RequestSurfacePipeline(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state, ResourceHandle<RenderTargetTag> target)
{
    if (!target.IsValid()) {
        return;
    }
    RequestDrawPipeline(sink, shader, state, target);
    if (ctx.settings.rasterGeometryMode == RasterGeometryMode::TRIANGLE_STRIP) {
        PipelineRequest strip;
        strip.shader = shader;
        strip.pipelineState = state;
        strip.target = target;
        strip.topology = PrimitiveTopology::TRIANGLE_STRIP;
        sink.Add(strip);
    }
}

bool WaterMediumPipelineResourcesReady(renderer::ResourceManager& resources)
{
    const auto& handles = GetWaterDrawResources(resources);
    return handles.mediumAtlasShader.IsValid() && handles.mediumAtlasPSO.IsValid()
        && handles.interfaceShader.IsValid() && handles.interfacePSO.IsValid();
}
}
