/// @file    FiberRenderPass.cpp
/// @brief   共通 RHI で表面繊維を描き、Fin の GPU データをメッシュごとに共有する。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "../GeometryPipelineRequests.hpp"
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <limits>
namespace fbzz::renderer {
namespace {
struct FiberMotionCB {
    math::Matrix4 m_previousWorld;  ///< 前フレームのワールド行列。
    math::Matrix4 m_previousNormal;  ///< 前フレームの法線行列。
    math::Vector4 m_previousWindTime;  ///< 前フレームの風の時刻。
    math::Vector4 m_previousShape;  ///< 前フレームの形状パラメーター。
    math::Vector4 m_previousGust;  ///< 前フレームの突風パラメーター。
    math::Vector4 m_motion;  ///< モーションベクター用の補助値。
};
static_assert(sizeof(FiberMotionCB) == 192);
enum class FiberPassMode { COLOR, GBUFFER, VELOCITY, SHADOW, SELECTION };
enum class FiberShape { SHELL, FIN, BLADE };

struct FiberShaderSlot {
    renderer::ResourceHandle<renderer::ShaderTag> m_handle;  ///< シェーダーのハンドル。
    uint64_t m_attempt = (std::numeric_limits<uint64_t>::max)();  ///< 最後にコンパイルを試みた世代。未試行は最大値。
};
template<typename T>
struct FiberUpload {
    T m_value{};  ///< 最後にアップロードした値。
    bool m_valid = false;  ///< m_value が有効か。
};
/// @brief 繊維パスが ResourceManager ごとに 1 つ持つ GPU 資源と描画履歴。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理する。作成・解放は IGpuResourceOwner のフックで行い、
/// @note Execute はここで作られた資源を使うだけである。Reset では全ハンドルと履歴を捨てて作り直す。
struct FiberResources final : IGpuResourceOwner {
    ResourceHandle<ConstantBufferTag> m_material, m_frame, m_motion, m_contacts;  ///< 材質・フレーム・モーション・接触の定数バッファ。
    ResourceHandle<PipelineStateTag> m_pipeline, m_deferredPipeline;  ///< Forward 用とディファード用のパイプライン状態。
    std::array<ResourceHandle<BufferTag>, 6> m_bladeIndices;  ///< 葉のインデックスバッファ。
    std::array<FiberShaderSlot, 30> m_shaders;  ///< シェーダーのスロット。
    FiberUpload<FiberMaterialSettings> m_uploadedMaterial;  ///< アップロード済みの材質設定。
    FiberUpload<FiberFrameCB> m_uploadedFrame;  ///< アップロード済みのフレーム定数。
    FiberUpload<FiberMotionCB> m_uploadedMotion;  ///< アップロード済みのモーション定数。
    FiberUpload<FiberContactCB> m_uploadedContacts;  ///< アップロード済みの接触定数。
    ResourceHandle<ConstantBufferTag> m_appearanceMaterial;  ///< 外観の材質の定数バッファ。
    std::vector<uint8_t> m_appearanceBytes;  ///< 外観の材質のバイト列。
    std::map<std::array<uint64_t,3>, FiberMotionHistory> histories;  ///< ビューと表面の組ごとの変形履歴。

    void CreateResources(ResourceManager& resources) override
    {
        // 定数バッファ (CPU から毎フレーム書き換えられる、シェーダーへ渡す小さな値の塊) を 4 種類作る。材質・フレーム・接触・モーションで、サイズは各構造体と同じ。
        // 繊維描画に使う GPU 資源を作る。定数バッファ 4 つ、PSO 2 つ、葉用インデックスバッファ 6 本。
        // 描画システムの初期化時とデバイス再作成の後に呼ばれる。
        m_material = resources.Buffers().CreateConstant(sizeof(FiberMaterialSettings));
        m_frame = resources.Buffers().CreateConstant(sizeof(FiberFrameCB));
        m_contacts = resources.Buffers().CreateConstant(sizeof(FiberContactCB));
        m_motion = resources.Buffers().CreateConstant(sizeof(FiberMotionCB));
        // PSO (パイプライン状態。カリング・ブレンド・深度テストの設定一式) を 2 つ作る。どちらも両面描画 (SOLID_NOCULL) で不透明ブレンド。
        // ディファード用は DEPTH_SKY (GBuffer から転写した深度と等しい位置も通す) で、繊維の固有の照明で上書きする。Forward 用は通常の深度テスト (DEPTH_ON)。
        m_deferredPipeline = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_SKY});
        m_pipeline = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
        // 葉 (草の 1 枚) の分割数 1〜6 それぞれのインデックスバッファを作っておく。描画時は分割数で選ぶだけにして、毎フレーム作り直さない。
        for (uint32_t segments = 1; segments <= m_bladeIndices.size(); ++segments) {
            m_bladeIndices[segments - 1u] = CreateBladeIndexBuffer(resources, segments);
        }
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        // GPU 側の資源を解放する。以降の行で CPU 側のハンドルを空にし、解放済みの資源を誤って使わないようにする。
        // CreateResources で作った資源をすべて手放し、ハンドルや前回アップロードの記録も空に戻す。終了時やデバイス再作成の前に呼ばれる。
        for (auto handle : {m_material, m_frame, m_motion, m_contacts, m_appearanceMaterial}) {
            resources.Release(handle);
        }
        resources.Release(m_pipeline);
        resources.Release(m_deferredPipeline);
        for (auto handle : m_bladeIndices) {
            resources.Release(handle);
        }
        // ハンドルと「前回アップロードした値」の記録を空に戻す。記録が残ると、再作成後に「変更なし」と誤判定して書き込みを飛ばしてしまう。
        m_material = {};
        m_frame = {};
        m_motion = {};
        m_contacts = {};
        m_appearanceMaterial = {};
        m_pipeline = {};
        m_deferredPipeline = {};
        m_bladeIndices = {};
        m_shaders = {};
        m_uploadedMaterial = {};
        m_uploadedFrame = {};
        m_uploadedMotion = {};
        m_uploadedContacts = {};
        m_appearanceBytes.clear();
        // 前フレームの変形履歴も捨てる。履歴は資源とは無関係だが、再作成後は前フレームの値が信用できないため。
        histories.clear();
    }

private:
    /// @note 高さ段ごとに左右を並べ、ストリップと同じ対角線と表裏を使う。
    static ResourceHandle<BufferTag> CreateBladeIndexBuffer(ResourceManager& resources, uint32_t segments)
    {
        // 最大 6 段 × 6 インデックス = 36 個ぶんの置き場。分割数の上限が 6 であることに対応する。
        // 葉 1 枚を高さ方向に segments 段へ分けたときの三角形のインデックス列を作り、GPU のインデックスバッファにして返す。
        // 頂点は段ごとに左右 2 つずつ並ぶ前提で、1 段は 2 つの三角形 (6 インデックス) になる。
        std::array<uint32_t, 36> indices{};
        for (uint32_t segment = 0; segment < segments; ++segment) {
            // この段の左下頂点の番号。1 段ごとに頂点が 2 つ増えるので 2 倍になる。
            const uint32_t left = segment * 2u;
            // 1 段ぶんの四角形を 2 つの三角形に分ける。上の @note のとおり、ストリップ描画と同じ対角線・表裏にそろえている。
            const std::array corners{left, left + 1u, left + 2u, left + 2u, left + 1u, left + 3u};
            std::copy(corners.begin(), corners.end(), indices.begin() + segment * 6u);
        }
        return resources.Buffers().CreateIndex(indices.data(), segments * 6u);
    }
};

FiberResources& GetFiberResources(ResourceManager& resources)
{
    // 繊維描画の共有資源 (FiberResources) を取り出して返す。初回は作られる。ついでに古い変形履歴を掃除する。
    auto& cache = resources.Lifetime().AcquireOwnedSystem<FiberResources>();
    // 120 フレーム以上更新されていない履歴を消す。画面に出なくなった繊維の履歴が溜まり続けないようにするため。
    std::erase_if(cache.histories, [&](const auto& item) { return resources.Lifetime().FrameStamp() > item.second.m_frame && resources.Lifetime().FrameStamp() - item.second.m_frame > 120; });
    return cache;
}

ResourceHandle<BufferTag> GetFiberBladeIndexBuffer(FiberResources& cache, uint32_t segments)
{
    // 分割数 segments (1〜6) に対応する葉のインデックスバッファを返す。配列は 0 始まりなので 1 引く。
    return cache.m_bladeIndices[segments - 1u];
}

template<typename T>
void UploadIfChanged(renderer::ResourceManager& resources, renderer::ResourceHandle<renderer::ConstantBufferTag> handle,
                     FiberUpload<T>& last, const T& value)
{
    // 前回の記録があり、バイト列が完全に一致するなら書き込み不要。
    // 定数バッファの中身が前回と同じなら GPU への書き込みを省き、違うときだけ書き込む。
    // 同じ値の転送を毎フレーム繰り返す無駄を避けるための小さな最適化。
    if (last.m_valid && std::memcmp(&last.m_value, &value, sizeof(T)) == 0) {
        return;
    }
    // 変化があったので GPU 側の定数バッファを更新し、次回の比較用に今回の値を覚える。
    resources.Update(handle, &value, sizeof(T));
    last.m_value = value;
    last.m_valid = true;
}

/// @note 失敗したパスは 1 フレーム 1 回だけ再試行する。ファイル修正後の復帰とログの連打防止を両立する。
renderer::ResourceHandle<renderer::ShaderTag> GetFiberShader(FiberResources& cache, renderer::ResourceManager& resources,
                                                             FiberPassMode mode, FiberShape shape, bool skinned,
                                                             const FiberAppearance* appearance = nullptr)
{
    // 素材が専用シェーダーを持っていれば優先する。ひれは「殻用の素材がハイブリッド対応のとき」だけ専用のひれ用組を使う。
    // モード (色・GBuffer など)・形 (殻・ひれ・葉)・スキニングの有無に合うシェーダーを返す。
    // 素材 (appearance) が専用シェーダーを持てばそれを優先し、なければ Assets/Shaders/Fiber の標準シェーダーを読み込んで使い回す。
    if (appearance) {
        const auto& family = shape == FiberShape::FIN && appearance->geometry == ShaderVertexContract::FIBER_SHELL
            && appearance->supportsHybrid ? appearance->finShaders : appearance->shaders;
        const auto handle = family[static_cast<size_t>(mode) * 2 + (skinned ? 1 : 0)];
        if (handle.IsValid() && resources.Get(handle)) {
            return handle;
        }
    }
    // 標準シェーダーのファイル名は「Fiber + 形 + Skinned + モード名.hlsl」で組み立てる。ここは名前の部品の表。
    constexpr const char* SHAPES[]{"Shell", "Fin", "Blade"};
    constexpr const char* SUFFIXES[]{"", "GBuffer", "Velocity", "Shadow", "Selection"};
    // モード × 形 × スキニング有無ごとに 1 つ、読み込み結果を覚えておくスロット。毎フレーム読み込み直さないための表。
    auto& slot = cache.m_shaders[(static_cast<size_t>(mode) * 3 + static_cast<size_t>(shape)) * 2 + (skinned ? 1 : 0)];
    if (slot.m_handle.IsValid() && resources.Get(slot.m_handle)) {
        return slot.m_handle;
    }
    // 同じフレームで一度失敗していれば再試行しない。上の @note のとおり、ログの連打を防ぐ。
    if (slot.m_attempt == resources.Lifetime().FrameStamp()) {
        return {};
    }
    // 今フレームで読み込みを試したことを記録してから読み込む。
    slot.m_attempt = resources.Lifetime().FrameStamp();
    slot.m_handle = resources.Shaders().Load(std::string("Assets/Shaders/Fiber/Fiber") + SHAPES[static_cast<int>(shape)]
        + (skinned ? "Skinned" : "") + SUFFIXES[static_cast<int>(mode)] + ".hlsl");
    return slot.m_handle;
}
FiberMotionHistory& AdvanceFiberHistory(FiberResources& cache, const RenderFiberInput& input, const RenderViewInputs& ctx,
    const FiberFrameCB& frame, uint64_t surfaceKey) {
    const math::Matrix4& world = input.object.world;
    const FiberMaterialSettings& settings = input.material;
    // 履歴はビュー (描画先の速度ターゲット) ごとに分ける。同じ繊維が複数のカメラから描かれても、前フレームの値が混ざらないようにする。
        // 速度パス用に、繊維の「前フレームの変形状態」を保管した履歴を 1 フレーム進めて返す。
        // 風・時刻・長さなど変形を決める値を今フレームぶんとして渡し、履歴側が前フレームの値を内部に保持する。
    const auto target = ctx.Res().Target(resname::VELOCITY);
    const uint64_t key = (static_cast<uint64_t>(target.gen) << 32) | target.id;
    const uint64_t stamp = ctx.frameStamp;
    // 繊維の識別子・ビュー・表面の 3 つ組をキーに履歴を探し、無ければ新しく作る。
    auto it = cache.histories.try_emplace({input.identity, key, surfaceKey}).first;
    auto& history = it->second;
    // 今フレームの変形に効く値 (ワールド行列・風・時刻・乱流・長さ・曲がり方・層数) を詰める。履歴側はこれと前回分を比べて速度を作る。
    renderer::FiberDeformationState state;
    state.m_world = world;
    state.m_wind = frame.m_wind;
    state.m_time = frame.m_time;
    state.m_turbulence = frame.m_turbulence;
    state.m_pulseFrequency = frame.m_pulseFrequency;
    state.m_length = settings.m_length;
    state.m_windResponse = settings.m_windResponse;
    state.m_maxBend = settings.m_maxBend;
    state.m_gravityBend = settings.m_gravityBend;
    state.m_mode = static_cast<int>(input.settings.m_mode);
    state.m_shellCount = static_cast<int>(frame.m_shellCount);
    // 今フレームの状態を履歴へ渡す。これ以前の状態が「前フレーム」として残る。
    history.Advance(stamp, state);
    return history;
}
/// @brief 繊維パス 1 回ぶん (1 モード) の共通状態。繊維 1 つごとの処理へ渡す。
struct FiberPassScope {
    const RenderViewInputs& ctx; ///< 描画の文脈。
    RenderPassOutputs& out; ///< 統計と提出数の書き込み先。
    FiberResources& cache; ///< この ResourceManager の繊維資源。
    FiberPassMode mode; ///< 描くモード (色・GBuffer・速度・影・選択)。
    const math::Frustum* lightFrustum = nullptr; ///< 影モードの光源視錐台。影以外は null。
    bool wireframe = false; ///< 色パスでワイヤーフレーム表示か。
    renderer::ResourceHandle<renderer::PipelineStateTag> colorPipeline; ///< 色パスで使うパイプライン状態。
};

/// @brief 繊維 1 つの描画に使うシェーダー・描き方の決定結果。
struct FiberDraw {
    bool drawFins = false; ///< ひれを描くか。
    bool drawShells = false; ///< 殻を描くか。
    bool drawBlades = false; ///< 葉を描くか。
    bool skinned = false; ///< スキニング (骨による変形) 付きの繊維か。
    bool shellPreSkinned = false; ///< 殻がスキニング済みの頂点バッファを使うか。
    bool bladeStrip = false; ///< 葉をトライアングルストリップで描くか。
    decltype(RenderFiberInput::skinnedVertices) skinnedVertices; ///< スキニング済みの頂点バッファ (殻用)。
    renderer::ResourceHandle<renderer::ShaderTag> shellShader; ///< 殻のシェーダー。使わなければ無効。
    renderer::ResourceHandle<renderer::ShaderTag> finShader; ///< ひれのシェーダー。使わなければ無効。
    renderer::ResourceHandle<renderer::ShaderTag> bladeShader; ///< 葉のシェーダー。使わなければ無効。
    ResourceHandle<BufferTag> bladeIndices; ///< 葉のインデックスバッファ。無ければ無効。
};

/// @brief 影モードなら影用、それ以外なら通常の提出関数で描画命令を提出する。
void SubmitFiberCall(const FiberPassScope& scope, renderer::DrawCall& call)
{
    if (scope.mode == FiberPassMode::SHADOW) {
        SubmitCountedShadow(scope.ctx, scope.out, call);
    } else {
        SubmitCounted(scope.ctx, scope.out, call);
    }
}

/// @brief 資源・パイプライン・カメラ定数・描画先を用意する。描けないなら false。
/// @param[in,out] ctx 描画の文脈。
/// @param[in] mode 描くモード。
/// @param[in] lightFrame 影モードの光源カメラ。影以外は null。
/// @param[out] scope 用意した共通状態 (戻り値が true のときだけ有効)。
bool PrepareFiberPass(const RenderViewInputs& ctx, FiberPassMode mode, const PerFrameCB* lightFrame, FiberPassScope& scope)
{
    auto& resources = ctx.resources;
    auto& cache = scope.cache;
    // 資源がまだ作られていない (初期化前やデバイス再作成直後) 場合は描かずに戻る。モードごとに必要な資源も以降で確認する。
    if (!cache.m_material.IsValid() || !cache.m_frame.IsValid() || !cache.m_pipeline.IsValid()) {
        return false;
    }
    if (mode == FiberPassMode::VELOCITY && !cache.m_motion.IsValid()) {
        return false;
    }
    if (mode == FiberPassMode::COLOR && ctx.isDeferred && !cache.m_deferredPipeline.IsValid()) {
        return false;
    }
    scope.mode = mode;
    // ワイヤーフレーム表示は色パスのときだけ。専用の PSO に差し替える。
    scope.wireframe = mode == FiberPassMode::COLOR && ctx.settings.IsWireframe();
    scope.colorPipeline = scope.wireframe
        ? GetOrCreateMaterialPSO(resources, BlendMode::OPAQUE_BLEND, true, 0, 0.0f, renderer::MaterialFillMode::WIREFRAME)
        : (ctx.isDeferred ? cache.m_deferredPipeline : cache.m_pipeline);
    // カメラ定数 (ビュー・射影行列など) を作って GPU へ書く。影モードでは光源から見た値、それ以外は TAA のジッターを含む通常カメラの値を使う。
    const auto cameraData = lightFrame ? *lightFrame
        : MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    resources.Update(ctx.handles.frameCB, &cameraData, sizeof(cameraData));
    // 描画先をモードごとに決めて設定する。GBuffer・速度・HDR の 3 つで、影と選択マスクは呼び出し側がすでに描画先を設定済み。
    if (mode != FiberPassMode::SHADOW && mode != FiberPassMode::SELECTION) {
        std::string_view target = mode == FiberPassMode::GBUFFER ? resname::GBUFFER
            : mode == FiberPassMode::VELOCITY ? resname::VELOCITY : resname::HDR;
        if (!ctx.Res().Target(target).IsValid()) {
            return false;
        }
        ctx.commands.SetRenderTarget(ctx.Res().Target(target), resources);
    }
    return true;
}

/// @brief 繊維が距離・視錐台・オクルージョンのどれかで描画対象から外れるかを判定する。
/// @param[in] scope 共通状態。統計カウンターは scope.out に加算する。
/// @param[in] surface 判定する繊維。
/// @return 描かずに飛ばすなら true。
bool IsFiberCulled(const FiberPassScope& scope, const RenderFiberInput& surface)
{
    auto& ctx = scope.ctx;
    auto& out = scope.out;
    // 境界球 (中心と半径) があるものは、ここで見えるかどうかを判定して、見えなければ描かずに次へ進む。
    if (!surface.hasBounds) {
        return false;
    }
    const WorldBounds bounds{surface.boundsCenter, surface.boundsRadius};
    // 影モードは光源の視錐台との交差だけを見る。距離・オクルージョンの判定は行わない。
    if (scope.lightFrustum) {
        return !scope.lightFrustum->IntersectsSphere(bounds.center, bounds.radius);
    }
    // 通常モードの判定を順に行う。遠すぎる物 (距離カリング) → カメラの視錐台の外 (視錐台カリング) → 他の物に隠れている物 (オクルージョンカリング)。
    // 統計は色パスのときだけ加算する。
    const bool countStats = scope.mode == FiberPassMode::COLOR;
    if (!IsWithinDrawDistance(CullingView(ctx), {bounds.center, bounds.radius, ctx.hasLayerCullDistances && ctx.cullLayerDistances[surface.layer] > 0 ? ctx.cullLayerDistances[surface.layer] : ctx.cullMaxDistance})) {
        if (countStats) {
            ++out.statsDistanceCulled;
        }
        return true;
    }
    if (ctx.frustumCullingEnabled && ctx.cameraFrustum
        && !ctx.cameraFrustum->IntersectsSphere(bounds.center, bounds.radius)) {
        if (countStats) {
            ++out.statsFrustumCulled;
        }
        return true;
    }
    if (scope.mode != FiberPassMode::SELECTION
        && IsViewOccluded(ctx, bounds.center, bounds.radius > 0
            ? bounds.radius + std::max(ctx.cullingBoundsPadding, 0.0f) : 0)) {
        if (countStats) {
            ++out.statsOcclusionCulled;
        }
        return true;
    }
    return false;
}

/// @brief 距離 LOD を frame へ反映する。遠距離を超えたら描かないので false。
/// @param[in] fiber 繊維の設定 (LOD の距離と層数)。
/// @param[in] distance LOD の基準点とカメラの距離 [m]。
/// @param[out] frame 層数と lod.x / lod.y を書き換えるフレーム定数。
bool ApplyDistanceLod(const FiberDrawSettings& fiber, float distance, FiberFrameCB& frame)
{
    const float sparseStart = fiber.m_terrainSparseLodStart;
    const bool sparseTerrain = sparseStart > 0.0f && distance >= sparseStart;
    // 距離 LOD が有効なとき、近距離から遠距離にかけて層数と根元数を減らし、遠距離を超えたら描かない。
    const float nearDistance=std::max(fiber.m_lodNear,0.0f);
    const float farDistance=std::max(fiber.m_lodFar,nearDistance+0.1f);
    if (distance>=farDistance) {
        return false;
    }
    frame.m_shellCount=static_cast<float>(renderer::FiberLodShellCount(fiber.m_shellCount,fiber.m_minShellCount,distance,nearDistance,farDistance));
    const float t=std::clamp((distance-nearDistance)/(farDistance-nearDistance),0.0f,1.0f);
    // lod.x は葉の「提出する割合」で、遠距離で 1.0 から 0.25 まで減らす。lod.y は遠距離の手前 10% の区間で 1 から 0 へ落とす係数で、端で急に消えないようにする。
    frame.m_lod.x=1.0f-0.75f*t;
    frame.m_lod.y=std::clamp((farDistance-distance)/(0.1f*(farDistance-nearDistance)),0.0f,1.0f);
    // 地形の疎なバッファへ切り替わる距離がある場合は、切り替え前後で密度が揃うように割合を上書きする。
    if (sparseStart > 0.0f) {
        // 生成済み根元の先頭を使い、疎なバッファへ切り替わる前後で同じ密度にする。
        const float start = sparseTerrain ? sparseStart : nearDistance;
        const float end = sparseTerrain ? farDistance : sparseStart;
        const float fraction = sparseTerrain ? 0.25f : TERRAIN_SPARSE_BLADE_DENSITY_SCALE;
        frame.m_lod.x = std::lerp(1.0f, fraction, std::clamp((distance - start) / (end - start), 0.0f, 1.0f));
    }
    return true;
}

/// @brief 繊維 1 つのフレーム定数 (層数・LOD・葉の分割数・ハイブリッド) を今フレームの距離に合わせて作る。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in] drawBlades 葉を描くか。
/// @param[out] frame 作ったフレーム定数。
/// @return 遠すぎて描かないなら false。
bool BuildFiberFrame(const FiberPassScope& scope, const RenderFiberInput& surface, bool drawBlades, FiberFrameCB& frame)
{
    const auto& fiber = surface.settings;
    const auto& ctx = scope.ctx;
    // フレーム定数をコピーし、層数と LOD (遠いほど軽くする設定) を今フレームの距離に合わせて書き換える。
    frame = surface.frame;
    frame.m_shellCount = static_cast<float>(std::clamp(fiber.m_shellCount, 1, 64));
    // LOD の基準点とカメラの距離。以降の LOD の計算はこの距離を使う。
    const float distance=(surface.lodCenter-ctx.camera.m_position).Length();
    const float sparseStart = fiber.m_terrainSparseLodStart;
    const bool sparseTerrain = sparseStart > 0.0f && distance >= sparseStart;
    if (fiber.m_distanceLod && !ApplyDistanceLod(fiber, distance, frame)) {
        return false;
    }
    // 葉の分割数。影は専用の設定があればそれを使い、1〜6 の範囲に収める (インデックスバッファが 6 本のため)。疎な地形の遠景では 1 に固定する。
    if (drawBlades) {
        const int segments = scope.mode == FiberPassMode::SHADOW && fiber.m_shadowBladeSegments > 0
            ? fiber.m_shadowBladeSegments : fiber.m_bladeSegments;
        frame.m_lod.z = sparseTerrain ? 1.0f : static_cast<float>(std::clamp(segments, 1, 6));
    }
    // 影は層の隙間が見えにくく、カスケード・光源の面の数だけ全層を描くので層数を別に絞る。層間隔は fiberShellCount から求まるので視差の上乗せも自動で太る。
    if (scope.mode == FiberPassMode::SHADOW) {
        frame.m_shellCount = std::min(frame.m_shellCount, static_cast<float>(std::clamp(fiber.m_shadowShellCount, 1, 64)));
    }
    // 殻とひれを併用するモードかどうかをシェーダーへ伝える。
    frame.m_hybrid = fiber.m_mode == FiberRenderMode::HYBRID ? 1.0f : 0.0f;
    return true;
}

/// @brief 殻・ひれ・葉のシェーダーを取得し、スキニング済み頂点を解決する。描けないなら false。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in,out] draw drawFins / drawShells / drawBlades / skinned を入力とし、シェーダーと頂点を書く。
bool ResolveFiberShaders(const FiberPassScope& scope, const RenderFiberInput& surface, FiberDraw& draw)
{
    const auto mode = scope.mode;
    auto& resources = scope.ctx.resources;
    // スキニング (骨による変形) 済みの頂点が準備できていれば、殻はそれを使う。準備できていない場合は描かずに次へ進む。速度モードは前フレームとの比較のため常にシェーダー側で変形する。
    draw.skinnedVertices = surface.skinnedVertices;
    if (draw.skinned && draw.drawShells && surface.preparedSkinning && mode != FiberPassMode::VELOCITY
        && !ResolvePreparedSkinningOutput(surface.preparedSkinning, surface.preparedSkinningWrite, draw.skinnedVertices)) {
        return false;
    }
    draw.shellPreSkinned = draw.skinned && draw.skinnedVertices.IsValid() && mode != FiberPassMode::VELOCITY;
    // 今回使う 3 種類 (殻・ひれ・葉) のシェーダーを取得する。葉はスキニング非対応なので、スキンドなら使わない。
    const auto* appearance = surface.appearance.get();
    if (draw.drawShells) {
        draw.shellShader = GetFiberShader(scope.cache, resources, mode, FiberShape::SHELL, draw.skinned && !draw.shellPreSkinned, appearance);
    }
    if (draw.drawFins) {
        draw.finShader = GetFiberShader(scope.cache, resources, mode, FiberShape::FIN, draw.skinned, appearance);
    }
    if (draw.drawBlades && !draw.skinned) {
        draw.bladeShader = GetFiberShader(scope.cache, resources, mode, FiberShape::BLADE, false, appearance);
    }
    // どのシェーダーも使えない (読み込み失敗など) ならこの繊維は描けないので飛ばす。
    return draw.shellShader.IsValid() || draw.finShader.IsValid() || draw.bladeShader.IsValid();
}

/// @brief 葉の描き方 (三角形リスト・ストリップ・インデックス付き) を決める。lod.w=1 はインスタンス描画の方式を表す。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in,out] draw bladeStrip と bladeIndices を書く。
/// @param[in,out] frame lod.w を書く。
void ChooseBladeDrawStyle(const FiberPassScope& scope, const RenderFiberInput& surface, FiberDraw& draw, FiberFrameCB& frame)
{
    if (!draw.bladeShader.IsValid()) {
        return;
    }
    frame.m_lod.w = 0.0f;
    const auto geometryMode = scope.ctx.settings.rasterGeometryMode;
    if (geometryMode == RasterGeometryMode::TRIANGLE_LIST) {
        return;
    }
    // 専用シェーダーがインスタンス方式に対応していないなら、従来の三角形リストのままにする。
    const bool customBladeShader = surface.appearance
        && surface.appearance->shaders[static_cast<size_t>(scope.mode) * 2] == draw.bladeShader;
    if (customBladeShader && !scope.ctx.resources.Shaders().GetCapabilities(draw.bladeShader).SupportsInstancedFiberBlade()) {
        return;
    }
    draw.bladeStrip = geometryMode == RasterGeometryMode::TRIANGLE_STRIP;
    if (geometryMode == RasterGeometryMode::INDEXED_FIBER_LIST) {
        draw.bladeIndices = GetFiberBladeIndexBuffer(scope.cache, static_cast<uint32_t>(frame.m_lod.z));
    }
    if (draw.bladeStrip || draw.bladeIndices.IsValid()) {
        frame.m_lod.w = 1.0f;
    }
}

/// @brief 材質の定数バッファを結び付ける。素材が独自パラメーターを持つならその定数バッファを使う。
/// @param[in,out] call 結び付け先の描画命令。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
void BindFiberMaterial(renderer::DrawCall& call, const FiberPassScope& scope, const RenderFiberInput& surface)
{
    auto& resources = scope.ctx.resources;
    auto& cache = scope.cache;
    const auto& settings = surface.material;
    call.constantBuffers[cb::MATERIAL] = cache.m_material;
    // 素材が独自の材質パラメーターを持つ場合は、その定数バッファを使う。先頭の標準部分だけ今回の設定で上書きし、変化があるときだけ送る。
    if (!surface.appearance || surface.appearance->params.size() < sizeof(settings)) {
        return;
    }
    const auto& appearance = *surface.appearance;
    if (appearance.materialCB.IsValid()
        && std::memcmp(appearance.params.data(), &settings, sizeof(settings)) == 0) {
        call.constantBuffers[cb::MATERIAL] = appearance.materialCB;
        return;
    }
    auto bytes = appearance.params;
    std::memcpy(bytes.data(), &settings, sizeof(settings));
    const auto* buffer = resources.Get(cache.m_appearanceMaterial);
    if (!buffer || buffer->GetSize() < bytes.size()) {
        if (cache.m_appearanceMaterial.IsValid()) {
            resources.Release(cache.m_appearanceMaterial);
        }
        cache.m_appearanceMaterial = resources.Buffers().CreateConstant(static_cast<uint32_t>(bytes.size()));
        cache.m_appearanceBytes.clear();
    }
    if (cache.m_appearanceBytes != bytes) {
        resources.Update(cache.m_appearanceMaterial, bytes.data(), static_cast<uint32_t>(bytes.size()));
        cache.m_appearanceBytes = std::move(bytes);
    }
    call.constantBuffers[cb::MATERIAL] = cache.m_appearanceMaterial;
}

/// @brief 色パスの照明用の資源 (光源・影・IBL 環境光) を結び付ける。
void BindFiberColorResources(renderer::DrawCall& call, const RenderViewInputs& ctx)
{
    call.constantBuffers[cb::LIGHT] = ctx.handles.lightCB;
    call.constantBuffers[cb::SHADOW] = ctx.handles.shadowCB;
    call.constantBuffers[cb::ADVANCED_GRAPHICS] = ctx.handles.advancedGraphicsCB;
    BindForwardShadingResources(call, ctx);
    call.textures[srv::SHADOW] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    call.textures[srv::IBL_IRRADIANCE] = ctx.handles.iblIrradiance;
    call.textures[srv::IBL_PREFILTER] = ctx.handles.iblPrefilter;
    call.textures[srv::IBL_BRDF_LUT] = ctx.handles.iblBrdfLut;
}

/// @brief 速度モードの定数 (前フレームの変形・TAA ジッター) を送り、深度などを結び付ける。
/// @param[in,out] call 結び付け先の描画命令。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in] frame 今フレームのフレーム定数。
/// @param[in] drawBlades 葉を描くか (履歴の識別に使う頂点の種類が変わる)。
void BindFiberVelocity(renderer::DrawCall& call, const FiberPassScope& scope, const RenderFiberInput& surface,
                       const FiberFrameCB& frame, bool drawBlades)
{
    auto& ctx = scope.ctx;
    auto& resources = ctx.resources;
    // 速度モードは前フレームとの差から動きベクトルを作る。履歴を進めて前フレームの変形を取り出し、モーション定数へ詰める。
    const uint64_t geometryIdentity = drawBlades
        ? (static_cast<uint64_t>(surface.blades.m_blades.gen)<<32)|surface.blades.m_blades.id
        : (static_cast<uint64_t>(surface.vertices.gen)<<32)|surface.vertices.id;
    auto& history = AdvanceFiberHistory(scope.cache, surface, ctx, frame, geometryIdentity);
    const auto& prev = history.m_previous;
    FiberMotionCB motion{};
    motion.m_previousWorld = prev.m_world;
    motion.m_previousNormal = math::Matrix4::InverseTransposeAffine(prev.m_world);
    motion.m_previousWindTime = {prev.m_wind.x, prev.m_wind.y, prev.m_wind.z, prev.m_time};
    motion.m_previousShape = {prev.m_length, prev.m_windResponse, prev.m_maxBend, prev.m_gravityBend};
    motion.m_previousGust = {prev.m_turbulence, prev.m_pulseFrequency, 0.0f, 0.0f};
    // 履歴が有効で、スキンドなら前フレームの骨行列も有効なときだけ 1 を立てる。無効なら速度は 0 として扱う。TAA のジッターも渡す。
    motion.m_motion = {ctx.taaJitterNdcX, ctx.taaJitterNdcY, history.m_valid && (!surface.skinned || surface.validPreviousSkin) ? 1.0f : 0.0f, 0.0f};
    UploadIfChanged(resources, scope.cache.m_motion, scope.cache.m_uploadedMotion, motion);
    call.constantBuffers[cb::FIBER_MOTION] = scope.cache.m_motion;
    call.constantBuffers[cb::ADVANCED_GRAPHICS] = ctx.handles.advancedGraphicsCB;
    call.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
}

/// @brief 描画命令の共通部分 (PSO・定数バッファ・フロー・骨行列・モード別の資源) を組み立てる。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in] draw 描き方の決定結果。
/// @param[in] frame 今フレームのフレーム定数。
renderer::DrawCall BuildFiberCall(const FiberPassScope& scope, const RenderFiberInput& surface,
                                  const FiberDraw& draw, const FiberFrameCB& frame)
{
    auto& ctx = scope.ctx;
    const auto mode = scope.mode;
    // 描画コマンドを組み立てる。PSO と定数バッファの割り当て (カメラ・オブジェクト・材質など) を最初に決める。
    renderer::DrawCall call;
    call.pipelineState = scope.cache.m_pipeline;
    if (mode == FiberPassMode::COLOR) {
        // Deferred は GBuffer の深度を転写済み。DEPTH_SKY (等しい深度も通す) / 読取専用で固有の繊維照明を上書きする。
        call.pipelineState = scope.colorPipeline;
    }
    call.constantBuffers[cb::CAMERA] = ctx.handles.frameCB;
    call.constantBuffers[cb::OBJECT] = ctx.handles.objectCB;
    BindFiberMaterial(call, scope, surface);
    call.constantBuffers[cb::FIBER_FRAME] = scope.cache.m_frame;
    call.constantBuffers[cb::FIBER_CONTACT] = scope.cache.m_contacts;
    // 局所 FlowField は VS の t2 (vsBuffers[1])、Baked の速度場アトラスは t26。GPU 粒子と同じ組。
    // 局所フローフィールド (風などの流れ) と、ベイクした速度場アトラスをシェーダーへ渡す。
    call.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = surface.flows;
    call.textures[srv::VELOCITY_FIELD] = surface.velocityField;
    // スキニング用の骨行列 (今フレームと前フレーム) を渡す。
    if (draw.skinned) {
        call.constantBuffers[cb::SKINNING]=surface.skin;
        call.constantBuffers[cb::FIBER_PREVIOUS_SKINNING]=surface.previousSkin;
    }
    if (mode==FiberPassMode::SELECTION) {
        call.pipelineState=scope.cache.m_pipeline;
    }
    // 色パスは光源・影・IBL (環境光) などの照明用の資源をまとめて渡す。
    if (mode == FiberPassMode::COLOR) {
        BindFiberColorResources(call, ctx);
    }
    if (mode == FiberPassMode::VELOCITY) {
        BindFiberVelocity(call, scope, surface, frame, draw.drawBlades);
    }
    return call;
}

/// @brief ひれ (薄い板状の描画物) を、専用の頂点・インデックスバッファで描く。
void SubmitFiberFins(const FiberPassScope& scope, const RenderFiberInput& surface, const FiberDraw& draw, renderer::DrawCall& call)
{
    if (!draw.finShader.IsValid()) {
        return;
    }
    const auto& fins = surface.fins;
    if (!fins.m_vertices.IsValid() || !fins.m_indices.IsValid()) {
        return;
    }
    call.shader = draw.finShader;
    call.vertexBuffer = fins.m_vertices;
    call.indexBuffer = fins.m_indices;
    call.indexCount = fins.m_indexCount;
    SubmitFiberCall(scope, call);
}

/// @brief 殻を描く。元メッシュを層の数だけインスタンス描画して重ねる。スキニング済みなら頂点バッファを差し替える。
void SubmitFiberShells(const FiberPassScope& scope, const RenderFiberInput& surface, const FiberDraw& draw,
                       const FiberFrameCB& frame, renderer::DrawCall& call)
{
    if (!draw.shellShader.IsValid()) {
        return;
    }
    call.shader = draw.shellShader;
    call.vertexBuffer = draw.shellPreSkinned ? draw.skinnedVertices : surface.vertices;
    if (draw.shellPreSkinned && surface.preparedSkinning) {
        call.preparedSkinning = surface.preparedSkinning;
        call.preparedSkinningRow = surface.preparedSkinningWrite;
    }
    call.indexBuffer = surface.indices;
    call.indexCount = surface.indexCount;
    call.instanceCount = static_cast<uint32_t>(frame.m_shellCount);
    SubmitFiberCall(scope, call);
}

/// @brief 葉を描く。頂点バッファは持たず、葉の根元データから頂点シェーダーが形を作る。
void SubmitFiberBlades(const FiberPassScope& scope, const RenderFiberInput& surface, const FiberDraw& draw,
                       const FiberFrameCB& frame, renderer::DrawCall& call)
{
    if (!draw.bladeShader.IsValid()) {
        return;
    }
    call.preparedSkinning.reset();
    call.preparedSkinningRow = 0;
    const auto& blades=surface.blades;
    if (!blades.m_blades.IsValid() || blades.m_bladeCount == 0) {
        return;
    }
    // 頂点バッファなし。距離 LOD は先頭から提出する根元数を減らす。
    // 距離 LOD の割合ぶんだけ先頭から根元を提出する。0 になったらこの繊維は描かない。
    const auto bladeCount = static_cast<uint32_t>(static_cast<float>(blades.m_bladeCount) * frame.m_lod.x);
    if (bladeCount == 0) {
        return;
    }
    const auto segments = static_cast<uint32_t>(frame.m_lod.z);
    call.shader = draw.bladeShader;
    call.vertexBuffer = {};
    call.indexBuffer = draw.bladeIndices;
    call.indexCount = draw.bladeIndices.IsValid() ? segments * 6u : 0;
    call.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = blades.m_blades;
    if (draw.bladeStrip) {
        call.topology = PrimitiveTopology::TRIANGLE_STRIP;
    }
    // インスタンス方式は 1 本を左右 2 インスタンスで描く。そうでない方式は根元ごとに 12 頂点 × 分割数を並べる。
    if (frame.m_lod.w != 0.0f) {
        call.vertexCount = 2u * (segments + 1u);
        call.instanceCount = 2u * bladeCount;
    } else {
        call.vertexCount = bladeCount * segments * 12u;
        call.instanceCount = 1;
    }
    SubmitFiberCall(scope, call);
}

/// @brief 繊維 1 つを、可視判定・LOD・シェーダー選択のあと殻・ひれ・葉として描く。
/// @param[in] scope 共通状態。
/// @param[in] surface 描く繊維。
void DrawFiberSurface(const FiberPassScope& scope, const RenderFiberInput& surface)
{
    auto& ctx = scope.ctx;
    auto& out = scope.out;
    auto& resources = ctx.resources;
    const auto mode = scope.mode;
    // カメラが見るレイヤー (ビットマスク) に含まれない繊維は描かない。レイヤーは 0〜31 の 32 個。
    if (surface.layer >= 32 || (ctx.cullingMask & (1u << surface.layer)) == 0) {
        return;
    }
    if (mode == FiberPassMode::SELECTION && !surface.selected) {
        return;
    }
    const auto& fiber = surface.settings;
    // 接触 (踏まれて倒れる表現などの入力) の定数を、変化があるときだけ送る。
    UploadIfChanged(resources, scope.cache.m_contacts, scope.cache.m_uploadedContacts, surface.contacts);
    FiberDraw draw;
    draw.drawFins = fiber.m_mode == FiberRenderMode::FIN
        || (fiber.m_mode == FiberRenderMode::HYBRID && mode != FiberPassMode::SHADOW);
    draw.drawShells = fiber.m_mode == FiberRenderMode::SHELL || fiber.m_mode == FiberRenderMode::HYBRID;
    draw.drawBlades = fiber.m_mode == FiberRenderMode::BLADE;
    draw.skinned = surface.skinned;
    // オブジェクト定数 (ワールド行列など) はコピーして使う。ワイヤーフレームのときは照明の扱いだけ書き換える。
    auto object = surface.object;
    if (scope.wireframe) {
        object.objectParams.y = ctx.settings.IsUnlit() ? 2.0f : 1.0f;
    }
    if (mode == FiberPassMode::SHADOW && !surface.cast) {
        return;
    }
    // 統計用に、色パスのときだけ描画対象数を数える。他のモードで数えると同じ物を何度も数えてしまう。
    if (mode == FiberPassMode::COLOR) {
        ++out.statsTotalObjects;
    }
    FiberFrameCB frame;
    if (IsFiberCulled(scope, surface) || !BuildFiberFrame(scope, surface, draw.drawBlades, frame)
        || !ResolveFiberShaders(scope, surface, draw)) {
        return;
    }
    ChooseBladeDrawStyle(scope, surface, draw, frame);
    // ここまでで決めた値を定数バッファへ書き込む。以降は描画コマンド (DrawCall) に、使うシェーダー・バッファ・テクスチャを順に詰めて提出する。
    resources.Update(ctx.handles.objectCB, &object, sizeof(object));
    UploadIfChanged(resources, scope.cache.m_material, scope.cache.m_uploadedMaterial, surface.material);
    UploadIfChanged(resources, scope.cache.m_frame, scope.cache.m_uploadedFrame, frame);
    auto call = BuildFiberCall(scope, surface, draw, frame);
    SubmitFiberFins(scope, surface, draw, call);
    SubmitFiberShells(scope, surface, draw, frame, call);
    SubmitFiberBlades(scope, surface, draw, frame, call);
}

void ExecuteFiberGeometry(const RenderViewInputs& ctx, RenderPassOutputs& out, FiberPassMode mode,
    const PerFrameCB* lightFrame = nullptr, const math::Frustum* lightFrustum = nullptr)
{
    // 繊維 (毛・草・ひれ状の描画物) を 1 モードぶん描く本体。色・GBuffer・速度・影・選択マスクの全モードがここを通る。
    // 可視判定 (レイヤー・距離・視錐台・オクルージョン) と LOD を決めたうえで、殻 (shell)・ひれ (fin)・葉 (blade) を描画コマンドとして提出する。
    // lightFrame / lightFrustum は影モードのとき、光源から見たカメラと視錐台として渡される。
    // 描く繊維が 1 つも無ければ何もしない。
    if (!ctx.renderInputs || ctx.renderInputs->View().fibers.empty()) {
        return;
    }
    FiberPassScope scope{ctx, out, GetFiberResources(ctx.resources), mode, lightFrustum};
    if (!PrepareFiberPass(ctx, mode, lightFrame, scope)) {
        return;
    }
    // ここから繊維 1 つごとの処理。可視判定を通ったものだけが、最後の描画提出まで進む。
    for (const auto& surface : ctx.renderInputs->View().fibers) {
        DrawFiberSurface(scope, surface);
    }
}
/// @brief 繊維の 1 モードぶんの PSO 要求を、ExecuteFiberGeometry の分岐と同じ規則で集める。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と設定。
/// @param[in] mode 要求する描画モード。
/// @param[in] targets 描画先。無効なハンドルは読み飛ばす。
void RequestFiberGeometry(PipelineRequestSink& sink, const RenderViewInputs& ctx, FiberPassMode mode,
                          std::span<const ResourceHandle<RenderTargetTag>> targets)
{
    // 描画の前に必要な PSO を先に作っておくための要求を集める。ExecuteFiberGeometry と同じ条件で、どのシェーダーとトポロジーの組が使われるかを調べて sink へ登録する。
    // 繊維が無ければ要求することも無い。
    if (!ctx.renderInputs || ctx.renderInputs->View().fibers.empty()) {
        return;
    }
    auto& resources = ctx.resources;
    auto& cache = resources.Lifetime().AcquireOwnedSystem<FiberResources>();
    const bool wireframe = mode == FiberPassMode::COLOR && ctx.settings.IsWireframe();
    const auto pipeline = wireframe ? GetOrCreateMaterialPSO(resources, BlendMode::OPAQUE_BLEND, true, 0, 0.0f, renderer::MaterialFillMode::WIREFRAME)
        : mode == FiberPassMode::COLOR && ctx.isDeferred ? cache.m_deferredPipeline : cache.m_pipeline;
    // シェーダーと描画先ごとの要求を登録する小さな関数。無効なシェーダーや描画先は飛ばす。
    const auto request = [&](ResourceHandle<ShaderTag> shader, PrimitiveTopology topology) {
        for (const auto target : targets) {
            if (!shader.IsValid() || !target.IsValid()) {
                continue;
            }
            PipelineRequest item;
            item.shader = shader;
            item.pipelineState = pipeline;
            item.topology = topology;
            item.target = target;
            sink.Add(item);
        }
    };
    // 繊維ごとに、描画時と同じ規則で使うシェーダーを割り出す。
    for (const auto& surface : ctx.renderInputs->View().fibers) {
        if (surface.layer >= 32 || (ctx.cullingMask & (1u << surface.layer)) == 0) {
            continue;
        }
        if (mode == FiberPassMode::SHADOW && !surface.cast) {
            continue;
        }
        const auto& fiber = surface.settings;
        const bool drawFins = fiber.m_mode == FiberRenderMode::FIN
            || (fiber.m_mode == FiberRenderMode::HYBRID && mode != FiberPassMode::SHADOW);
        const bool drawShells = fiber.m_mode == FiberRenderMode::SHELL || fiber.m_mode == FiberRenderMode::HYBRID;
        const bool drawBlades = fiber.m_mode == FiberRenderMode::BLADE;
        const bool skinned = surface.skinned;
        const auto* appearance = surface.appearance.get();
        if (drawShells) {
            // スキニング済みの頂点が準備できているかは描画時に決まるので、変形をシェーダーで行う版と行わない版の両方を要求する。
            request(GetFiberShader(cache, resources, mode, FiberShape::SHELL, false, appearance), PrimitiveTopology::TRIANGLE_LIST);
            if (skinned) {
                request(GetFiberShader(cache, resources, mode, FiberShape::SHELL, true, appearance), PrimitiveTopology::TRIANGLE_LIST);
            }
        }
        if (drawFins) {
            request(GetFiberShader(cache, resources, mode, FiberShape::FIN, skinned, appearance), PrimitiveTopology::TRIANGLE_LIST);
        }
        // 葉は三角形リストに加え、ストリップ設定のときはストリップ用の要求も出す。
        if (drawBlades && !skinned) {
            const auto blade = GetFiberShader(cache, resources, mode, FiberShape::BLADE, false, appearance);
            request(blade, PrimitiveTopology::TRIANGLE_LIST);
            if (ctx.settings.rasterGeometryMode == RasterGeometryMode::TRIANGLE_STRIP) {
                request(blade, PrimitiveTopology::TRIANGLE_STRIP);
            }
        }
    }
}
}
void RequestFiberGBufferPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx)
{
    // GBuffer 描画先に対する繊維の PSO 要求を出す。
    const std::array targets{ctx.resourceRegistry.Target(resname::GBUFFER)};
    RequestFiberGeometry(sink, ctx, FiberPassMode::GBUFFER, targets);
}
void RequestFiberColorPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx)
{
    // HDR (色) 描画先に対する繊維の PSO 要求を出す。
    const std::array targets{ctx.resourceRegistry.Target(resname::HDR)};
    RequestFiberGeometry(sink, ctx, FiberPassMode::COLOR, targets);
}
void RequestFiberVelocityPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx)
{
    // 速度バッファに対する繊維の PSO 要求を出す。
    const std::array targets{ctx.resourceRegistry.Target(resname::VELOCITY)};
    RequestFiberGeometry(sink, ctx, FiberPassMode::VELOCITY, targets);
}
void RequestFiberShadowPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx,
                                 std::span<const ResourceHandle<RenderTargetTag>> targets)
{
    // 影用の描画先 (複数) に対する繊維の PSO 要求を出す。
    RequestFiberGeometry(sink, ctx, FiberPassMode::SHADOW, targets);
}
void FiberRenderPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // Forward の色パスで使う PSO の事前要求を出す。
    RequestFiberColorPipelines(sink, ctx);
}
void FiberRenderPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // フレームグラフへ、このパスが読み書きする資源を宣言する。HDR は読み書き、影・点光源影・ライトクッキーは読み取り。
    // 水媒質が計画されていれば水のアトラスも読み、画面空間のオクルージョン (AO) の読み取りも宣言する。
    builder.ReadWrite(resname::HDR).Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
    DeclareScreenSpaceOcclusionReads(builder, ctx);
}

bool FiberRenderPass::IsEnabled(const RenderViewInputs& ctx) const
{
    // 描く繊維があるときだけこのパスを有効にする。
    return ctx.renderInputs && !ctx.renderInputs->View().fibers.empty();
}
void ExecuteFiberSelectionMask(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // エディターの選択アウトライン用マスクへ、選択中の繊維を描く。
    ExecuteFiberGeometry(ctx, out, FiberPassMode::SELECTION);
}
void ExecuteFiberPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // Forward / Deferred の色パスとして繊維を HDR へ描く。
    ExecuteFiberGeometry(ctx, out, FiberPassMode::COLOR);
}
void ExecuteFiberGBufferPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // GBuffer パスとして繊維を描く。
    ExecuteFiberGeometry(ctx, out, FiberPassMode::GBUFFER);
}
void ExecuteFiberVelocityPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 速度パスとして繊維の動きベクトルを描く。TAA やモーションブラーが使う。
    ExecuteFiberGeometry(ctx, out, FiberPassMode::VELOCITY);
}
void SubmitFiberShadowCasters(const RenderViewInputs& ctx, RenderPassOutputs& out, const PerFrameCB& frame, const math::Frustum& frustum)
{
    // 影のパスから呼ばれ、繊維を影マップへ描く。frame と frustum は光源側のカメラと視錐台。
    ExecuteFiberGeometry(ctx, out, FiberPassMode::SHADOW, &frame, &frustum);
}
}
