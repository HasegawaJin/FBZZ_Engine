/// @file    LightProbeBakePass.cpp
/// @brief   Light Probe Volume の各プローブ位置で 6 面を描き、L2 球面調和へ射影して SH ボリュームへ書く。
/// @author  Hasegawa Jin
/// @date    2026-09-19
/// @note 1 プローブ = 6 面ぶんのシーン描画なので、probesPerFrame 個ずつ複数フレームへ分けて焼く。
/// @note 面は深度付きの 2D RT。キューブ RT は深度を持たず、壁の向こうの物体が描画順しだいで手前に出て空の遮蔽が崩れるため使わない。
/// @note 射影 CS は生のボリュームへ書き、膨張 CS が壁に埋まったプローブを周りで埋めて描画用ボリュームを作る。
/// @see Docs/design/light-probe-gi.md
#include "CubemapCapture.hpp"
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Features/Pipeline/PipelineRequestSubmission.hpp>
#include <Graphics/Frame/Capture/RenderProbeCapture.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Math/Scalar/MathUtils.hpp>
namespace fbzz::renderer {
namespace {
/// @brief LightProbeProject.cs.hlsl の b0。
/// @note LAYOUT: Assets/Shaders/IBL/LightProbeProject.cs.hlsl の LightProbeProjectConstants と一致させること。
struct LightProbeProjectCB {
    math::Matrix4 faceInvViewProj[6];  ///< キューブ 6 面のクリップ座標からワールドへの逆行列。
    math::Vector3 probePos;  ///< プローブの位置 (ワールド空間 [m])。
    uint32_t      faceSize;  ///< キューブ 1 面の一辺 [px]。
    uint32_t      probeCoord[3];  ///< プローブの格子座標。
    uint32_t      gridZ;  ///< 格子の Z 方向の分割数。
    float         skyRadianceLimit;  ///< 空の放射輝度の上限。
    float         surfaceRadianceLimit;  ///< 表面の放射輝度の上限。
    float         environmentMip;  ///< 環境マップを読む mip。
    uint32_t      hasEnvironment;  ///< 環境マップがあるか。
    float         deringing;  ///< リンギングを抑える強さ。
    uint32_t      hasFacing;  ///< 面の向きの情報があるか。
    float         backfaceLimit;  ///< 裏面の寄与の上限。
    float         visibilityFar;  ///< 可視性を求める最大距離 [m]。
};
static_assert(sizeof(LightProbeProjectCB) == kLightProbeProjectCBSize,
              "LightProbeProjectCB must match LightProbeProjectConstants (448 bytes)");

/// @brief LightProbeDilate.cs.hlsl の b0。
/// @note LAYOUT: Assets/Shaders/IBL/LightProbeDilate.cs.hlsl の LightProbeDilateConstants と一致させること。
struct LightProbeDilateCB {
    uint32_t grid[3];  ///< ボリュームの格子数 (X, Y, Z)。
    float    validLimit;  ///< 有効とみなす重みの下限。
};
static_assert(sizeof(LightProbeDilateCB) == kLightProbeDilateCBSize,
              "LightProbeDilateCB must match LightProbeDilateConstants (16 bytes)");

/// @note 面の色・深度・表裏を置く CS のスロット。LightProbeProject.cs.hlsl の LIGHT_PROBE_*_SLOT と一致させること。
/// ここから先の定数は、射影コンピュートシェーダー (CS) へ渡すテクスチャの置き場所 (SRV スロット番号) と、焼きの調整値。
/// SRV は「シェーダーが読み取る専用のリソースの見え方」で、スロット番号は HLSL 側の register と同じ番号にしておく必要がある。
constexpr uint32_t kFaceColorSlot   = srv::LIGHT_PROBE_FACE_COLOR;
constexpr uint32_t kFaceDepthSlot   = srv::LIGHT_PROBE_FACE_DEPTH;
constexpr uint32_t kEnvironmentSlot = srv::LIGHT_PROBE_ENVIRONMENT;
constexpr uint32_t kFaceFacingSlot  = srv::LIGHT_PROBE_FACE_FACING;
/// @note SH 係数 7 枚を Z 方向へ積む。LightProbeGI.hlsli の kLightProbeSHSlices と一致させること。
constexpr int kSHSlices = 7;

/// @note 空の輝度上限は IrradianceConvolution.cs.hlsl の DIFFUSE_RADIANCE_LIMIT と同じ値にする。箱の外 (キューブ) と中 (プローブ) で太陽ピークの扱いが違うと境目で明るさが段になる。
/// 空の明るさの上限 [放射輝度]。太陽の点のような極端に明るい画素 1 つで SH 全体が壊れる (リンギング) のを防ぐ。
constexpr float kSkyRadianceLimit     = 4.0f;
/// 物体表面の明るさの上限。空より大きな値にして、明るい表面は残しつつ異常値だけを切る。
constexpr float kSurfaceRadianceLimit = 64.0f;
/// @note 環境キューブは 1 段落として引く。32 px の面から見れば 0 段でも細部は拾えず、エイリアスだけが残る。
constexpr float kEnvironmentMip       = 1.0f;
/// @note 裏面が見える立体角の割合がこれを超えたら «形状の中» とみなす。開いた形状の縁を覗き込むだけなら 1 割程度に収まる。
constexpr float kBackfaceLimit        = 0.25f;
/// @note 膨張 CS がこれ以上の有効度を «有効» と扱う。
constexpr float kValidLimit           = 0.5f;
/// キューブ面を描くカメラのニアクリップ (近い側の描画打ち切り距離) とファークリップ (遠い側) [m]。ファーは可視性 (壁までの距離) を求める最大距離にも使う。
constexpr float kCaptureNear = 0.05f;
constexpr float kCaptureFar  = 300.0f;

math::Vector3 ProbePosition(const math::Vector3& boxMin, const math::Vector3& boxSize,
                            const std::array<int, 3>& grid, int x, int y, int z)
{
    // プローブの格子座標 (x, y, z) から、ワールド空間での位置を求める。
    // ボリュームの箱 (boxMin から boxSize) を格子数で等分し、各セルの中心へ置く。
    // i 番目のセルの中心が 0 から 1 のどこにあるかを返す。+0.5 でセルの端ではなく中心になる。
    const auto t = [](int i, int n) { return (static_cast<float>(i) + 0.5f) / static_cast<float>(n); };
    return { boxMin.x + boxSize.x * t(x, grid[0]), boxMin.y + boxSize.y * t(y, grid[1]),
             boxMin.z + boxSize.z * t(z, grid[2]) };
}

/// @brief 捕捉で描く 1 物体ぶん。
struct CaptureItem {
    const renderer::RenderObject* object;  ///< 描画するオブジェクト。
    const renderer::RenderMeshItem* mesh;  ///< 描画するメッシュ項目。
    const renderer::RenderMaterial* material;  ///< 材質。
    renderer::ResourceHandle<renderer::PipelineStateTag> pso;  ///< パイプライン状態。
};

/// @brief 視錐台に入る不透明・非スキンの MeshRenderer を集める。
/// @param[in] frustum 描く面の視錐台。nullptr なら視錐台で絞らず、全面で描き得る物体をすべて集める (PSO の要求用)。
/// @note 半透明・加算は «光を遮る面» ではないので焼かない。混ぜると炎や光の粒の色がそのまま環境光になる。
void CollectCaptureItems(const RenderViewInputs& ctx, const RenderLightProbeInput& volume, const math::Frustum* frustum,
                         std::vector<CaptureItem>& items)
{
    // プローブから見える物体を集める関数。frustum があれば視錐台 (カメラに映る範囲) に入るものだけ、無ければ全部を集める。
    // 前回の結果を捨てて作り直す。
    items.clear();
    const auto& input = SceneInput(ctx);
    for (const auto& object : input.Objects()) {
        // 次の物体は焼きの対象から外す。スキンメッシュ (骨で変形する物体)、色を描かない物体、このビューに映らない物体、
        // そして焼いているボリュームを持つ物体自身 (sourceIndex と sourceGeneration が一致するもの)。
        if (object.skinned || !object.colorEligible || !MatchesView(ctx, object) ||
            (object.sourceIndex == volume.sourceIndex && object.sourceGeneration == volume.sourceGeneration)) {
            continue;
        }
        // 物体を囲む球が視錐台と交わらなければ、この面には映らないので描かない。
        if (frustum && object.boundsRadius > 0.0f && !frustum->IntersectsSphere(object.boundsCenter, object.boundsRadius)) {
            continue;
        }
        // 物体が持つメッシュ項目 (サブメッシュ + 材質の組) を 1 つずつ調べる。
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            const auto& material = item.material;
            // 非表示・色ジオメトリ無し・材質が無効・シェーダー無し・不透明でない項目は焼かない。
            if (!item.slotVisible || !HasColorGeometry(item) || !material.valid || !material.shader.IsValid()
                || !IsOpaqueBlend(material.capabilities.blend)) {
                continue;
            }
            // 描く項目として登録する。PSO は材質の設定 (ブレンド・両面・深度バイアス) から取得または作成する。
            items.push_back({ &object, &item, &material,
                GetOrCreateMaterialPSO(ctx.resources, material.capabilities.blend,
                    material.doubleSided, material.depthBias, material.depthBiasSlope, renderer::MaterialFillMode::SOLID) });
        }
    }
}

void UpdateObjectCB(const RenderViewInputs& ctx, const renderer::RenderObject& go)
{
    // 1 物体ぶんの定数バッファー (ワールド行列と、法線変換用の逆転置行列) を更新する。描く直前に呼ぶ。
    PerObjectCB object{};
    object.world = go.world;
    // 法線は、拡大縮小があっても向きがずれないよう、ワールド行列の逆転置で変換する。
    object.worldInvTranspose = math::Matrix4::InverseTransposeAffine(object.world);
    ctx.resources.Update(ctx.handles.objectCB, &object, sizeof(object));
}

/// @brief 1 面ぶんのシーンを描く。有効判定が要るなら同じ物体を表裏だけの面へも描く。
/// @return この面の逆 ViewProjection (CS が画素の方向を復元するのに使う)。
math::Matrix4 RenderFace(const RenderViewInputs& ctx, const RenderLightProbeInput& volume,
                         const math::Vector3& position, uint32_t face,
                         renderer::ResourceHandle<renderer::TextureTag> probeInput,
                         std::vector<CaptureItem>& items)
{
    // プローブの 1 方向 (キューブの 1 面) を描く関数。プローブ位置から見た景色を、深度付きの 2D レンダーターゲットへ描く。
    // 描いた絵は、後で射影 CS が球面調和 (SH) へ圧縮する。
    auto& h = ctx.handles;
    auto& resources = ctx.resources;
    // この面のカメラの射影行列。縦横比 1 で、視野角は 90 度 (キューブの 1 面がちょうど 1/6 を覆う) の CUBEMAP_FACE_FOV_DEGREES を使う。
    const auto projection = math::Matrix4::Perspective(
        math::ToRad(CUBEMAP_FACE_FOV_DEGREES), 1.0f, kCaptureNear, kCaptureFar);
    // 面の向き (+X, -X など) に合わせたビュー・射影行列を作り、カメラ用定数バッファーへ書く。
    const auto frame = MakeCubemapFaceFrame(position, face, projection, kCaptureNear, kCaptureFar);
    resources.Update(h.lightProbeCaptureFrameCB, &frame, sizeof(frame));

    // このビュー射影から視錐台を作り、この面に映る物体だけに絞って集める。
    const auto frustum = math::Frustum::FromViewProjection(frame.viewProjection);
    CollectCaptureItems(ctx, volume, &frustum, items);

    // 描画先をこの面の RT に切り替える。
    ctx.commands.SetRenderTarget(volume.runtimeFaces[face], resources);
    // 深度もクリア値 1 へ戻る。CS はこの値のまま残った画素を «空» として環境キューブで埋める。
    // 色を 0 でクリアする。
    ctx.commands.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    // 集めた物体を 1 つずつ描く。
    for (const CaptureItem& item : items) {
        UpdateObjectCB(ctx, *item.object);
        renderer::DrawCall draw{};
        // メッシュの頂点・インデックスバッファーと、描画する数を DrawCall へ設定する。
        draw.vertexBuffer = item.mesh->Geometry().vertexBuffer;
        draw.indexBuffer = item.mesh->Geometry().indexBuffer;
        draw.indexCount = item.mesh->Geometry().indexCount;
        draw.vertexCount = item.mesh->Geometry().vertexCount;
        // 物体の材質のシェーダーと PSO (描画設定の一式) を指定する。
        draw.shader = item.material->shader;
        draw.pipelineState = item.pso;
        // 定数バッファーを割り当てる。カメラ (面ごとの行列)・物体・材質・ライト・拡張グラフィックスの各スロット。
        draw.constantBuffers[cb::CAMERA] = h.lightProbeCaptureFrameCB;
        draw.constantBuffers[cb::OBJECT] = h.objectCB;
        draw.constantBuffers[cb::MATERIAL] = item.material->paramsBuffer;
        draw.constantBuffers[cb::LIGHT] = h.lightCB;
        draw.constantBuffers[cb::ADVANCED_GRAPHICS] = h.lightProbeCaptureAdvancedCB;
        // 材質のテクスチャを最大 8 枚、スロット順に割り当てる (有効なものだけ)。
        for (size_t i = 0; i < item.material->textures.size() && i < 8; ++i) {
            if (item.material->textures[i].IsValid()) {
                draw.textures[i] = item.material->textures[i];
            }
        }
        // IBL (空や周囲の光を使った間接照明) 用のテクスチャ 3 枚を割り当てる。拡散光用・鏡面反射用のぼかしキューブ・BRDF の事前計算表。
        draw.textures[srv::IBL_IRRADIANCE] = h.iblIrradiance;
        draw.textures[srv::IBL_PREFILTER] = h.iblPrefilter;
        draw.textures[srv::IBL_BRDF_LUT] = h.iblBrdfLut;
        // 捕捉用に用意したライトと影のリソースを DrawCall へ束縛する。
        BindProbeCaptureLightingResources(draw, ctx);
        // 多重反射の焼きでは «このボリュームの前回の結果» だけを受けた面を描く。メインビューが選んだボリュームとは限らないので上書きする。
        draw.textures[srv::LIGHT_PROBE_SH] = probeInput;
        draw.textures[srv::LIGHT_PROBE_SH_OUTER] = {};
        if (probeInput.IsValid() && volume.runtimeVisibility.IsValid()) {
            draw.indirectReadTextures = { volume.runtimeVisibility, {} };
        }
        // 描画命令をコマンドリストへ積む。
        ctx.commands.Submit(draw, resources);
    }

    // 形状の内側にあるプローブを見分けたい場合だけ、表裏の面 (表向きか裏向きか) を別の RT へ描く。
    if (volume.rejectInsideGeometry && h.lightProbeFacingShader.IsValid()) {
        // 表裏はカリング無しで描かないと分からない (裏面カリングのマテリアル PSO では裏が消え、壁の中から外が素通しで見える)。
        ctx.commands.SetRenderTarget(volume.runtimeFacing[face], resources);
        ctx.commands.Clear({ 1.0f, 1.0f, 1.0f, 1.0f });
        // カリング (裏向きの三角形を捨てる処理) を無効にした不透明用の PSO を取得する。
        const auto cullNone = GetOrCreateMaterialPSO(resources, renderer::BlendMode::OPAQUE_BLEND, true);
        for (const CaptureItem& item : items) {
            UpdateObjectCB(ctx, *item.object);
            renderer::DrawCall draw{};
            draw.vertexBuffer = item.mesh->Geometry().vertexBuffer;
            draw.indexBuffer = item.mesh->Geometry().indexBuffer;
            draw.indexCount = item.mesh->Geometry().indexCount;
            draw.vertexCount = item.mesh->Geometry().vertexCount;
            // 表裏を色で書き出す専用シェーダーを使う。材質のテクスチャは要らないので、カメラと物体の定数だけ割り当てる。
            draw.shader = h.lightProbeFacingShader;
            draw.pipelineState = cullNone;
            draw.constantBuffers[cb::CAMERA] = h.lightProbeCaptureFrameCB;
            draw.constantBuffers[cb::OBJECT] = h.objectCB;
            ctx.commands.Submit(draw, resources);
        }
    }
    return frame.invViewProjection;
}

/// @brief 6 面の描画 (材質メッシュと、有効判定の表裏の面) が引く PSO を作らせる。
/// @note 面ごとの視錐台は使わず、全面で描き得る物体の上位集合を要求する。面の描画先はすべて同じ形なので 1 枚目で代表させる。
void RequestProbeCapturePipelines(const RenderViewInputs& ctx, const RenderLightProbeInput& volume, std::vector<CaptureItem>& items)
{
    // PSO を描画前にまとめて作らせる関数。初めて描くときに PSO 生成で処理が止まるのを避けるため、焼きの前に呼ぶ。
    const auto& h = ctx.handles;
    // 依頼を貯める入れ物。最後に SubmitPipelineRequests でまとめて送る。
    PipelineRequestSink requests;
    // 材質メッシュ用の PSO を依頼する。
    if (volume.runtimeFaces[0].IsValid()) {
        CollectCaptureItems(ctx, volume, nullptr, items);
        for (const CaptureItem& item : items) {
            PipelineRequest request;
            request.shader = item.material->shader;
            request.pipelineState = item.pso;
            request.target = volume.runtimeFaces[0];
            requests.Add(request);
        }
    }
    // 表裏の面用の PSO も依頼する。
    if (volume.rejectInsideGeometry && h.lightProbeFacingShader.IsValid() && volume.runtimeFacing[0].IsValid()) {
        PipelineRequest facing;
        facing.shader = h.lightProbeFacingShader;
        facing.pipelineState = GetOrCreateMaterialPSO(ctx.resources, renderer::BlendMode::OPAQUE_BLEND, true);
        facing.target = volume.runtimeFacing[0];
        requests.Add(facing);
    }
    SubmitPipelineRequests(ctx.commands, ctx.resources, requests);
}

void BakeProbe(const RenderViewInputs& ctx, const RenderLightProbeInput& volume, int index,
               renderer::ResourceHandle<renderer::TextureTag> probeInput, std::vector<CaptureItem>& items)
{
    // 1 つのプローブを焼く関数。6 面を描き、射影 CS で SH 係数へ変換して生のボリュームへ書く。
    auto& h = ctx.handles;
    auto& resources = ctx.resources;
    const auto& grid = volume.runtimeGrid;
    // プローブの通し番号 index を、格子座標 (x, y, z) へ分解する。x が最も速く変わる並び。
    const int x = index % grid[0];
    const int y = (index / grid[0]) % grid[1];
    const int z = index / (grid[0] * grid[1]);
    const math::Vector3 position = ProbePosition(volume.boxMin, volume.boxSize, grid, x, y, z);

    // 射影 CS 用の定数を集める。まず 6 面を描き、各面の逆ビュー射影行列を控える。
    LightProbeProjectCB project{};
    for (uint32_t face = 0; face < CUBEMAP_FACE_BASES.size(); ++face) {
        project.faceInvViewProj[face] = RenderFace(ctx, volume, position, face, probeInput, items);
    }
    // 描画先を外す。次に CS がこの RT をテクスチャとして読むので、書き込み先として束縛されたままにしないため。
    ctx.commands.SetRenderTarget({}, resources);

    const bool useFacing = volume.rejectInsideGeometry && h.lightProbeFacingShader.IsValid();
    project.probePos = position;
    project.faceSize = static_cast<uint32_t>(volume.runtimeFaceSize);
    project.probeCoord[0] = static_cast<uint32_t>(x);
    project.probeCoord[1] = static_cast<uint32_t>(y);
    project.probeCoord[2] = static_cast<uint32_t>(z);
    project.gridZ = static_cast<uint32_t>(grid[2]);
    project.skyRadianceLimit = kSkyRadianceLimit;
    project.surfaceRadianceLimit = kSurfaceRadianceLimit;
    project.environmentMip = kEnvironmentMip;
    project.hasEnvironment = h.iblPrefilter.IsValid() ? 1u : 0u;
    project.deringing = std::clamp(volume.deringing, 0.0f, 1.0f);
    project.hasFacing = useFacing ? 1u : 0u;
    project.backfaceLimit = kBackfaceLimit;
    project.visibilityFar = kCaptureFar;
    resources.Update(h.lightProbeProjectCB, &project, sizeof(project));

    // 射影 CS の呼び出しを組み立てる。入力は 6 面の色・深度 (と表裏)、環境キューブ。出力は SH ボリュームと可視性ボリューム (UAV)。
    // UAV は「シェーダーが書き込めるリソースの見え方」。
    renderer::ComputeCall call;
    call.shader = h.lightProbeProjectCS;
    call.constantBuffers[cb::LIGHT_PROBE_PROJECT] = h.lightProbeProjectCB;
    for (uint32_t face = 0; face < CUBEMAP_FACE_BASES.size(); ++face) {
        call.srvInputs[kFaceColorSlot + face] = resources.RenderTargets().GetColorTexture(volume.runtimeFaces[face], 0);
        call.srvInputs[kFaceDepthSlot + face] = resources.RenderTargets().GetDepthTexture(volume.runtimeFaces[face]);
        if (useFacing) {
            call.srvInputs[kFaceFacingSlot + face] = resources.RenderTargets().GetColorTexture(volume.runtimeFacing[face], 0);
        }
    }
    if (h.iblPrefilter.IsValid()) {
        call.srvInputs[kEnvironmentSlot] = h.iblPrefilter;
    }
    call.uavOutputs[uav::LIGHT_PROBE_SH] = volume.runtimeRawVolume;
    call.uavOutputs[uav::LIGHT_PROBE_VISIBILITY] = volume.runtimeVisibility;
    // 射影 CS を起動する。CS は 64 スレッド (LIGHT_PROBE_THREADS) で 1 グループ、全スレッドで 6 面の画素を分担して 1 プローブぶんの SH を作る。dispatchX などは既定値 1 のままで 1 グループだけ起動する。
    ctx.commands.Dispatch(call, resources);
}

/// @brief 生のボリュームから、壁に埋まったプローブを周りで埋めた描画用ボリュームを作る。
/// @note 毎回全プローブを書き直すので、焼き途中でも描画用ボリュームは «その時点で焼けた値» を持つ。有効判定を切っているときは射影 CS が有効度 1 を書くので素通しになる。
void DilateVolume(const RenderViewInputs& ctx, const RenderLightProbeInput& volume)
{
    // 壁に埋まったプローブの値を周りの有効なプローブで埋め (膨張)、描画で使うボリュームを作る関数。焼きのたびに呼ぶ。
    auto& h = ctx.handles;
    if (!h.lightProbeDilateCS.IsValid() || !h.lightProbeDilateCB.IsValid()) {
        return;
    }
    LightProbeDilateCB data{};
    for (int axis = 0; axis < 3; ++axis) {
        data.grid[axis] = static_cast<uint32_t>(volume.runtimeGrid[axis]);
    }
    data.validLimit = kValidLimit;
    ctx.resources.Update(h.lightProbeDilateCB, &data, sizeof(data));

    renderer::ComputeCall call;
    call.shader = h.lightProbeDilateCS;
    call.constantBuffers[cb::LIGHT_PROBE_DILATE] = h.lightProbeDilateCB;
    call.srvInputs[srv::LIGHT_PROBE_RAW_SH] = volume.runtimeRawVolume;
    call.uavOutputs[uav::LIGHT_PROBE_SH] = volume.runtimeVolume;
    // CS は 4x4x4 スレッドで 1 グループなので、各軸を 4 で割って切り上げ (+3 してから割る) る。端数のセルも処理するため。
    call.dispatchX = (data.grid[0] + 3u) / 4u;
    call.dispatchY = (data.grid[1] + 3u) / 4u;
    call.dispatchZ = (data.grid[2] + 3u) / 4u;
    ctx.commands.Dispatch(call, ctx.resources);
}

}
void BakeLightProbe(const RenderViewInputs& ctx, const RenderLightProbeInput& input, int index, ResourceHandle<TextureTag> probeInput)
{
    // 外部から呼ばれる入口。影用の定数を用意できなければ何もせず、できたら PSO を依頼して 1 プローブを焼く。
    if (!PrepareProbeCaptureShadowConstants(ctx)) {
        return;
    }

    std::vector<CaptureItem> items;
    RequestProbeCapturePipelines(ctx, input, items);
    BakeProbe(ctx, input, index, probeInput, items);
}
void DilateLightProbeVolume(const RenderViewInputs& ctx, const RenderLightProbeInput& input)
{
    // 外部から呼ばれる入口。膨張処理 DilateVolume を呼ぶだけ。
    DilateVolume(ctx, input);
}
}
