/// @file    DirectionalShadowBake.cpp
/// @brief   固定投影の方向ライト深度を生成し、最遠カスケードへ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Features/Pipeline/PipelineRequestSubmission.hpp>

#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <bit>
#include <cmath>
#include <utility>

namespace fbzz::renderer {
namespace {

/// ベイク (事前計算) するシャドウマップの 1 辺の最大画素数。大きすぎると保存データと GPU のメモリが膨らむため上限を決めている。
constexpr uint32_t kDirectionalShadowBakeMaxResolution = 4096;

bool ValidBakeBounds(const ShadowBounds& bounds)
{
    // ベイクする範囲 (中心と半径で表す球) が使える値かを調べる。
    // 範囲が有効で、座標と半径が有限の数 (NaN や無限大でない) で、半径が 1 以上ならば true。
    return bounds.valid && std::isfinite(bounds.center.x) && std::isfinite(bounds.center.y)
        && std::isfinite(bounds.center.z) && std::isfinite(bounds.radius) && bounds.radius >= 1.0f;
}

bool ValidBakeProjection(const ShadowCascade& cascade, const math::Vector3& center)
{
    // ベイク用に作ったカスケード (影を作る領域) の行列と範囲が妥当かを調べる。
    // 行列の全要素が有限で、範囲の中心が視錐台の中にあり、1 画素のワールドでの大きさが正であれば true。
    for (const auto& row : cascade.viewProjection.m) {
        for (float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    return cascade.frustum.Contains(center) && cascade.texelWorldSize > 0.0f
        && std::isfinite(cascade.texelWorldSize);
}

bool ValidBakeResolution(uint32_t resolution)
{
    // ベイクの解像度が 8 以上かつ上限以下かを調べる。
    return resolution >= 8u && resolution <= kDirectionalShadowBakeMaxResolution;
}

bool UnitBakeDirection(const math::Vector3& direction, math::Vector3& unit)
{
    // 光の向きを長さ 1 の向き (単位ベクトル) に直す。向きが 0 に近い、または数値が壊れているときは false。
    const float lengthSquared = direction.LengthSq();
    if (!std::isfinite(lengthSquared) || lengthSquared < 1.0e-12f) {
        return false;
    }
    unit = direction / std::sqrt(lengthSquared);
    return true;
}

bool PrepareCascadeToBakeClip(const math::Matrix4& bakeVP, const math::Matrix4& realtimeVP, math::Matrix4& transform)
{
    // リアルタイムの影 (最も遠いカスケード) の座標を、ベイクした深度テクスチャの座標へ変換する行列を作る。
    // 「リアルタイム影の領域を、ベイクの領域のどこに貼ればよいか」を表す。うまく変換できない形 (正射影でない・向きが違うなど) なら false。
    // クリップ空間 = 描画の最終座標で、x と y が -1〜1、z が 0〜1 の箱。
    // 正射影を前提とする。ワールドサイズの VP は行列式が小さいため、基底だけを逆変換する。
    // 正射影 (遠近感の無い投影) は、行列の最下行が (0, 0, 0, 1) になる。そうでなければ、この変換は使えない。
    if (realtimeVP.m[3][0] != 0.0f || realtimeVP.m[3][1] != 0.0f
        || realtimeVP.m[3][2] != 0.0f || realtimeVP.m[3][3] != 1.0f) {
        return false;
    }
    bool sameProjection = true;
    auto basis = math::Matrix4::Identity();
    auto clipToBasis = math::Matrix4::Identity();
    math::Vector3 axes[3];
    // 行列の各行から、軸の向きと拡大率を取り出し、クリップ空間からワールドへ戻す基底を作る。同時に、ベイクと同じ投影かも調べる。
    for (int row = 0; row < 3; ++row) {
        const auto& coefficients = realtimeVP.m[row];
        const math::Vector3 axis{coefficients[0], coefficients[1], coefficients[2]};
        const float scale = axis.Length();
        if (!std::isfinite(scale) || scale <= 0.0f || !std::isfinite(coefficients[3])) {
            return false;
        }
        axes[row] = axis / scale;
        basis.m[row][0] = axes[row].x;
        basis.m[row][1] = axes[row].y;
        basis.m[row][2] = axes[row].z;
        clipToBasis.m[row][row] = 1.0f / scale;
        clipToBasis.m[row][3] = -coefficients[3] / scale;
        for (int column = 0; column < 4; ++column) {
            sameProjection &= coefficients[column] == bakeVP.m[row][column];
        }
    }
    // ベイクと同じ投影なら、変換は不要 (単位行列)。
    if (sameProjection) {
        transform = math::Matrix4::Identity();
        return true;
    }
    // 3 つの軸が互いにほぼ直交していることを確かめる (行列式の絶対値が小さいと潰れた座標系)。
    const float determinant = math::Vector3::Dot(axes[0], math::Vector3::Cross(axes[1], axes[2]));
    if (!std::isfinite(determinant) || std::abs(determinant) < 0.5f) {
        return false;
    }
    // クリップ空間 -> ワールド -> ベイクのクリップ空間、の順に変換する行列を作る。
    const auto clipToWorld = math::Matrix4::Inverse(basis) * clipToBasis;
    auto cascadeToBake = bakeVP * clipToWorld;
    for (const auto& row : cascadeToBake.m) {
        for (float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    // 丸め誤差の余裕 (1e-4)。境界ぎりぎりの値を誤って範囲外と判定しないために使う。
    constexpr float kClipGuard = 1.0e-4f;
    // 平行な光線に限り、復元元の XY をまだ未知の深度と切り離せる。
    if (!(cascadeToBake.m[2][2] > 0.0f) || std::abs(cascadeToBake.m[0][2]) >= kClipGuard
        || std::abs(cascadeToBake.m[1][2]) >= kClipGuard) {
        return false;
    }
    cascadeToBake.m[0][2] = cascadeToBake.m[1][2] = 0.0f;
    // 元のカスケードの 8 つの角を変換して、ベイク側の範囲に完全に収まるかを確かめる。収まらなければ、一部が欠けてしまうので使わない。
    for (uint32_t index = 0; index < 8; ++index) {
        const float x = (index & 1u) != 0 ? 1.0f : -1.0f;
        const float y = (index & 2u) != 0 ? 1.0f : -1.0f;
        const float z = (index & 4u) != 0 ? 1.0f : 0.0f;
        const math::Vector4 clip{x, y, z, 1.0f};
        const auto world = clipToWorld * clip;
        const auto roundTrip = realtimeVP * world;
        if (!(std::abs(roundTrip.x - x) <= kClipGuard && std::abs(roundTrip.y - y) <= kClipGuard
            && std::abs(roundTrip.z - z) <= kClipGuard)) {
            return false;
        }
        const auto bakedClip = cascadeToBake * clip;
        // 境界に丸め余裕を残す。8 頂点の内包で元の最遠 CSM 全体を覆う。
        if (!(std::abs(bakedClip.x) < 1.0f - kClipGuard && std::abs(bakedClip.y) < 1.0f - kClipGuard
            && bakedClip.z > kClipGuard && bakedClip.z < 1.0f - kClipGuard)) {
            return false;
        }
    }
    transform = cascadeToBake;
    return true;
}

ShadowCascade MakeFixedBakeCascade(const ShadowBounds& bounds, const math::Vector3& direction,
    uint32_t resolution, float shadowBias)
{
    // ベイク用の固定カスケード (カメラに追従せず、範囲の中心を向いて動かない影の領域) を作る。
    // 光が来る向きに沿って範囲の中心の手前から見下ろす正射影を設定する。
    // 視点追従カスケードの中心移動と、光源側へ延びるキャスターの深度範囲を含む。
    const float radius = bounds.radius;
    // 光源側へ引く距離と、奥行きの範囲 (farPlane)。範囲の外にある影を落とす物 (キャスター) も含められるよう、半径より大きく取る。
    const float pullback = 2.0f * radius + 20.0f;
    const float farPlane = pullback + radius + 20.0f;
    // カメラの上方向。光が真上・真下を向くと、通常の上方向と平行になって向きが決まらないので、そのときだけ X 軸を使う。
    const math::Vector3 up = std::abs(direction.y) > 0.99f ? math::Vector3{1, 0, 0} : math::Vector3{0, 1, 0};
    ShadowCascade cascade;
    cascade.eyePos = bounds.center - direction * pullback;
    cascade.view = math::Matrix4::LookAt(cascade.eyePos, bounds.center, up);
    // 範囲全体 (±radius) を覆う正射影行列と、ビュー行列を掛けて、ワールドから影の座標への行列を作る。
    cascade.viewProjection = math::Matrix4::Orthographic(-radius, radius, -radius, radius, 1.0f, farPlane)
        * cascade.view;
    cascade.frustum = math::Frustum::FromViewProjection(cascade.viewProjection);
    cascade.viewportSize = resolution;
    // 影テクスチャの 1 画素がワールドで何メートルか、と、深度のバイアス (自己影を避けるための補正) を求める。
    cascade.texelWorldSize = (2.0f * radius) / static_cast<float>(resolution);
    cascade.biasNDC = (0.005f * shadowBias) / (farPlane - 1.0f);
    return cascade;
}

bool BakeLayerVisible(uint32_t layer, uint32_t mask)
{
    // 描画レイヤー (物を分類する番号 0〜31) が、カリングのマスクに含まれるかを調べる。
    return layer < 32 && (mask & (1u << layer)) != 0;
}

struct StaticDepthDraw {
    math::Matrix4 world;  ///< ワールド行列。
    ResourceHandle<BufferTag> vertices;  ///< 頂点バッファ。
    ResourceHandle<BufferTag> indices;  ///< インデックスバッファ。
    ResourceHandle<PipelineStateTag> pipeline;  ///< パイプライン状態。
    uint32_t indexCount;  ///< インデックス数。
};

bool CollectBakeDraws(ResourceManager& resources, const RenderInputs& scene, uint32_t mask, bool includeMeshes,
    std::vector<StaticDepthDraw>& draws)
{
    // ベイクで描く対象 (静的なメッシュと地形) を集めて draws へ詰める。
    // 何か 1 つでも異常なデータ (壊れたバッファなど) があれば false を返し、ベイク全体をやめる。
    // 地形に使う PSO (不透明・片面描画) を用意する。
    const auto terrainPipeline = GetOrCreateMaterialPSO(resources, BlendMode::OPAQUE_BLEND, false, 0, 0.0f, false);
    if (!terrainPipeline.IsValid()) {
        return false;
    }
    // 描画 1 件を追加するラムダ。頂点・インデックスのバッファが生きていて、書き込み用でなく、サイズが足りるかを確かめる。
    const auto append = [&](const math::Matrix4& world, ResourceHandle<BufferTag> vb,
                            ResourceHandle<BufferTag> ib, ResourceHandle<PipelineStateTag> pipeline, uint32_t count) {
        BufferResourceMetadata vertices;
        BufferResourceMetadata indices;
        if (!pipeline.IsValid() || !resources.Buffers().GetMetadata(vb, vertices) || !vertices.live || vertices.gpuWritable
            || !resources.Buffers().GetMetadata(ib, indices) || !indices.live || !indices.indexBuffer
            || static_cast<uint64_t>(count) * sizeof(uint32_t) > indices.sizeBytes) {
            return false;
        }
        draws.push_back({world, vb, ib, pipeline, count});
        return true;
    };
    // メッシュを含める設定のとき、静的で、レイヤーが対象のオブジェクトの各アイテムを集める。
    if (includeMeshes) {
        for (const auto& object : scene.Objects()) {
            if (!object.shadowBakeStatic || !BakeLayerVisible(object.layer, mask)) {
                continue;
            }
            if (object.firstItem > scene.items.size() || object.itemCount > scene.items.size() - object.firstItem) {
                return false;
            }
            for (size_t index = object.firstItem; index < static_cast<size_t>(object.firstItem) + object.itemCount; ++index) {
                const auto& item = scene.items[index];
                if (!IsDirectionalShadowBakeMesh(object, item)) {
                    continue;
                }
                const auto& material = item.material;
                const auto pipeline = GetOrCreateMaterialPSO(resources, BlendMode::OPAQUE_BLEND, material.doubleSided,
                    material.depthBias, material.depthBiasSlope, false);
                if (!append(object.world, item.Geometry().vertexBuffer, item.Geometry().indexBuffer, pipeline, item.Geometry().indexCount)) {
                    return false;
                }
            }
        }
    }
    // 地形のパッチ (地形を分けた小さな区画) の最も詳細な LOD (距離に応じた詳細度) のメッシュを集める。
    for (const auto& terrain : scene.View().terrains) {
        if (!IsDirectionalShadowBakeTerrain(terrain) || !BakeLayerVisible(terrain.layer, mask)) {
            continue;
        }
        for (const auto& patch : terrain.patches) {
            // ビューの距離や投影サイズに依存しない正本の穴と高さを使う。
            if (patch.indexCountLOD[0] && !append(terrain.constants.worldMatrix, patch.vertexBuffer,
                patch.indexBufferLOD[0], terrainPipeline, patch.indexCountLOD[0])) {
                return false;
            }
        }
    }
    return !draws.empty();
}

bool EncodeBakeDepth(const std::vector<float>& rgba, size_t pixelCount, std::vector<uint8_t>& packed)
{
    // 読み戻した深度 (RGBA の float) を、保存用のバイト列へ詰め直す。深度 1 つ = 4 バイト (float のビット列を並べる)。
    // 範囲外の値や、書き込まれていない画素 (アルファが 1 でない) があれば失敗。1 画素でも深度を持てば (影を落とす物があれば) 成功。
    if (rgba.size() != pixelCount * 4) {
        return false;
    }
    packed.resize(rgba.size());
    bool covered = false;
    for (size_t index = 0; index < rgba.size(); index += 4) {
        const float depth = rgba[index];
        // Alpha は転写済みであることの証明。深度を持たない clear だけでは成功しない。
        if (!std::isfinite(depth) || depth < 0.0f || depth > 1.0f || rgba[index + 3] != 1.0f) {
            return false;
        }
        covered |= depth < 1.0f;
        const auto bits = std::bit_cast<uint32_t>(depth);
        for (unsigned channel = 0; channel < 4; ++channel) {
            packed[index + channel] = static_cast<uint8_t>((bits >> (8u * channel)) & 0xFFu);
        }
    }
    return covered;
}

} // namespace

bool IsDirectionalShadowBakeMesh(const RenderObject& object, const RenderMeshItem& item)
{
    // このメッシュをベイクの対象にしてよいかを判定する。
    // 動かない・影を落とす・スキニング (骨による変形) や風で揺れない・不透明、など、「いつ見ても同じ深度になる」物だけを対象にする。
    return object.shadowBakeStatic && object.castShadows && object.colorEligible && object.lodVisible
        && !object.skinned && !object.lodSelectionCameraIndependent && object.lodDither == 0.0f
        && object.leafWindBoundsPadding == 0.0f && item.visible && item.Geometry().indexCount > 0
        && item.Geometry().vertexBuffer.IsValid() && item.Geometry().indexBuffer.IsValid() && !item.Geometry().deformedVertexBuffer.IsValid()
        && item.Geometry().vertexPositionOffset == 0 && !item.Geometry().preparedSkinning && item.material.valid
        && item.material.shaderCapabilities.vertex == ShaderVertexContract::STANDARD_SURFACE
        && IsOpaqueBlend(item.material.capabilities.blend) && item.material.alphaCutoff == 0.0f;
}

bool IsDirectionalShadowBakeTerrain(const RenderTerrainInput& terrain)
{
    // 地形が静的なベイクの対象かを判定する。
    return terrain.shadowBakeStatic;
}

bool DirectionalShadowBakeIncludesMeshes(const ShadowBounds& coverage, uint32_t resolution)
{
    // ベイクにメッシュを含めるかを判定する。範囲が広すぎて 1 画素が粗くなる (メッシュを描くと細かい物が潰れる) ときは、地形だけにする。
    // 目安は、1 画素が 1 メートル以内に収まるかどうか。
    constexpr float kMaxMeshTexelWorldSize = 1.0f;
    return ValidBakeBounds(coverage) && ValidBakeResolution(resolution)
        && coverage.radius <= 0.5f * kMaxMeshTexelWorldSize * static_cast<float>(resolution);
}

bool BakeDirectionalStaticShadow(IRenderer& renderer, ResourceManager& resources, const RenderInputs& scene,
    const ShadowBounds& coverage, const math::Vector3& direction, uint32_t resolution, uint32_t cullingMask,
    DirectionalShadowBakeData& out)
{
    // 方向ライト (太陽など) の影を、動かない物だけで事前に 1 回描いて保存用データにする。
    // 画面にどう効くか: 遠景の静的な影をリアルタイムで毎フレーム描かずに済み、負荷が下がる。
    // 手順: (1) 入力の検証、(2) 固定カスケードの作成、(3) 描く対象の収集、(4) 深度を描く、(5) 深度を色として別のテクスチャへ写す、(6) CPU に読み戻して保存用に詰める。
    // 呼ばれる時期: ベイクの操作が行われたとき (毎フレームではない)。成功したら out に結果を書いて true。
    FBZZ_PROFILE_SCOPE("DirectionalShadowBake::Generate");
    // 入力 (範囲・解像度・マスク・向き) が正しいか確かめ、向きを単位ベクトルにする。
    math::Vector3 unit;
    if (!ValidBakeBounds(coverage) || !ValidBakeResolution(resolution) || cullingMask == 0
        || !UnitBakeDirection(direction, unit)) {
        return false;
    }
    // ベイク用の固定カスケードを作り、行列が妥当かを調べる。
    const auto cascade = MakeFixedBakeCascade(coverage, unit, resolution, 1.0f);
    if (!ValidBakeProjection(cascade, coverage.center)) {
        return false;
    }
    // 描く対象を集める。メッシュを含めるかは範囲の広さで決まる。
    std::vector<StaticDepthDraw> draws;
    if (!CollectBakeDraws(resources, scene, cullingMask, DirectionalShadowBakeIncludesMeshes(coverage, resolution), draws)) {
        return false;
    }

    // 深度を描くシェーダーと、深度を色として取り出すシェーダーを読み込む。
    const auto shadowShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/ShadowMap.hlsl");
    const auto extractShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/BakedDepthExtract.hlsl");
    if (!shadowShader.IsValid() || !extractShader.IsValid()) {
        return false;
    }
    // 作業用の資源を作る。depth: 深度だけを持つ描画先 (影の元になる)。extract: 深度を色の値として書き出す 1 枚 (RGBA32F は 32 ビット浮動小数 4 成分で、深度の値を欠けなく保てる)。
    // 定数バッファ 2 つ (カメラ用、オブジェクトごと用) と、深度なしの PSO も作る。
    const auto depth = resources.RenderTargets().Create(resolution, resolution, {0, Format::RGBA16F, true, false});
    const auto extract = resources.RenderTargets().Create(resolution, resolution, {1, Format::RGBA32F, false, false});
    const auto frameCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    const auto objectCB = resources.Buffers().CreateConstant(sizeof(PerObjectCB));
    const auto extractPipeline = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL,
        BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_OFF});
    const auto depthTexture = depth.IsValid() ? resources.RenderTargets().GetDepthTexture(depth) : ResourceHandle<TextureTag>{};

    std::vector<float> rgba;
    uint32_t width = 0, height = 0;
    bool captured = false;
    // 資源が全部作れたときだけ、描画と読み戻しを行う。
    if (depthTexture.IsValid() && extract.IsValid() && frameCB.IsValid() && objectCB.IsValid() && extractPipeline.IsValid()) {
        // カメラの定数: ベイクの投影・ビュー・視点の位置。正射影であることをシェーダーへ伝える。
        PerFrameCB frame{};
        frame.viewProjection = cascade.viewProjection;
        frame.view = cascade.view;
        frame.cameraPos = cascade.eyePos;
        frame.isOrthographic = 1.0f;
        // 描画フレームを始める (この関数だけで完結する、小さなオフスクリーンの描画)。
        renderer.BeginFrame();

        // 撮影の入口で、ベイクの深度描画と抽出に使う PSO を集め、最初の描画の前に作らせる。
        // 使う PSO を先に集め、最初の描画の前にまとめて作らせる。
        PipelineRequestSink requests;
        for (const auto& input : draws) {
            PipelineRequest depthRequest;
            depthRequest.shader = shadowShader;
            depthRequest.pipelineState = input.pipeline;
            depthRequest.target = depth;
            requests.Add(depthRequest);
        }
        PipelineRequest extractRequest;
        extractRequest.shader = extractShader;
        extractRequest.pipelineState = extractPipeline;
        extractRequest.target = extract;
        requests.Add(extractRequest);
        SubmitPipelineRequests(renderer, resources, requests);

        // 描画先を深度用の資源に切り替えて深度を最も遠い値にリセットし、カメラの定数を書き込む。
        renderer.SetRenderTarget(depth, resources);
        renderer.ClearDepth();
        resources.Update(frameCB, &frame, sizeof(frame));

        // 集めた描画を順に実行する。1 件ごとにワールド行列を更新して、頂点・インデックスを設定して描く。
        DrawCall draw;
        draw.shader = shadowShader;
        draw.constantBuffers[cb::CAMERA] = frameCB;
        draw.constantBuffers[cb::OBJECT] = objectCB;
        for (const auto& input : draws) {
            PerObjectCB object{};
            object.world = input.world;
            resources.Update(objectCB, &object, sizeof(object));
            draw.vertexBuffer = input.vertices;
            draw.indexBuffer = input.indices;
            draw.indexCount = input.indexCount;
            draw.pipelineState = input.pipeline;
            renderer.Submit(draw, resources);
        }
        // 深度テクスチャは、そのままでは CPU へ読み戻せないので、深度を読んで色として書き出す全画面描画で別のテクスチャへ写す。
        /// @see D3D12 CopyTextureRegion の深度コピー制約 https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-copytextureregion
        renderer.SetRenderTarget(extract, resources);
        renderer.Clear({0, 0, 0, 0});
        DrawCall copy;
        copy.shader = extractShader;
        copy.pipelineState = extractPipeline;
        copy.vertexCount = 3;
        copy.textures[srv::BAKED_DEPTH] = depthTexture;
        renderer.Submit(copy, resources);
        renderer.SetRenderTarget({}, resources);
        renderer.EndFrame();
        // 描画の完了を待って、extract の中身を CPU のメモリへ読み戻す (GPU から CPU へ読み取る、遅い操作。ベイクのときだけ使う)。
        captured = renderer.CaptureRenderTargetToLinearRGBA(extract, resources, rgba, width, height);
    }
    // 作業用に作った資源をすべて解放する。
    if (extractPipeline.IsValid()) {
        resources.Release(extractPipeline);
    }
    if (objectCB.IsValid()) {
        resources.Release(objectCB);
    }
    if (frameCB.IsValid()) {
        resources.Release(frameCB);
    }
    if (extract.IsValid()) {
        resources.Release(extract);
    }
    if (depth.IsValid()) {
        resources.Release(depth);
    }

    // 読み戻した結果を検証し、保存用のバイト列へ詰める。失敗したら何も書かずに false を返す。
    DirectionalShadowBakeData result{unit, coverage, resolution, cullingMask, {}};
    if (!captured || width != resolution || height != resolution
        || !EncodeBakeDepth(rgba, static_cast<size_t>(resolution) * resolution, result.depthRgba)) {
        return false;
    }
    out = std::move(result);
    return true;
}

ResourceHandle<TextureTag> UploadDirectionalShadowBake(ResourceManager& resources,
    const DirectionalShadowBakeData& data)
{
    // 保存済みのベイクデータ (バイト列) を GPU のテクスチャへ戻す。
    // 呼ばれる時期: ベイクデータを読み込んだとき。データが壊れている (サイズ違い・範囲外の深度・影が 1 つも無い) ときは無効なハンドルを返す。
    if (!ValidBakeResolution(data.resolution) || data.depthRgba.size() != static_cast<size_t>(data.resolution) * data.resolution * 4) {
        return {};
    }
    bool covered = false;
    // 4 バイトを float に復元し、深度として妥当 (有限で 0〜1) かを全画素で確かめる。
    for (size_t index = 0; index < data.depthRgba.size(); index += 4) {
        uint32_t bits = 0;
        for (unsigned channel = 0; channel < 4; ++channel) {
            bits |= static_cast<uint32_t>(data.depthRgba[index + channel]) << (8u * channel);
        }
        const float depth = std::bit_cast<float>(bits);
        if (!std::isfinite(depth) || depth < 0.0f || depth > 1.0f) {
            return {};
        }
        covered |= depth < 1.0f;
    }
    if (!covered) {
        return {};
    }
    return resources.Textures().Create(data.depthRgba.data(), data.resolution, data.resolution);
}

bool PrepareDirectionalShadowBakeView(ResourceManager& resources, const DirectionalShadowBakeData& data,
    ResourceHandle<TextureTag> texture, const ShadowBounds& currentBounds, const math::Vector3& currentDirection,
    uint32_t cullingMask, float shadowBias, const PreparedShadows& shadows, DirectionalShadowBakeView& out)
{
    // ベイクした影を、今のフレームのカスケード影へ重ねて使えるかを判定し、使うためのデータ (out) を作る。
    // 使えない条件の例: カスケード数が合わない、現在の範囲がベイクの範囲に収まらない、光の向きが変わった、深度テクスチャの大きさが違う。
    // 呼ばれる時期: 影を描く準備のとき、フレームごと。
    if (shadows.count < 2 || shadows.count > kMaxShadowCascades || cullingMask != data.cullingMask
        || !ValidBakeBounds(data.coverage) || !ValidBakeBounds(currentBounds)
        || !ValidBakeResolution(data.resolution) || !std::isfinite(shadowBias)) {
        return false;
    }
    // 現在の影の範囲が、ベイクした範囲の内側に収まっているかを調べる (はみ出すとベイクの無い場所を参照してしまう)。
    const float centerDistance = (currentBounds.center - data.coverage.center).Length();
    if (!std::isfinite(centerDistance) || centerDistance + currentBounds.radius > data.coverage.radius) {
        return false;
    }
    math::Vector3 live;
    math::Vector3 baked;
    if (!UnitBakeDirection(currentDirection, live) || !UnitBakeDirection(data.lightDirection, baked)
        || (live - baked).LengthSq() > 1.0e-12f) {
        return false;
    }

    // 最も遠いカスケード (far) と、ベイクの深度テクスチャが、使える状態かを調べる。
    const auto& far = shadows.cascades[shadows.count - 1];
    const auto* depth = resources.Get(texture);
    if (!depth || far.viewportSize == 0 || !std::isfinite(far.texelWorldSize) || far.texelWorldSize <= 0.0f
        || depth->GetWidth() != data.resolution
        || depth->GetHeight() != data.resolution) {
        return false;
    }
    // ベイクの深度を影の計算へ復元するシェーダーと PSO を用意する。
    const auto restoreShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/BakedDepthRestore.hlsl");
    const auto restorePipeline = GetOrCreateMaterialPSO(resources, BlendMode::OPAQUE_BLEND, true, 0, 0.0f, false);
    if (!resources.Get(restoreShader) || !resources.Get(restorePipeline)) {
        return false;
    }

    // 保存済みの光の向きでベイク時と同じ投影を作り直し、最遠カスケードの座標をベイクの座標へ変換する行列を作る。
    // 保存した正規化ベクトルをそのまま再使用してベイク時と同じ投影にする。
    if ((data.lightDirection - baked).LengthSq() > 1.0e-12f) {
        return false;
    }
    const auto fixed = MakeFixedBakeCascade(data.coverage, data.lightDirection, data.resolution, shadowBias);
    math::Matrix4 cascadeToBakeClip;
    if (!ValidBakeProjection(fixed, data.coverage.center)
        || !PrepareCascadeToBakeClip(fixed.viewProjection, far.viewProjection, cascadeToBakeClip)) {
        return false;
    }

    // ベイクの方が荒い (1 画素が大きい) ときは、深度の連続した面だけをなめらかに補間するための上限と、バイアス (補正) を計算する。
    // 細かさが同じか、ベイクの方が細かいときは補間しない (0)。
    const bool coarserSource = fixed.texelWorldSize > far.texelWorldSize;
    const auto& depthRow = fixed.viewProjection.m[2];
    const float depthPerMeter = math::Vector3{depthRow[0], depthRow[1], depthRow[2]}.Length();
    // 粗い連続面だけを補間し、PCF の投影と受け側バイアスは元の CSM に保つ。
    const float maxSmoothDepthStep = coarserSource ? 8.0f * fixed.texelWorldSize * depthPerMeter : 0.0f;
    const float sourceDepthBias = coarserSource ? 0.02f * (fixed.texelWorldSize - far.texelWorldSize) * depthPerMeter : 0.0f;
    out = {texture, restoreShader, restorePipeline, cascadeToBakeClip, maxSmoothDepthStep, sourceDepthBias,
        DirectionalShadowBakeIncludesMeshes(data.coverage, data.resolution)};
    return true;
}

} // namespace fbzz::renderer
