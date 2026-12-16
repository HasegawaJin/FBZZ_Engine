/// @file    InstanceBatch.cpp
/// @brief   連続する同一の描画を 1 回の Instanced Draw へ束ねる。
/// @author  Hasegawa Jin
/// @date    2026-09-20
///
/// @see Docs/design/gpu-instancing.md
/// @note インスタンシング = 同じメッシュ・同じマテリアルの物体を、物体ごとの行列 (位置・回転・拡大) の配列と一緒に 1 回の描画命令でまとめて描く方式。
/// @note 描画命令の数 (ドローコール) が減るので CPU の負荷が下がる。1 フレームの流れでは、描画物を 1 つずつ登録 (Add) していき、
/// @note 連続して同じ描画が続く間は貯め、違う描画が来たら (または終わりで) まとめて 1 回の描画として出す (Flush)。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Visibility/GpuInstanceCulling.hpp>
#include <cstdlib>
#include <cstring>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <array>
#include <tuple>
#include <algorithm>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>

namespace fbzz::renderer {

namespace {

/// @brief インスタンス束ねが ResourceManager ごとに持つ GPU 資源の持ち主。
/// @note 寿命は IGpuResourceOwner のフックが持つ。Reset では ReleaseResources で返し、次の使用で作り直す。
struct InstanceBatchGpu final : IGpuResourceOwner {
    /// @note インスタンスバッファの貸出プール。フレームごとに列を分ける規則は DynamicBufferPool.hpp。
    /// @note 下限を 64 にするのは、束ねる価値が出るのが数十個からで、2 個の束に 16 個ぶんの枠を
    /// @note 何十本も抱えるより、少数の大きい枠を回した方が確保の本数が減るため。
    renderer::DynamicStructuredBufferPool instancePool{ 64 };
    GpuInstanceCulling instanceCulling; ///< 自分自身も持ち主として登録される。
    std::array<ResourceHandle<ShaderTag>, 3> deformedShaders{}; ///< GBuffer・Shadow・ObjectMask の変形インスタンス用シェーダー。
    bool deformedShadersLoaded = false; ///< deformedShaders を読み込み済みか。
    ResourceHandle<ShaderTag> objectMaskBase{}; ///< オブジェクトマスクの束ねる前のシェーダー (OBJECT_MASK_SHADER_PATH)。変種を選ぶときの照合に使う。
    bool objectMaskBaseLoaded = false; ///< objectMaskBase を読み込み済みか。
    std::array<ResourceHandle<ShaderTag>, 2> sceneBases{}; ///< GBuffer・Shadow の束ねる前のシェーダー (GBUFFER_SHADER_PATH・SHADOW_SHADER_PATH)。
    bool sceneBasesLoaded = false; ///< sceneBases を読み込み済みか。

    void CreateResources(ResourceManager&) override
    {
        // バッファは使う時に確保するので、ここでは何もしない。
        // 使う時に作る。ReleaseResources 後は空の状態から始まる。
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        // 借りていたバッファとカリングの資源を返し、読み込み済みのシェーダー情報も忘れる (次の使用で読み直す)。
        instancePool.ReleaseAll(resources);
        instanceCulling.Release(resources);
        deformedShaders = {};
        deformedShadersLoaded = false;
        objectMaskBase = {};
        objectMaskBaseLoaded = false;
        sceneBases = {};
        sceneBasesLoaded = false;
    }
};

/// 変形メッシュ (スキニングなどで頂点が動くもの) のインスタンス 1 つぶんの GPU 向けデータ。
struct DeformedInstanceData {
    math::Matrix4 world;  ///< ワールド行列。
    math::Matrix4 normal;  ///< 法線行列。
    uint32_t vertexIndex;  ///< 変形後頂点の先頭を指す頂点番号。
    uint32_t padding[3]{};  ///< 144 バイトへ合わせる詰め物。
};
static_assert(sizeof(DeformedInstanceData) == 144);

/// @brief オブジェクトマスクの束ねる前のシェーダーを返す。パスからの読み込みは初回だけ。
ResourceHandle<ShaderTag> ObjectMaskBaseShader(ResourceManager& resources)
{
    InstanceBatchGpu& cache = resources.Lifetime().AcquireOwnedSystem<InstanceBatchGpu>();
    if (!cache.objectMaskBaseLoaded) {
        cache.objectMaskBase = resources.Shaders().Load(OBJECT_MASK_SHADER_PATH);
        cache.objectMaskBaseLoaded = true;
    }
    return cache.objectMaskBase;
}

/// @brief GBuffer・Shadow の束ねる前のシェーダーを返す。パスからの読み込みは初回だけ。ResourceManager::Shaders().Load は同じパスなら同じハンドルを返す。
const std::array<ResourceHandle<ShaderTag>, 2>& SceneBaseShaders(ResourceManager& resources)
{
    InstanceBatchGpu& cache = resources.Lifetime().AcquireOwnedSystem<InstanceBatchGpu>();
    if (!cache.sceneBasesLoaded) {
        cache.sceneBases = {resources.Shaders().Load(GBUFFER_SHADER_PATH), resources.Shaders().Load(SHADOW_SHADER_PATH)};
        cache.sceneBasesLoaded = true;
    }
    return cache.sceneBases;
}

ResourceHandle<ShaderTag> DeformedShader(const ViewVisibility& view, ResourceHandle<ShaderTag> base)
{
    // 通常のシェーダー (GBuffer・シャドウ・オブジェクトマスク用) に対応する、変形メッシュのインスタンス描画用シェーダーを返す。
    // 対応するものが無い、または GPU インスタンシングや bindless (リソースを番号で参照する仕組み) が使えない環境では無効なハンドルを返す。
    ResourceManager& resources = view.core.Resources();
    if (!view.geometry.gpuInstancing || !view.core.Info().GetCapabilities().bindless) {
        return {};
    }
    // 3 種類のうちどれに当たるかを探す。3 は「該当なし」。
    size_t index = 3;
    const auto& sceneBases = SceneBaseShaders(resources);
    if (base == sceneBases[0]) {
        index = 0;
    }
    if (base == sceneBases[1]) {
        index = 1;
    }
    if (base == ObjectMaskBaseShader(resources)) {
        index = 2;
    }
    if (index == 3) {
        return {};
    }
    // 変形用シェーダー 3 種を初回だけまとめて読み込む。
    InstanceBatchGpu& cache = resources.Lifetime().AcquireOwnedSystem<InstanceBatchGpu>();
    if (!cache.deformedShadersLoaded) {
        const char* paths[] = {"Assets/Shaders/Pipeline/Deferred/GBufferDeformedInstanced.hlsl",
            "Assets/Shaders/Pipeline/Shadow/ShadowMapDeformedInstanced.hlsl",
            "Assets/Shaders/Pipeline/Mask/ObjectMaskDeformedInstanced.hlsl"};
        for (size_t i = 0; i < 3; ++i) {
            cache.deformedShaders[i] = resources.Shaders().Load(paths[i]);
        }
        cache.deformedShadersLoaded = true;
    }
    return resources.Get(cache.deformedShaders[index]) ? cache.deformedShaders[index] : ResourceHandle<ShaderTag>{};
}

/// @brief この束を Instanced Draw として出す価値があるか。
/// @note 2 個だと «ドロー 2 回» が «ドロー 1 回 + バッファ確保 + 128 バイト転送» に変わるだけで、
/// @note CPU 側の得が確実とは言えない。3 個から束ねる。
constexpr std::size_t kMinInstanceCount = 3;

RenderSkinningWriteReceipt* FindDeformedWrite(ResourceManager& resources, RenderPassOutputs& out, ResourceHandle<BufferTag> output)
{
    // スキニング (骨の動きで頂点を変形する処理) の GPU 書き込みの記録 (レシート) から、この出力バッファ (変形後の頂点) への書き込みを探す。
    // 見つかれば、すでに GPU で変形済みであることが確認できているので、描画側が毎回確認し直さずに済む。
    auto& receipt = out.skinningBatchReceipt;
    // 描画側の検索は小さな範囲に限る。書き込み数が多い大きなスキニングバッチは、通常のネイティブ側の検証に任せる。
    constexpr size_t MAX_MEMOIZED_OUTPUTS = 2;
    if (!receipt.ownedPath || receipt.writes.size() > MAX_MEMOIZED_OUTPUTS
        || receipt.resourceInstance != resources.GetInstanceId()
        || !receipt.resourceEpoch.IsCurrent(resources)
        || receipt.resourceFrame != resources.Lifetime().FrameStamp()) {
        return nullptr;
    }
    // 記録された書き込みのうち、この出力に対するもので、実際に記録され版が進んでいるものを返す。
    for (auto& write : receipt.writes) {
        if (write.output == output && write.recorded && write.resultingVersion > write.previousVersion) {
            return &write;
        }
    }
    return nullptr;
}

} // namespace

namespace {

/// @brief 行列以外の、インスタンス描画にまとめる条件を決める項目 (b1 の定数バッファ・テクスチャ・各バッファの束縛は別に比べる)。
/// instanceBuffer / instanceCount は束ね側が決めるので含めない。
auto BatchIdentity(const renderer::DrawCall& call)
{
    return std::tie(call.preparedSkinning, call.preparedSkinningRow, call.deformationSource, call.indirectReadBuffers,
        call.indexBuffer, call.shader, call.pipelineState, call.indexCount, call.vertexCount, call.startIndex,
        call.baseVertex, call.layer, call.topology, call.indirectArguments, call.indirectArgumentOffset,
        call.indirectCommandCount, call.indirectInstanceOffset, call.meshGroupCountX, call.meshGroupCountY,
        call.meshGroupCountZ, call.indirectReadTextures, call.vsRawBuffers, call.auxiliaryPsBuffers,
        call.meshletSelection, call.meshletPages);
}

/// @brief GPU カリングを使うか: 視錐台が渡され、視錐台カリングが有効で、描画モードが GPU 間接描画のとき。
bool UsesGpuCulling(const ViewVisibility& view, const math::Frustum* frustum)
{
    const auto mode = view.geometry.drawMode;
    return frustum && view.culling.frustumCullingEnabled
        && (mode == GeometryDrawMode::GPU_INDIRECT || mode == GeometryDrawMode::GPU_INSTANCE_INDIRECT);
}

/// @brief 変形後の頂点バッファが描画に使える状態か (内容があり、bindless の SRV 番号を持つ)。
bool IsDeformedBufferReady(ResourceManager& resources, ResourceHandle<BufferTag> handle)
{
    const auto* buffer = resources.Get(handle);
    return buffer && buffer->GetContentVersion() && buffer->GetBindlessSrvIndex() != INVALID_BINDLESS_INDEX;
}

/// @brief CPU で境界球を視錐台と比べ、画面の外の物体を束から取り除く (境界球の半径が 0 以下のものは残す)。
/// @return 束が空になったら true。
bool CullOutsideFrustum(const math::Frustum& frustum, const std::vector<math::Vector4>& bounds,
    std::vector<PerObjectCB>& pending, std::vector<ResourceHandle<BufferTag>>& vertices)
{
    size_t write = 0;
    for (size_t i = 0; i < pending.size(); ++i) {
        const auto& sphere = bounds[i];
        if (sphere.w > 0 && !frustum.IntersectsSphere({sphere.x, sphere.y, sphere.z}, sphere.w)) {
            continue;
        }
        vertices[write] = vertices[i];
        pending[write++] = pending[i];
    }
    pending.resize(write);
    vertices.resize(write);
    return pending.empty();
}

} // namespace

bool IsSameInstanceBatch(const renderer::DrawCall& a, const renderer::DrawCall& b)
{
    // 2 つの描画命令 (DrawCall) が、行列以外はすべて同じ (= 1 回のインスタンス描画にまとめられる) かを返す。
    // メッシュ・シェーダー・パイプライン状態・テクスチャ・定数バッファなど、描画の中身を決めるものを 1 つずつ比べる。
    // 変形メッシュは頂点バッファを使わないので、変形元が無いときだけ頂点バッファも比べる。
    if (BatchIdentity(a) != BatchIdentity(b) || (!a.deformationSource.IsValid() && a.vertexBuffer != b.vertexBuffer)) {
        return false;
    }

    // 定数バッファは b1 (ObjectConstants) だけ、中身が物体ごとに違って当然なので見ない。
    for (std::size_t i = 0; i < a.constantBuffers.size(); ++i) {
        if (i != 1 && a.constantBuffers[i] != b.constantBuffers[i]) {
            return false;
        }
    }
    // テクスチャ・頂点シェーダーのバッファ・ピクセルシェーダーのバッファの束縛を、スロットごとに比べる。
    return a.textures == b.textures && a.vsBuffers == b.vsBuffers && a.psBuffers == b.psBuffers;
}

InstanceBatcher::InstanceBatcher(const ViewVisibility& view, RenderPassOutputs& out,
                                 renderer::ResourceHandle<renderer::ShaderTag> baseShader,
                                 renderer::ResourceHandle<renderer::ShaderTag> instancedShader,
                                  bool shadow, const math::Frustum* gpuFrustum)
    : m_view(view)
    , m_out(out)
    , m_baseShader(baseShader)
    , m_instancedShader(instancedShader)
    , m_shadow(shadow)
{
    // 1 つの描画パス (メインの不透明描画や影など) の間だけ生きる束ね役。baseShader は束ねる前のシェーダー、instancedShader は束ねた後に使うシェーダー。
    // shadow は影の描画か (統計の数え方が変わる)。gpuFrustum が与えられるとき、GPU 側で視錐台カリングも行える。
    m_gpuFrustum = gpuFrustum;
    // 変形メッシュ用のシェーダーがあれば、環境変数 FBZZ_DEFORMED_BATCH_READINESS_REUSE で「準備済みの確認結果の再利用」を切り替えられる (既定は有効、0 で無効)。
    m_deformedShader = DeformedShader(view, baseShader);
    if (m_deformedShader.IsValid()) {
        const char* mode = std::getenv("FBZZ_DEFORMED_BATCH_READINESS_REUSE");
        m_reuseDeformedReadiness = !mode || std::strcmp(mode, "0") != 0;
    }
}

InstanceBatcher::~InstanceBatcher()
{
    // 破棄の前に、貯めたままの描画をすべて出す。
    Flush();
}

bool InstanceBatcher::CheckDeformedReadiness(ResourceHandle<BufferTag> output)
{
    // 変形メッシュの変形後の頂点バッファ (output) が、描画に使える状態か (GPU が書き終えて内容があり、SRV 番号を持つか) を返す。
    // 確認済みなら結果を使い回して、毎回の確認の手間を省く。

    // GPU から書き込める生きたバッファかを調べる小さな関数。
    const auto liveGpuOutput = [&] {
        BufferResourceMetadata metadata;
        return m_view.core.Resources().Buffers().GetMetadata(output, metadata) && metadata.gpuWritable;
    };
    // 以前に「準備済み」と確認した記録があれば、バッファアクセスの同期だけして、それを再利用する。
    if (const auto* write = m_reuseDeformedReadiness ? FindDeformedWrite(m_view.core.Resources(), m_out, output) : nullptr; write && write->deformedInstancingReady) {
        const cpu_trace::SourceScope retainedWait(cpu_trace::Source::BATCH_DEFORMED,
            "InstanceBatcher::DeformedReadinessRetainedWait", true);
        m_view.core.Resources().Buffers().SynchronizeAccess(false);
        // 待っている間にシーンやリソースの変更が処理されることがあるので、再度記録を確かめる。GPU から書ける生きた出力は、書き込みをまたいでも SRV 番号と 0 でない版を保つ。
        const auto* current = FindDeformedWrite(m_view.core.Resources(), m_out, output);
        if (current && current->deformedInstancingReady && liveGpuOutput()) {
            const cpu_trace::SourceScope cacheHit(cpu_trace::Source::BATCH_DEFORMED, "InstanceBatcher::DeformedReadinessCacheHit");
            return true;
        }
    }
    // 記録が無い場合は、バッファそのものを調べる (内容の版が 0 でなく、SRV 番号がある = GPU が一度は書いている)。
    const auto* deformed = m_view.core.Resources().Get(output);
    const bool ready = deformed && deformed->GetContentVersion()
        && deformed->GetBindlessSrvIndex() != INVALID_BINDLESS_INDEX;
    // 準備済みと分かったら、次回から再利用できるよう記録に印を付ける。
    if (m_reuseDeformedReadiness && ready) {
        if (auto* write = FindDeformedWrite(m_view.core.Resources(), m_out, output); write && liveGpuOutput()) {
            write->deformedInstancingReady = true;
        }
    }
    return ready;
}

void InstanceBatcher::Add(const renderer::DrawCall& prototype, const PerObjectCB& object,
    const math::Vector4& worldSphere)
{
    // 描画物を 1 つ登録する。束ねられる描画なら貯め、束ねられないものや、直前の貯めたものと違う描画が来たら、貯めたぶんを先に出してから処理する。
    // prototype は描画命令の見本 (行列以外の内容)、object はその物体の行列などの定数、worldSphere はワールド空間の境界球 (GPU カリング用)。
    const cpu_trace::SourceScope traceSource(prototype.deformationSource.IsValid()
        ? cpu_trace::Source::BATCH_DEFORMED : cpu_trace::Source::BATCH_STATIC, "InstanceBatcher::Add");
    // LOD 遷移中は objectParams.x を PS が読む。per-instance に運べないので束ねない
    // (Docs/design/gpu-instancing.md §2.1)。
    // 束ねられる条件: 通常のインスタンス 1 つの単純な描画で、束ね後のシェーダーがあること。
    bool batchable = !prototype.preparedSkinning && m_instancedShader.IsValid()
        && prototype.shader == m_baseShader && object.objectParams.x == 0.0f
        && !prototype.instanceBuffer.IsValid() && prototype.instanceCount == 1
        && !prototype.indirectArguments.IsValid() && prototype.meshGroupCountX == 0;
    if (batchable && prototype.deformationSource.IsValid()) {
        // Get は CPU 描画完了を待つため、束ねられる候補だけ native の内容版を照合する。
        // 影の個別描画は通常の頂点入力を使い、変形後の SRV を読まない。ここで実体を取得すると
        // カスケードごとに描画キューが分断される。束ねるときだけ Flush 内で全員の SRV を確認する。
        batchable = m_deformedShader.IsValid() && (m_shadow || CheckDeformedReadiness(prototype.vertexBuffer));
    }

    // 束ねられないものは、順序を保つため貯めたものを先に出し、この描画を 1 つだけ出す。
    if (!batchable) {
        Flush();
        renderer::DrawCall call = prototype;
        BindObjectConstants(call, object);
        SubmitOne(call);
        return;
    }

    // 貯めているものと別の描画なら、貯めたものを先に出す。
    if (!m_pending.empty() && !IsSameInstanceBatch(m_prototype, prototype)) {
        Flush();
    }

    // 先頭の描画の見本を覚え、物体の行列・変形後の頂点・境界球を貯める。
    if (m_pending.empty()) {
        m_prototype = prototype;
    }
    m_pending.push_back(object);
    m_deformedVertices.push_back(prototype.vertexBuffer);
    m_gpuBounds.push_back(worldSphere);
}

bool InstanceBatcher::TrySubmitGpuStatic(const std::vector<PerObjectCB>& pending, const std::vector<math::Vector4>& bounds)
{
    std::vector<GpuCullInstance> gpuInstances;
    gpuInstances.reserve(pending.size());
    for (size_t i = 0; i < pending.size(); ++i) {
        gpuInstances.push_back({pending[i].world, pending[i].worldInvTranspose, bounds[i]});
    }
    renderer::DrawCall gpuCall = m_prototype;
    gpuCall.shader = m_instancedShader;
    BindObjectConstants(gpuCall, PerObjectCB{});
    if (!m_view.core.Resources().Lifetime().AcquireOwnedSystem<InstanceBatchGpu>().instanceCulling.SubmitStatic(m_view.core.Commands(), m_view.core.Info(), m_view.core.Resources(), *m_gpuFrustum, gpuInstances, gpuCall)) {
        return false;
    }
    // SubmitStatic が描画を積み終えているので、ここでは統計 (描画数・三角形数) だけを加算する。
    // gpuCall.instanceCount は GPU が書く個数の上限 (束の候補の数) なので掛けない。見積もった個数があればその個数で数える。
    AccumulateGpuSizedDrawStats(m_out, m_shadow, gpuCall, EstimateGpuVisibleInstances(bounds));
    return true;
}

bool InstanceBatcher::TrySubmitGpuDeformed(const std::vector<PerObjectCB>& pending, const std::vector<math::Vector4>& bounds,
    const std::vector<ResourceHandle<BufferTag>>& vertices)
{
    std::vector<GpuDeformedInstance> instances;
    instances.reserve(pending.size());
    for (size_t i = 0; i < pending.size(); ++i) {
        if (!IsDeformedBufferReady(m_view.core.Resources(), vertices[i])) {
            return false;
        }
        instances.push_back({pending[i].world, pending[i].worldInvTranspose,
            m_view.core.Resources().Get(vertices[i])->GetBindlessSrvIndex(), {}});
    }
    DrawCall call = m_prototype;
    call.shader = m_deformedShader;
    call.vertexBuffer = {};
    call.indirectReadBuffers = vertices;
    BindObjectConstants(call, PerObjectCB{});
    if (!m_view.core.Resources().Lifetime().AcquireOwnedSystem<InstanceBatchGpu>().instanceCulling.SubmitDeformed(m_view.core.Commands(), m_view.core.Info(), m_view.core.Resources(), {*m_gpuFrustum, instances, bounds}, call)) {
        return false;
    }
    // 静的メッシュの束と同じく、GPU が決める個数の上限では掛けず、見積もった個数で数える。
    AccumulateGpuSizedDrawStats(m_out, m_shadow, call, EstimateGpuVisibleInstances(bounds));
    return true;
}

std::optional<uint32_t> InstanceBatcher::EstimateGpuVisibleInstances(const std::vector<math::Vector4>& bounds) const
{
    // GPU が視錐台で選別した個数は、CPU へ読み戻さない (待ちが生じるため)。三角形数を数えるには個数の見積もりが要る。
    // Stats を表示しているフレームだけ、GPU の選別 (GpuDeformedInstanceCull.cs.hlsl の 6 平面と球の判定) と同じ判定で数え直す。
    // 影は配置物の影の間接描画と同じく見積もらない。見積もらない描画は三角形数へ足さず、GPU-sized draws として数える (AccumulateGpuSizedDrawStats)。
    if (m_shadow || !m_view.culling.cullingStatsRequested) {
        return std::nullopt;
    }
    uint32_t visible = 0;
    for (const auto& sphere : bounds) {
        if (m_gpuFrustum->IntersectsSphere({sphere.x, sphere.y, sphere.z}, sphere.w)) {
            ++visible;
        }
    }
    return visible;
}

void InstanceBatcher::Flush()
{
    // 貯めた描画をまとめて出す。
    // 試す順: (1) GPU カリング付き間接描画 (束が十分大きいとき) → (2) CPU で視錐台の外を省いた上での通常のインスタンス描画 → (3) 束ねる価値が無い・確保失敗なら 1 件ずつ描画。
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::BATCH_FLUSH, "InstanceBatcher::Flush");
    if (m_pending.empty()) {
        return;
    }

    // 吐き出す前に空にするのは、確保に失敗した経路が SubmitOne を呼ぶため。
    // 残したままだと Flush が再入して同じ束を二重に描く。
    // 貯めた内容を手元へ移す。
    std::vector<PerObjectCB> pending;
    pending.swap(m_pending);
    std::vector<math::Vector4> bounds;
    bounds.swap(m_gpuBounds);
    std::vector<ResourceHandle<BufferTag>> vertices;
    vertices.swap(m_deformedVertices);
    const bool deformedBatch = m_prototype.deformationSource.IsValid();

    // GPU カリングを使うか: 視錐台が渡され、視錐台カリングが有効で、描画モードが GPU 間接描画のとき。
    const bool gpuCulling = UsesGpuCulling(m_view, m_gpuFrustum);
    // (1a) 静的メッシュの束 (64 個以上): GPU で視錐台の外を省いて間接描画する。
    if (gpuCulling && !deformedBatch && pending.size() >= 64 && TrySubmitGpuStatic(pending, bounds)) {
        return;
    }
    // (1b) 変形メッシュの束 (32 個以上): 変形後の頂点バッファがすべて使える状態なら、同様に GPU カリング付きで描く。
    if (gpuCulling && deformedBatch && pending.size() >= 32 && TrySubmitGpuDeformed(pending, bounds, vertices)) {
        return;
    }
    // (2) GPU カリングを使えなかった (失敗や小さな束) 場合は、CPU で境界球を視錐台と比べ、画面の外の物体を取り除く。
    // 候補には画面の外の物体も含まれているので、このまま描くと無駄になる。
    if (gpuCulling && CullOutsideFrustum(*m_gpuFrustum, bounds, pending, vertices)) {
        return;
    }

    // 束ねて描けるか (3 個以上、変形メッシュなら全員の頂点バッファが使える状態) を調べ、行列を入れるバッファを借りる。
    renderer::ResourceHandle<renderer::StructuredBufferTag> instanceBuffer;
    const bool canUploadBatch = pending.size() >= kMinInstanceCount
        && (!deformedBatch || std::all_of(vertices.begin(), vertices.end(), [&](const auto handle) {
            return IsDeformedBufferReady(m_view.core.Resources(), handle);
        }));
    if (canUploadBatch) {
        instanceBuffer = m_view.core.Resources().Lifetime().AcquireOwnedSystem<InstanceBatchGpu>().instancePool.Acquire(
            m_view.core.Resources(), pending.size(), static_cast<std::uint32_t>(deformedBatch ? sizeof(DeformedInstanceData) : sizeof(PerInstanceData)));
    }

    if (!instanceBuffer.IsValid()) {
        // 束ねる価値が無い / 確保に失敗した。従来どおり 1 件ずつ出す。
        for (size_t i = 0; i < pending.size(); ++i) {
            renderer::DrawCall call = m_prototype;
            call.vertexBuffer = vertices[i];
            BindObjectConstants(call, pending[i]);
            SubmitOne(call);
        }
        return;
    }

    // 束ねて 1 回の描画命令にする。まず物体ごとの行列 (変形メッシュなら頂点番号も) を配列にして GPU バッファへ書き込み、
    // シェーダーを束ね用に差し替える。
    renderer::DrawCall call = m_prototype;
    if (deformedBatch) {
        std::vector<DeformedInstanceData> instances;
        instances.reserve(pending.size());
        for (size_t i = 0; i < pending.size(); ++i) {
            instances.push_back({pending[i].world,
                pending[i].worldInvTranspose, m_view.core.Resources().Get(vertices[i])->GetBindlessSrvIndex(), {}});
        }
        m_view.core.Resources().Update(instanceBuffer, instances.data(), instances.size() * sizeof(DeformedInstanceData));
        call.shader = m_deformedShader;
        call.vertexBuffer = {};
        call.indirectReadBuffers = std::move(vertices);
    } else {
        std::vector<PerInstanceData> instances;
        instances.reserve(pending.size());
        for (const PerObjectCB& object : pending) {
            instances.push_back({object.world, object.worldInvTranspose});
        }
        m_view.core.Resources().Update(instanceBuffer, instances.data(), instances.size() * sizeof(PerInstanceData));
        call.shader = m_instancedShader;
    }
    // 行列のバッファとインスタンス数を設定する。
    call.instanceBuffer = instanceBuffer;
    call.instanceCount = static_cast<std::uint32_t>(pending.size());
    // b1 は PS の objectParams (LOD ディザ) のためだけに束縛する。world / worldInvTranspose の
    // 枠は変種 VS が読まない (読むと束の全員が同じ場所に描かれるので、絵で即座に分かる)。
    BindObjectConstants(call, PerObjectCB{});

    // 描画命令を提出し、統計を加算する。インスタンス描画で減ったドローコール数 (束の数 - 1) も数える。
    m_view.core.Commands().Submit(call, m_view.core.Resources());
    AccumulateDrawStats(m_out, m_shadow, call);
    if (!call.indirectArguments.IsValid()) {
        ++m_out.stats.instancedBatches;
        m_out.stats.instancedDrawsSaved += static_cast<int>(pending.size()) - 1;
    }
}

void InstanceBatcher::SubmitOne(const renderer::DrawCall& call)
{
    // 束ねずに 1 つの描画を出す。影の描画か通常の描画かで、統計の数え方が違う。
    if (m_shadow) {
        SubmitCountedShadow(m_view.core, m_out, call);
    }
    else {
        SubmitCounted(m_view.core, m_out, call);
    }
}

void InstanceBatcher::BindObjectConstants(renderer::DrawCall& call, const PerObjectCB& object)
{
    // 物体ごとの定数 (ワールド行列など) を定数バッファへ書き込み、描画命令の b1 スロットに結び付ける。
    const auto objectCB = m_view.core.Resources().Lifetime().AcquireOwnedSystem<CommonRenderResources>().objectCB;

    // 同じ内容の載せ直しを飛ばす。同じ物体の submesh が連続する影の列で効く。
    if (!m_hasLastObject || std::memcmp(&m_lastObject, &object, sizeof(PerObjectCB)) != 0) {
        m_view.core.Resources().Update(objectCB, &object, sizeof(PerObjectCB));
        m_lastObject    = object;
        m_hasLastObject = true;
    }
    call.constantBuffers[cb::OBJECT] = objectCB;
}

void ReleaseInstanceBatchCaches(renderer::ResourceManager& resources)
{
    // インスタンス束ねが持つ GPU リソースを返す入口。

    // 終了処理など、持ち主を新しく作らずに返したい呼び出し側のための入口。Reset では持ち主のフックが返す。
    if (auto* gpu = resources.Lifetime().TryGetOwnedSystem<InstanceBatchGpu>()) {
        gpu->ReleaseResources(resources);
    }
}

} // namespace fbzz::renderer
