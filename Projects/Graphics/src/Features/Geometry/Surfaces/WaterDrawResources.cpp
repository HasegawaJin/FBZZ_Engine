/// @file    WaterDrawResources.cpp
/// @brief   水面描画パス群が共有する GPU 資源の作成・解放と、カメラ定数の更新・標準シェーダー判定・描画先ごとの PSO 要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterMediumResources.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/WaterConstantsCB.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Core/Util/StringUtils.hpp>
#include <filesystem>
#include <system_error>
namespace fbzz::renderer {
void WaterDrawResources::ReleaseResources(ResourceManager& resources)
{
    // 水面の描画に使った定数バッファ・PSO・テクスチャ・動的バッファを手放す。描画システムの終了時やデバイス再作成の前に呼ばれ、次回の作り直しに備えて内部の状態も初期化する。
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
    // 水面の描画に使うシェーダー・PSO・定数バッファ・小さなテクスチャを作る。描画システムの初期化時に 1 回呼ばれる。
    waterShader = resources.Shaders().Load("Assets/Shaders/Water/Water.hlsl");
    selectionShader = resources.Shaders().Load("Assets/Shaders/Water/WaterSelection.hlsl");
    copyColorShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    depthCopyShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    mediumAtlasShader = resources.Shaders().Load("Assets/Shaders/Water/WaterMediumAtlas.hlsl");
    interfaceShader = resources.Shaders().Load("Assets/Shaders/Water/WaterInterface.hlsl");
    crestSprayShader = resources.Shaders().Load("Assets/Shaders/Water/WaterCrestSpray.hlsl");
    // 波の裏側とチャンク順で水面を上塗りしないよう、本描画は深度を書く。
    // PSO は用途ごとに作る。水面の本描画は、両面描画・アルファブレンド (半透明) で、深度を書く。
    waterPSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::ALPHA_BLEND, DepthMode::DEPTH_ON});
    wireframePSO = resources.Pipelines().Create({RasterizerMode::WIREFRAME_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    selectionPSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    mediumAtlasPSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    interfacePSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    // 波頭のしぶきは、半透明で、深度は読むだけ (書かない)。しぶき同士が深度で隠し合わないようにするため。
    crestSprayPSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::ALPHA_BLEND, DepthMode::DEPTH_READ});
    // 定数バッファ (シェーダーへ渡す小さな引数置き場) を作る。zoneAppearanceCB は、水域ごとの見た目の設定を 32 件ぶん持てる大きさ。
    cameraCB = resources.Buffers().CreateConstant(sizeof(WaterCameraCB));
    waterCB = resources.Buffers().CreateConstant(sizeof(WaterCB));
    effectCB = resources.Buffers().CreateConstant(sizeof(WaterEffectParams));
    mediumCaptureCB = resources.Buffers().CreateConstant(sizeof(math::Vector4));
    zoneAppearanceCB = resources.Buffers().CreateConstant(sizeof(WaterMaterialBlendTarget) * 32);
    geometrySelection = std::make_unique<GpuGeometrySelection>();
    // 1 画素だけのテクスチャを 2 つ作る。黒は、水の泡などが無いときの代わり。(128,128,128) は、さざ波が無いとき (法線が真上のまま) の代わり。
    const uint8_t blackPixel[4] = {0, 0, 0, 255};
    const uint8_t ripplePixel[4] = {128, 128, 128, 255};
    black = resources.Textures().Create(blackPixel, 1, 1);
    neutralRipple = resources.Textures().Create(ripplePixel, 1, 1);
}

WaterDrawResources& GetWaterDrawResources(ResourceManager& resources)
{
    // 水面の描画資源の持ち主を取り出す。無ければここで作られる。
    return resources.Lifetime().AcquireOwnedSystem<WaterDrawResources>();
}

bool WaterDrawResources::IsDefaultAppearance(ResourceManager& resources, ResourceHandle<ShaderTag> appearance)
{
    // 指定のシェーダーが、標準の水面シェーダーと同じ物 (ファイルが同じ) かを返す。標準なら、材質ごとの特別な処理を省ける。
    // シェーダーのパス名の比較は少し重いので、結果をキャッシュし、シェーダーが再読み込みされたときだけ作り直す。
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

void WaterDrawResources::UpdateCamera(const RenderViewInputs& ctx, const Camera* cameraOverride) const
{
    // 水面のシェーダーに渡すカメラの定数 (ビュー・射影行列、逆行列、位置、クリップ距離など) を作って書き込む。メインのカメラとは別のカメラ (広域の媒質アトラスなど) を渡すこともできる。
    const Camera& camera = cameraOverride ? *cameraOverride : ctx.camera;
    WaterCameraCB data{};
    data.view = camera.GetViewMatrix();
    // 別カメラのときは TAA のジッターを付けない。付けると、別カメラで描いた画像が毎フレームずれてしまうため。
    data.projection = MakeJitteredProjection(camera, cameraOverride ? 0.0f : ctx.taaJitterNdcX,
        cameraOverride ? 0.0f : ctx.taaJitterNdcY);
    data.viewProjection = data.projection * data.view;
    // 平行投影 (遠近感の無い投影) の逆行列は、対角成分を直接逆数にして求める。広い範囲を覆う平行投影は行列式が小さくなり、一般の逆行列の計算が「特異 (逆行列なし)」と誤判定するのを避けるため。
    if (cameraOverride && IsOrthographicProjection(camera.m_projection)) {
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
    data.isOrthographic = GetProjectionModeTraits(camera.m_projection).shaderFlag;

    // 別カメラで描くときはメインビューの画面空間反射と診断表示を適用しない。
    // 別カメラのときは、メインの画面の反射 (SSR: 画面に映っている物だけを使う反射) と診断表示を使わない。
    if (!cameraOverride) {
        data.waterSsrEnabled = ctx.isDeferred && ctx.settings.ssr.enabled ? 1.0f : 0.0f;
        if (ctx.settings.IsWireframe()) {
            data.wireframeMode = ctx.settings.IsUnlit() ? 2.0f : 1.0f;
        }
    }

    ctx.resources.Update(cameraCB, &data, sizeof(data));
}

void WaterDrawResources::RequestSurfacePipeline(PipelineRequestSink& sink, const RenderViewInputs& ctx,
    ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state, ResourceHandle<RenderTargetTag> target)
{
    // 水面を描く PSO を要求する。ストリップ描画の設定のときは、トライアングルストリップ用の PSO も要求する。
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
    // 水中の媒質 (水の濁りなどを持つ領域) の描画に必要なシェーダーと PSO が、すべて作られているかを返す。
    const auto& handles = GetWaterDrawResources(resources);
    return handles.mediumAtlasShader.IsValid() && handles.mediumAtlasPSO.IsValid()
        && handles.interfaceShader.IsValid() && handles.interfacePSO.IsValid();
}
}
