/// @file    SkyResources.cpp
/// @brief   SkyResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/AtmosphereConstantsCB.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <cmath>
#include <vector>

namespace fbzz::renderer {
namespace {
std::unique_ptr<Mesh> CreateSkyMesh(ResourceManager& resources)
{
    // 空を描くための球 (スカイドーム) のメッシュを作る関数。緯度方向と経度方向に分割した頂点を並べ、三角形で結ぶ。半径は 0.5。
    // 球の経度方向の分割数 (32)。緯度方向はその半分の 16 リングに分ける。
    constexpr int segments = 32;
    std::vector<Vertex>   verts;
    std::vector<uint32_t> idx;

    int rings = segments / 2;

    // リング (緯度の輪) ごとに、頂点を一周ぶん作る。
    for (int r = 0; r <= rings; ++r) {
        // 0 → π
        float phi    = math::PI * r / rings;
        float sinPhi = std::sin(phi);
        float cosPhi = std::cos(phi);

        for (int s = 0; s <= segments; ++s) {
            // 0 → 2π
            float theta    = math::TWO_PI * s / segments;
            float sinTheta = std::sin(theta);
            float cosTheta = std::cos(theta);

            // 球の表面の方向。法線 (n)、接線 (t)、位置 (n x 0.5)、UV をそろえて頂点にする。
            math::Vector3 n = { sinPhi * cosTheta, cosPhi, sinPhi * sinTheta };
            // tangent = dPos/dTheta 方向 (正規化)
            math::Vector3 t = { -sinTheta, 0.0f, cosTheta };
            verts.push_back({
                .position = { n.x * 0.5f, n.y * 0.5f, n.z * 0.5f },
                .normal   = n,
                .tangent  = t,
                .uv       = { static_cast<float>(s) / segments, static_cast<float>(r) / rings }
            });
        }
    }

    // 隣り合うリングの頂点を結び、四角形を 2 つの三角形に分けてインデックスを作る。
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < segments; ++s) {
            uint32_t a = r       * (segments + 1) + s;
            uint32_t b = (r + 1) * (segments + 1) + s;
            idx.push_back(a);
            idx.push_back(a + 1);
            idx.push_back(b);
            idx.push_back(b);
            idx.push_back(a + 1);
            idx.push_back(b + 1);
        }
    }

    // 頂点・インデックスのバッファーを GPU に作り、CPU 側にも頂点とインデックスの写しを持たせ、境界を計算する。
    auto mesh = std::make_unique<Mesh>();
    if (!mesh) {
        return nullptr;
    }
    mesh->vertexBuffer = resources.Buffers().CreateVertex(
        verts.data(), verts.size() * sizeof(Vertex), sizeof(Vertex));
    mesh->indexBuffer  = resources.Buffers().CreateIndex(idx.data(), static_cast<uint32_t>(idx.size()));
    mesh->vertexCount  = static_cast<uint32_t>(verts.size());
    mesh->indexCount   = static_cast<uint32_t>(idx.size());
    mesh->cpuVertices  = verts;
    mesh->cpuIndices   = idx;
    mesh->ComputeBounds();
    return mesh;
}
}

void SkyResources::CreateResources(ResourceManager& resources)
{
    // 空の描画に必要なシェーダー・メッシュ・描画先・定数バッファー・PSO を作る。初期化時に呼ばれる。
    iblBrdfBakeShader = resources.Shaders().Load("Assets/Shaders/PostProcess/AmbientOcclusion/BRDFIntegration.cs.hlsl");
    // BRDF LUT は 512x512 の定数テーブルで、解像度・シーンが変わっても内容は変わらない。
    // Manager の初期化時に一度だけ生成し、IBLBakePass でのみ書き込む。
    iblBrdfLut = resources.RenderTargets().CreateComputeTexture(512, 512);
    skydomeShader = resources.Shaders().Load("Assets/Shaders/Material/Sky/Skydome.hlsl");
    skyCloudCaptureShader = resources.Shaders().Load("Assets/Shaders/Material/Sky/SkyCloudCapture.hlsl");
    sunMoonShader = resources.Shaders().Load("Assets/Shaders/Material/Sky/SunMoon.hlsl");
    skydomeMesh = CreateSkyMesh(resources);

    // 空連動 IBL (環境システム Phase A): 空を焼くキューブマップ RT と、面ごとの view/proj 用 CB。
    // EnvironmentResources はフレームをまたいで保持し、SkyRenderer が変化した時だけ再キャプチャする。
    // リセット後の古い動的 IBL のハンドルは、ReleaseResources が environmentResources を既定値へ戻して捨てる。
    // 空を焼くキューブマップ 1 面の大きさ 128 x 128 px。後段で畳み込むため、細部は要らず、低解像度で足りる。
    constexpr uint32_t kSkyEnvCubeSize = 128;
    skyEnvCubeRT = resources.RenderTargets().CreateCubemap(kSkyEnvCubeSize, 1);
    skyCaptureFrameCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    atmCB = resources.Buffers().CreateConstant(sizeof(AtmosphereCB));
    // 空と太陽・月の PSO。カリングなし (球の内側から見るため両面を描く)、深度は空専用の設定 (DEPTH_SKY)。太陽・月は加算ブレンドにして、空へ光を足す。
    skydomePSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_SKY
    });
    sunMoonPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::ADDITIVE,
        renderer::DepthMode::DEPTH_SKY
    });
}

void SkyResources::ReleaseResources(ResourceManager& resources)
{
    // 作ったシェーダー・PSO・描画先・メッシュ・定数バッファーを解放する。
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    skydomeShader = {};
    skyCloudCaptureShader = {};
    sunMoonShader = {};
    ReleaseHandle(resources, skydomePSO);
    ReleaseHandle(resources, sunMoonPSO);
    ReleaseHandle(resources, skyEnvCubeRT);
    ReleaseHandle(resources, skyCaptureFrameCB);
    ReleaseHandle(resources, atmCB);
    ReleaseHandle(resources, iblBrdfLut);
    iblBrdfBakeShader = {};
    ReleaseHandle(resources, bakedBrdfTarget);
    if (skydomeMesh) {
        ReleaseHandle(resources, skydomeMesh->vertexBuffer);
        ReleaseHandle(resources, skydomeMesh->indexBuffer);
    }
    skydomeMesh.reset();
    // 動的 IBL のハンドルと dirty の状態を既定値へ戻す。次の描画で焼き直す。
    environmentResources = EnvironmentResources{};
}

void SkyResources::Bind(RenderPassHandles& handles) const
{
    // 描画パスが使うハンドルの置き場へ、ここで持っているリソースを渡す。
    handles.skyShader = skydomeShader;
    handles.skyCloudCaptureShader = skyCloudCaptureShader;
    handles.sunMoonShader = sunMoonShader;
    handles.skyPSO = skydomePSO;
    handles.sunMoonPSO = sunMoonPSO;
    handles.skyEnvCubeRT = skyEnvCubeRT;
    handles.skyCaptureFrameCB = skyCaptureFrameCB;
    handles.atmosphereCB = atmCB;
    handles.iblBrdfLut = iblBrdfLut;
    handles.iblBrdfBakeShader = iblBrdfBakeShader;
    if (skydomeMesh) {
        handles.skyVB         = skydomeMesh->vertexBuffer;
        handles.skyIB         = skydomeMesh->indexBuffer;
        handles.skyIndexCount = skydomeMesh->indexCount;
    }
}

} // namespace fbzz::renderer
