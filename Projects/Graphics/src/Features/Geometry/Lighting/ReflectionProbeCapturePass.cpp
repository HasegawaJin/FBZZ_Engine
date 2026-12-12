/// @file    ReflectionProbeCapturePass.cpp
/// @brief   ReflectionProbe の空のみ／周辺メッシュ込み動的キャプチャと IBL 畳み込み (補助ビューの撮影は AuxiliaryViewCapture.cpp)。
/// @author  Hasegawa Jin
/// @date    2026-08-12
/// @note プローブごとに 6 面を毎フレーム描くとゲーム本体の描画より高価になり得るため、更新間隔と
/// @note 明示リクエストで間引く。昼夜変化だけを追う用途には DynamicSky、室内・配置物の反射には
/// @note DynamicScene を使う。
#include "CubemapCapture.hpp"
#include "ProbeCaptureInternal.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/View/AuxiliaryViews.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Features/Geometry/Lighting/RenderProbeCapture.hpp>
#include <Graphics/Features/Pipeline/Resources/ReflectionProbeResources.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {

using probe_capture_detail::CaptureCandidate;
using probe_capture_detail::CaptureCommandCache;
using probe_capture_detail::CaptureFaceScene;
using probe_capture_detail::CollectCaptureCandidates;
using probe_capture_detail::PreparedCaptureDraw;
using probe_capture_detail::RenderSceneFace;
using probe_capture_detail::VisibleCaptureItem;

namespace {

/// キューブマップの 6 面を撮影するカメラのニアクリップ (これより近い物は描かない距離) とファークリップ (これより遠い物は描かない距離) [m]。
constexpr float CAPTURE_NEAR = 0.1f;
constexpr float CAPTURE_FAR = 500.0f;

} // namespace

namespace probe_capture_detail {

std::vector<CaptureCandidate> CollectCaptureCandidates(const ViewCore& core, bool auxiliary)
{
    // 撮影で描き得る物体とメッシュ項目の一覧 (候補) を、シーン入力から集める関数。視錐台での絞り込みは、面ごとに後で行う。
    // auxiliary が true のときはスキンメッシュ (骨で変形するメッシュ) も候補に入れる。
    const auto& scene = SceneInput(core.PassInputs());
    std::vector<CaptureCandidate> candidates;
    for (const auto& object : scene.Objects()) {
        // 色を描けない物体、このビューに映らない物体、(補助ビューでないときの) スキンメッシュは候補にしない。
        if ((!auxiliary && object.skinned) || !object.colorEligible || !MatchesView(core.CullingMask(), object)) {
            continue;
        }
        // 物体が持つメッシュ項目 (サブメッシュと材質の組) を 1 つずつ調べる。
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            const auto& item = scene.items[index];
            const auto& material = item.material;
            // 非表示・色ジオメトリ無し・材質が無効・シェーダー無しの項目は描けないので候補にしない。
            if (!item.slotVisible || !HasColorGeometry(item) || !material.valid || !material.shader.IsValid()) {
                continue;
            }
            // スキンメッシュは、スキニング済みの頂点バッファーが用意されていなければ描けない。
            if (object.skinned && !item.Geometry().skinningVertexBuffer.IsValid()) {
                continue;
            }
            candidates.push_back({&object, &item, &material});
        }
    }
    return candidates;
}

namespace {

void SelectVisibleCaptureItems(const CaptureFaceScene& scene)
{
    const auto candidates = scene.candidates;
    const auto& owner = scene.probeObject;
    const auto& frame = scene.frame;
    const auto& basis = scene.faceBasis;
    // 補助ビューのカメラがあるときだけ、視錐台で外れた物体を省く。
    const bool useFrustum = scene.surfaceCamera != nullptr;
    const auto excludedIndices = scene.excludedIndices;
    auto& visible = scene.items;
    // 1 つの面 (1 方向のカメラ) から実際に見える候補を選び、描く順に並べる関数。面ごとに呼ばれる。
    visible.clear();
    // この面のカメラの視錐台 (見える範囲の台形の箱) を、ビュー射影行列から作る。
    const auto frustum = math::Frustum::FromViewProjection(frame.viewProjection);
    for (const auto& candidate : candidates) {
        const auto& object = *candidate.object;
        // 撮影するプローブ自身の物体は映さない。自分自身が映ると、自分の反射に自分が写ってしまう。
        if (object.sourceIndex == owner.sourceIndex && object.sourceGeneration == owner.sourceGeneration) {
            continue;
        }
        // 呼び出し側が除外を指定した物体も映さない。excludedIndices は昇順に並んでいる前提で二分探索する。
        if (std::binary_search(excludedIndices.begin(), excludedIndices.end(), object.sourceIndex)) {
            continue;
        }
        const auto& item = *candidate.mesh;
        // 視錐台を使う場合、境界球が視錐台の外にある物体は描かない。スキンメッシュはこの境界球での判定を行わず、常に描く対象とする。
        if (useFrustum && !object.skinned && item.Geometry().boundsRadius > 0.0f
            && !frustum.IntersectsSphere(item.Geometry().boundsCenter, item.Geometry().boundsRadius)) {
            continue;
        }
        // カメラから境界球中心へのベクトルを視線方向へ射影して、カメラの前方への距離 (奥行き) を求める。透明物を奥から並べるのに使う。
        const auto offset = item.Geometry().boundsCenter - frame.cameraPos;
        const auto& forward = basis.forward;
        visible.push_back({&candidate, offset.x * forward.x + offset.y * forward.y + offset.z * forward.z});
    }

    // 各カメラの視線で透明物を奥から並べる。同値の順序は実体とスロット番号で固定する。
    // 描画順に並べる。1) 不透明が先、透明が後 2) 材質の renderQueue が小さい順 3) 奥行き (不透明は手前から、透明は奥から)
    // 4) 物体の識別子、サブメッシュの順。不透明は手前から描くと隠れる画素の処理を省ける (早期 Z)。透明は奥から描かないと色の混ざりが正しくならない。
    // 最後の識別子での比較は、同じ値のときも並びが毎フレーム同じになるようにするため。
    std::stable_sort(visible.begin(), visible.end(), [](const VisibleCaptureItem& first, const VisibleCaptureItem& second) {
        const auto& a = *first.candidate;
        const auto& b = *second.candidate;
        const bool aTransparent = !IsOpaqueBlend(a.material->capabilities.blend);
        const bool bTransparent = !IsOpaqueBlend(b.material->capabilities.blend);
        if (aTransparent != bTransparent) {
            return !aTransparent;
        }
        if (a.material->renderQueue != b.material->renderQueue) {
            return a.material->renderQueue < b.material->renderQueue;
        }
        if (first.depth != second.depth) {
            return aTransparent ? first.depth > second.depth : first.depth < second.depth;
        }
        if (a.object->sourceIndex != b.object->sourceIndex) {
            return a.object->sourceIndex < b.object->sourceIndex;
        }
        if (a.object->sourceGeneration != b.object->sourceGeneration) {
            return a.object->sourceGeneration < b.object->sourceGeneration;
        }
        return a.mesh->Geometry().materialSlot < b.mesh->Geometry().materialSlot;
    });
}

/// @brief 候補が最初に可視になったときに、ビューに依存しない描画コマンドを作る。
struct CaptureDrawInputs {
    ResourceHandle<BufferTag> vertices; ///< 撮影用の頂点。
    ResourceHandle<BufferTag> indices; ///< 撮影用のインデックス。
    uint32_t vertexCount; ///< 使用する頂点数。
    uint32_t indexCount; ///< 使用するインデックス数。
    ResourceHandle<ShaderTag> shader; ///< 使用する描画シェーダー。
    ResourceHandle<ConstantBufferTag> material; ///< GPU 材質定数。
    std::array<ResourceHandle<TextureTag>, 8> textures; ///< 材質に割り当てたテクスチャ。
    BlendMode blend; ///< パイプラインの合成方式。
    bool doubleSided; ///< 両面を描画するか。
    int32_t depthBias; ///< パイプラインの深度バイアス。
    float depthBiasSlope; ///< パイプラインの傾き依存バイアス。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const CaptureDrawInputs&) const = default;
};

struct CachedCaptureDraw {
    CaptureDrawInputs inputs; ///< キャッシュしたコマンドの作成に使った入力。
    DrawCall draw; ///< ビューに依存しないコマンドの部分。
};

DrawCall PrepareCaptureDrawBindings(ResourceManager& resources, const CaptureDrawInputs& input)
{
    // ビューに依存しない描画命令 (DrawCall) の部分を作る関数。頂点・インデックス・シェーダー・PSO・材質定数・テクスチャを束ねる。
    DrawCall draw;
    draw.vertexBuffer = input.vertices;
    draw.indexBuffer = input.indices;
    draw.vertexCount = input.vertexCount;
    draw.indexCount = input.indexCount;
    draw.shader = input.shader;
    // 材質のブレンド方式・両面・深度バイアスから PSO を取得する (すでにあれば再利用、無ければ作る)。
    draw.pipelineState = GetOrCreateMaterialPSO(resources, input.blend,
        input.doubleSided, input.depthBias, input.depthBiasSlope, renderer::MaterialFillMode::SOLID);
    draw.constantBuffers[cb::MATERIAL] = input.material;
    std::copy(input.textures.begin(), input.textures.end(), draw.textures.begin());
    return draw;
}

/// @brief 撮影コマンドの記録済み入力を ResourceManager ごとに 1 つ持つ持ち主。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理する。コマンドは PSO などのハンドルを含むため、Reset の解放通知で捨てる。
struct CaptureDrawCache final : IGpuResourceOwner {
    std::array<uint64_t, 2> revisions{}; ///< シェーダー、シーンの版。変わったら記録済み入力を捨てる。
    std::unordered_map<uint64_t, CachedCaptureDraw> draws; ///< 個体とサブメッシュごとの記録済み入力。

    void CreateResources(ResourceManager& /*resources*/) override {}

    void ReleaseResources(ResourceManager& /*resources*/) override
    {
        draws.clear();
        revisions = {};
    }
};

DrawCall ResolveStaticCaptureDraw(const ViewCore& core, const CaptureDrawInputs& input,
    const RenderObject& object, const RenderMeshGeometry& geometry)
{
    // スキンしない物体 (静的) の描画命令を、キャッシュから取り出す、無ければ作ってキャッシュする関数。
    // 毎回作り直す手間を省くためのキャッシュで、材質の内容などが変わったら (入力が違えば) 作り直す。
    // キャッシュ本体は ResourceManager の寿命管理から取得する (ResourceManager が消えるとキャッシュも一緒に消える)。
    ResourceManager& resources = core.Resources();
    auto& cache = resources.Lifetime().AcquireOwnedSystem<CaptureDrawCache>();
    // シェーダーのバージョンとシーンの世代が変わったら、古い命令はもう使えない可能性があるのでキャッシュを空にする。
    const std::array revisions{resources.Shaders().Version(), SceneInput(core.PassInputs()).sceneGeneration};
    if (cache.revisions != revisions) {
        cache.draws.clear();
        cache.revisions = revisions;
    }

    // Entity の世代を含める。キー衝突時も、入力が一致したコマンドだけを再利用する。
    // 物体の識別子 (世代と番号) とサブメッシュ番号から、キャッシュのキーを作る。世代を含めるのは、同じ番号が再利用された別の物体と区別するため。
    const uint64_t entity = (static_cast<uint64_t>(object.sourceGeneration) << 32u) | object.sourceIndex;
    const uint64_t key = (entity * ::fbzz::util::FNV1A_64_PRIME) ^ geometry.sourceSubmesh;
    const auto found = cache.draws.find(key);
    if (found != cache.draws.end() && found->second.inputs == input
        && resources.Get(found->second.draw.pipelineState)) {
        return found->second.draw;
    }

    // キャッシュに無い、または入力が変わっていた場合は新しく作る。
    auto draw = PrepareCaptureDrawBindings(resources, input);
    // キャッシュが際限なく増えないよう、上限 (8192) を超えたら新規は登録しない。すでにあるキーの更新は許す。
    constexpr size_t MAX_CACHED_DRAWS = 8192;
    if (found != cache.draws.end() || cache.draws.size() < MAX_CACHED_DRAWS) {
        cache.draws.insert_or_assign(key, CachedCaptureDraw{input, draw});
    }
    return draw;
}

PreparedCaptureDraw PrepareCaptureDraw(const GeometryDrawParts& parts, const CaptureCandidate& candidate)
{
    // 1 つの候補の描画命令とオブジェクト定数を準備する関数。可視になった候補について、最初の 1 回だけ呼ばれる。
    const auto& object = *candidate.object;
    const auto& item = *candidate.mesh;
    const auto& material = *candidate.material;
    const ViewCore& core = parts.visibility.core;
    const auto& common = core.Owner<CommonRenderResources>();

    PreparedCaptureDraw prepared{};
    prepared.constants = ObjectConstants(object);
    prepared.constants.objectParams = {};

    const auto& geometry = item.Geometry();
    const CaptureDrawInputs input{object.skinned ? geometry.skinningVertexBuffer : geometry.vertexBuffer,
        geometry.indexBuffer, geometry.vertexCount, geometry.indexCount, material.shader,
        material.paramsBuffer, material.textures, material.capabilities.blend, material.doubleSided,
        material.depthBias, material.depthBiasSlope};
    auto& draw = prepared.draw;
    // スキンメッシュは骨の動きで毎フレーム頂点が変わるのでキャッシュせず作り、静的な物体はキャッシュを使う。
    draw = object.skinned ? PrepareCaptureDrawBindings(core.Resources(), input) : ResolveStaticCaptureDraw(core, input, object, geometry);

    // カメラ・物体・ライトの定数バッファーを割り当てる。中身は面ごと・物体ごとに書き換えて使い回す。
    draw.constantBuffers[cb::CAMERA] = common.frameCB;
    draw.constantBuffers[cb::OBJECT] = common.objectCB;
    draw.constantBuffers[cb::LIGHT] = common.lightCB;
    // スキンメッシュには、骨の行列 (スキニングパレット) も渡す。
    if (object.skinned) {
        draw.constantBuffers[cb::SKINNING] = object.skinningPalette;
        BindGpuBonePalette(draw, object);
    }
    BindProbeCaptureLightingResources(draw, parts);
    return prepared;
}

} // namespace

void RenderSceneFace(const GeometryDrawParts& parts, const CaptureFaceScene& scene)
{
    const auto& probeObject = scene.probeObject;
    const auto& frame = scene.frame;
    const auto& faceBasis = scene.faceBasis;
    const auto candidates = scene.candidates;
    auto& items = scene.items;
    auto* cache = scene.cache;
    const auto* surfaceCamera = scene.surfaceCamera;
    const auto excludedIndices = scene.excludedIndices;
    // 1 つの面ぶんの周辺メッシュを描く関数。見える物を選んで並べ、1 つずつ描く。インスタンス描画 (同じメッシュをまとめて描く方式) も、
    // 不透明の後・透明の前の位置で 1 回だけ差し込む。
    const ViewCore& core = parts.visibility.core;
    const auto& common = core.Owner<CommonRenderResources>();
    auto& resources = core.Resources();
    auto& commands = core.Commands();
    const auto& position = frame.cameraPos;
    // この面のカメラ情報 (行列など) を定数バッファーへ書く。
    resources.Update(common.frameCB, &frame, sizeof(frame));
    SelectVisibleCaptureItems(scene);
    if (cache && cache->commands.empty()) {
        cache->commands.reserve(items.size());
    }
    bool instancesDrawn = false;
    // インスタンス描画を行う小さな関数 (ラムダ)。この面と同じカメラ設定を作って ExecuteInstanceCapture に渡す。
    // インスタンス描画がカメラ定数を上書きするため、終わったあとにもう一度この面の定数を書き戻す。
    const auto captureInstances = [&] {
        Camera camera;
        camera.m_position = position;
        camera.m_fovY = CUBEMAP_FACE_FOV_DEGREES;
        camera.m_aspect = 1.0f;
        camera.m_near = CAPTURE_NEAR;
        camera.m_far = CAPTURE_FAR;
        camera.m_rotation = math::Quaternion::LookRotation(faceBasis.forward, faceBasis.up);
        ExecuteInstanceCapture(core, surfaceCamera ? *surfaceCamera : camera, probeObject.resolution,
            probeObject.sourceIndex, probeObject.sourceGeneration, excludedIndices);
        resources.Update(common.frameCB, &frame, sizeof(frame));
        instancesDrawn = true;
    };
    // 並べ終えた順に 1 つずつ描く。
    for (const auto& entry : items) {
        const auto& material = *entry.candidate->material;
        // 最初の透明物の直前で、インスタンス描画を済ませる。インスタンス描画を透明物より先に済ませるのは、不透明を先・透明を後に描く順序を保つため。
        if (!instancesDrawn && !IsOpaqueBlend(material.capabilities.blend)) {
            captureInstances();
        }
        // キャッシュが無いときは、毎回準備して描く。
        if (!cache) {
            const auto prepared = PrepareCaptureDraw(parts, *entry.candidate);
            resources.Update(common.objectCB, &prepared.constants, sizeof(prepared.constants));
            commands.Submit(prepared.draw, resources);
            continue;
        }

        // 可視選別とソートは各カメラで行い、同じ候補の束縛だけ再利用する。
        // 同じ候補が別の面でも見える場合に備え、準備済みの命令を再利用する。物体ごとの定数 (行列) は面に依らないので、命令ごとキャッシュする。
        auto& row = cache->rows[static_cast<size_t>(entry.candidate - candidates.data())];
        if (row == SIZE_MAX) {
            row = cache->commands.size();
            cache->commands.push_back(PrepareCaptureDraw(parts, *entry.candidate));
        }
        const auto& prepared = cache->commands[row];
        resources.Update(common.objectCB, &prepared.constants, sizeof(prepared.constants));
        commands.Submit(prepared.draw, resources);
    }
    // 透明物が 1 つも無かったときも、インスタンス描画を最後に 1 回行う。
    if (!instancesDrawn) {
        captureInstances();
    }
}

} // namespace probe_capture_detail

bool PrepareProbeCaptureShadowConstants(const ViewCore& core, const ShadowSettings& shadowSettings)
{
    // 撮影用の影の定数バッファーを用意する関数。撮影はメインカメラの影 (カスケードなど) を使えないので、影を無効にした値を書く。
    // バッファーが無い・小さい場合は false を返して撮影を諦める。
    const auto& probe = core.Owner<ProbeCaptureResources>();
    auto& resources = core.Resources();
    const auto* shadowBuffer = resources.Get(probe.reflectionProbeCaptureShadowCB);
    if (!shadowBuffer || shadowBuffer->GetSize() < sizeof(ShadowConstantsCB)) {
        return false;
    }
    const auto* punctualBuffer = resources.Get(probe.reflectionProbeCapturePunctualCB);
    if (!punctualBuffer || punctualBuffer->GetSize() < sizeof(PunctualShadowConstantsCB)) {
        return false;
    }

    // ワールド空間の雲影と光源の形状を保持し、メインビューのアトラスを参照する設定を外す。
    // 通常の影定数を作り、メインビューの影アトラス (影をまとめたテクスチャ) に依存する部分だけを無効化する。
    auto shadow = MakeShadowConstants(core, shadowSettings);
    shadow.shadowStrength = 0.0f;
    shadow.cascadeDebugView = 0;
    auto punctual = MakePunctualShadowConstants(core, shadowSettings);
    punctual.punctualShadowCount = 0;
    punctual.lightCookieCount = 0;
    // 点光源・スポットライトの影スロット番号を -1 (影なし) にする。
    for (auto& slots : punctual.legacyPunctualSlots) {
        slots.x = -1.0f;
        slots.y = -1.0f;
    }
    // 形状付きライトの影を指す値も -1 にする。
    for (int i = 0; i < punctual.legacyShapedLightCount; ++i) {
        punctual.legacyShapedLight[i * kLegacyShapedLightStride + 5].z = -1.0f;
    }

    resources.Update(probe.reflectionProbeCaptureShadowCB, &shadow, sizeof(shadow));
    resources.Update(probe.reflectionProbeCapturePunctualCB, &punctual, sizeof(punctual));
    return true;
}

bool CaptureReflectionProbe(const GeometryDrawParts& parts, const ShadowSettings& shadow, const RenderReflectionProbeInput& input,
    RenderReflectionProbeResult& output)
{
    // リフレクションプローブ 1 つぶんを撮影する関数。空 (と、必要なら周辺メッシュ) を 6 面へ描き、拡散用・鏡面用の IBL テクスチャへ畳み込む。
    // IBL は、空や周囲の光を事前に処理したテクスチャを使い、環境光と反射を安く計算する方式。
    // 撮影の補助関数は部品だけを読む。部品の束は呼び出し側が 1 回だけ作って渡す。
    const ViewCore& core = parts.visibility.core;
    const RenderPassInputs& inputs = core.PassInputs();
    const auto& common = core.Owner<CommonRenderResources>();
    auto& resources = core.Resources();
    if (input.captureScene && !PrepareProbeCaptureShadowConstants(core, shadow)) {
        return false;
    }
    // 撮影で使う定数 (ライト・ポストプロセス・大気) を書く。露出 (exposure) は 1 に固定する。
    resources.Update(common.lightCB, &inputs.Lighting().lightData, sizeof(inputs.Lighting().lightData));
    PostProcCB post{};
    post.exposure = 1;
    post.time = inputs.time;
    resources.Update(core.Owner<PostProcessResources>().postprocCB, &post, sizeof(post));
    resources.Update(core.Owner<SkyResources>().atmCB, &input.atmosphere, sizeof(input.atmosphere));
    const auto projection = math::Matrix4::Perspective(
        math::ToRad(CUBEMAP_FACE_FOV_DEGREES), 1.0f, CAPTURE_NEAR, CAPTURE_FAR);
    std::vector<CaptureCandidate> candidates;
    std::vector<VisibleCaptureItem> visible;
    if (input.captureScene) {
        candidates = CollectCaptureCandidates(core, false);
    }
    CaptureCommandCache cache(candidates.size());

    // キューブの 6 面を順に描く。空を先に描き、周辺メッシュを撮る設定ならその上へ重ねる。
    for (uint32_t face = 0; face < CUBEMAP_FACE_BASES.size(); ++face) {
        const auto frame = MakeCubemapFaceFrame(input.position, face, projection, CAPTURE_NEAR, CAPTURE_FAR);
        DrawSkyCubemapFace(core, input.target, face, frame);
        if (input.captureScene) {
            RenderSceneFace(parts, {input, frame, CUBEMAP_FACE_BASES[face], candidates, visible, &cache});
        }
    }
    core.Commands().SetRenderTarget({}, resources);
    // 描いたキューブを、拡散用 (irradiance) と鏡面反射用 (prefilter) のテクスチャへ畳み込む。畳み込みの引数は順に、
    // irradiance の一辺 32 px、prefilter の一辺 (撮影解像度)、prefilter の mip 数 5、サンプル数 128。
    std::unique_ptr<ITexture> irradiance, prefilter;
    if (!core.ResourceOps().BakeSkyLight(input.target, resources, {32, input.resolution, 5, 128}, irradiance, prefilter)
        || !irradiance || !prefilter) {
        return false;
    }
    // できたテクスチャをテクスチャストアへ登録する。OwnedResource は破棄時に自動で解放される持ち主。成功したら Release で所有を結果へ渡す。
    OwnedResource<TextureTag> diffuse(resources.Textures().Register(std::move(irradiance)));
    OwnedResource<TextureTag> specular(resources.Textures().Register(std::move(prefilter)));
    if (!resources.Get(diffuse.Get()) || !resources.Get(specular.Get())) {
        return false;
    }
    output = {diffuse.Release(), specular.Release(), 5, true};
    return true;
}


bool ReflectionProbeResources::Update(const GeometryDrawParts& parts, const ShadowSettings& shadow, RenderReflectionProbeInput input)
{
    // プローブ 1 つの撮影結果で、保持している IBL テクスチャを更新する関数。
    // 解像度や所有者が変わったら候補を仮確保し、失敗時はこのスコープで返す。
    ResourceManager& resources = parts.visibility.core.Resources();
    OwnedResource<RenderTargetTag> replacement;
    input.target = runtimeCubeRT.Get();
    if (runtimeResolution != input.resolution || !resources.Get(input.target)) {
        replacement.Reset(resources.RenderTargets().CreateCubemap(input.resolution, 1));
        input.target = replacement.Get();
    }
    if (!input.target.IsValid()) {
        return false;
    }

    RenderReflectionProbeResult result;
    if (!CaptureReflectionProbe(parts, shadow, input, result)) {
        return false;
    }

    // すべて揃った後に旧テクスチャを各作成元に返し、同じ取得結果の世代を公開する。
    if (replacement.IsValid()) {
        runtimeCubeRT = std::move(replacement);
    }
    runtimeResolution = input.resolution;
    runtimeIrradiance.Reset(result.irradiance);
    runtimePrefilter.Reset(result.prefilter);
    runtimePrefilterMipCount = result.prefilterMipCount;
    runtimePublicationOwner = &resources;
    runtimePublicationEpoch = resources.Lifetime().CurrentEpoch();
    runtimePublishedIrradiance = result.irradiance;
    runtimePublishedPrefilter = result.prefilter;
    runtimeImmutablePublished = result.immutablePublished;
    return true;
}
}
