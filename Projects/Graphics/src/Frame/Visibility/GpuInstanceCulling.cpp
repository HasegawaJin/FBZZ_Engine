/// @file    GpuInstanceCulling.cpp
/// @brief   ビュー単位の GPU インスタンス選別と、インデックス付き間接描画の準備。
/// @author  Hasegawa Jin
/// @date    2026-10-10
/// @note 同じメッシュを多数並べた描画 (インスタンス描画) で、視錐台の外にあるインスタンスを GPU 上で取り除く。
/// @note 1 フレームの流れでは、描画物を集めて DrawCall にまとめた後・描画コマンドを出す前に呼ばれる。
/// @note 流れ: CPU がインスタンスの情報を GPU バッファへ書く → コンピュートシェーダーが視錐台の外のものを省いて見えるものだけを詰め直し、数を数える
/// @note → 描画は数を CPU に戻さず、GPU が書いた数をそのまま使う「間接描画」(ExecuteIndirect) で行う。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Visibility/GpuInstanceCulling.hpp>
#include "../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <array>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::renderer {
namespace {

/// 1 つのスレッドグループのスレッド数。シェーダー (GpuInstanceCull.cs.hlsl) の numthreads(64, 1, 1) と一致させる。
constexpr uint32_t CULL_THREADS_PER_GROUP = 64;
/// Dispatch の 1 軸あたりのグループ数の上限 (D3D12 の制限)。これと上のスレッド数の積が、1 回で扱えるインスタンス数の上限になる。
constexpr uint32_t MAX_CULL_GROUPS = 65535;
/// キュー提出 (描画スレッドへ積む方式) で扱うインスタンス数の上限。
constexpr size_t MAX_QUEUED_INSTANCES = 4096;
/// シェーダーに渡す各バッファのスロット番号 (SRV = 読み取り用、UAV = 書き込み用)。シェーダー側の宣言と同じ値を共有定義から使う。
constexpr size_t BOUNDS_SRV_SLOT = srv::INSTANCE_BOUNDS;
constexpr size_t INSTANCES_SRV_SLOT = srv::CULL_CANDIDATES;
constexpr size_t VIEW_SRV_SLOT = srv::CULL_VIEW;
constexpr size_t VISIBLE_INSTANCES_UAV_SLOT = StructuredUavIndex(uav::CULL_VISIBLE);
constexpr size_t DRAW_ARGUMENTS_UAV_SLOT = StructuredUavIndex(uav::CULL_ARGUMENTS);

/// 視錐台 (カメラが見える範囲を囲む 6 枚の平面) をシェーダーへ渡す形。平面は「法線 xyz と、原点からの距離 w」で表す。
struct CullView {
    std::array<math::Vector4, 6> planes{}; ///< ワールド空間の視錐台平面。xyz は単位法線、w は平面定数。
    uint32_t count = 0; ///< コンピュートシェーダーが照会する配置数。
    std::array<uint32_t, 3> padding{}; ///< GPU 側の 16 バイト境界に合わせる予約領域。
};
static_assert(sizeof(CullView) == 112);

/// 間接描画の引数。D3D12 の D3D12_DRAW_INDEXED_ARGUMENTS と同じ並びで、GPU が instanceCount を書き込む。
struct IndexedArguments {
    uint32_t indexCount = 0; ///< 1 インスタンスが読むインデックス数。
    uint32_t instanceCount = 0; ///< GPU が選別後に書く可視インスタンス数。
    uint32_t startIndex = 0; ///< 共有インデックスバッファ内の開始位置 [要素]。
    int32_t baseVertex = 0; ///< 各インデックスへ加える頂点バッファ内の基準位置 [頂点]。
    uint32_t startInstance = 0; ///< 選別後のバッファ内で描画を始めるインスタンスの添字。
};
static_assert(sizeof(IndexedArguments) == 20);

bool IsFiniteCullInstance(const GpuCullInstance& input)
{
    // インスタンスの行列と境界球に NaN・無限大・負の半径がないかを確かめる。壊れた値を GPU へ渡すと選別の結果が不定になるため。
    if (!std::isfinite(input.bounds.x) || !std::isfinite(input.bounds.y)
        || !std::isfinite(input.bounds.z) || !std::isfinite(input.bounds.w) || input.bounds.w < 0) {
        return false;
    }

    // 2 つの行列 (ワールド行列と法線用の逆転置) の全成分を調べる。
    for (const auto* matrix : {&input.world, &input.worldInvTranspose}) {
        for (const auto& row : matrix->m) {
            for (float component : row) {
                if (!std::isfinite(component)) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool BuildCullView(const math::Frustum& frustum, size_t instanceCount, CullView& view)
{
    // 視錐台の 6 平面を CullView に写す。平面の法線が単位ベクトルでない・値が不正な場合は false を返す
    // (シェーダーは法線が単位長である前提で距離を比べるため、そうでないと判定が狂う)。
    view.count = static_cast<uint32_t>(instanceCount);
    for (int planeIndex = 0; planeIndex < math::Frustum::PLANE_COUNT; ++planeIndex) {
        const auto& plane = frustum.GetPlane(planeIndex);
        const float lengthSquared = plane.normal.LengthSq();
        if (!std::isfinite(lengthSquared) || std::abs(lengthSquared - 1.0f) > 0.01f
            || !std::isfinite(plane.distance)) {
            return false;
        }
        view.planes[planeIndex] = {plane.normal.x, plane.normal.y, plane.normal.z, plane.distance};
    }
    return true;
}

bool IsIndexedCullDraw(const DrawCall& call)
{
    // この DrawCall が GPU カリングの対象にできる形かを返す。
    // 条件: すでに間接描画やメッシュシェーダーではない、三角形リストでインデックス数が 3 の倍数、引数の置き方が標準 (1 コマンド) であること。

    // 選別は 1 件のインデックス付き描画を間接描画に変換する。
    if (call.indirectArguments.IsValid() || call.meshGroupCountX != 0) {
        return false;
    }
    if (call.indexCount == 0 || call.indexCount % 3 != 0) {
        return false;
    }
    // 間接引数の置き方が標準 (オフセット 0、1 コマンド) でなければ、この処理が作る引数と合わない。
    const bool standardArgumentLayout = call.indirectArgumentOffset == 0
        && call.indirectCommandCount == 1 && !call.indirectInstanceOffset;
    if (!standardArgumentLayout || call.topology != PrimitiveTopology::TRIANGLE_LIST) {
        return false;
    }
    // 間接引数の baseVertex は符号付き 32 ビット。DrawCall 側の値が収まらないと変換で壊れる。
    return call.baseVertex <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
}

IndexedArguments MakeEmptyDrawArguments(const DrawCall& call)
{
    // 「可視インスタンス 0 個」の初期状態の間接引数を作る。シェーダーが見えるものを見つけるたびに instanceCount を増やしていく。
    return {call.indexCount, 0, call.startIndex, static_cast<int32_t>(call.baseVertex), 0};
}

} // namespace

/// GPU カリングが使う GPU リソース (シェーダーとバッファのプール) の入れ物。
/// プールは「使い終わったバッファを次の描画で再利用する貸し出し置き場」で、毎フレームバッファを作り直さないために使う。
/// 配置の種類 (静的・変形メッシュ・キュー提出) ごとにシェーダーと入力プールが分かれる。
struct GpuInstanceCulling::State {
    ResourceHandle<ShaderTag> shader;  ///< 静的インスタンス用のカリングシェーダー。
    ResourceHandle<ShaderTag> deformedShader;  ///< 変形メッシュ用のカリングシェーダー。
    ResourceHandle<ShaderTag> queuedShader;  ///< キュー提出用のカリングシェーダー。
    DynamicStructuredBufferPool deformedInputs{64};  ///< 変形インスタンスの入力バッファプール。
    DynamicStructuredBufferPool queuedBounds{64};  ///< キュー提出用の境界バッファプール。
    DynamicStructuredBufferPool queuedInputs{64};  ///< キュー提出用の入力バッファプール。
    DynamicRWStructuredBufferPool deformedOutputs{64};  ///< 変形インスタンスの出力バッファプール。
    DynamicStructuredBufferPool inputs{64};  ///< インスタンス入力のバッファプール。
    DynamicStructuredBufferPool views{1};  ///< ビュー入力のバッファプール。
    DynamicRWStructuredBufferPool outputs{64};  ///< 詰め直したインスタンスの出力バッファプール。
    DynamicRWStructuredBufferPool arguments{1};  ///< 間接引数のバッファプール。

    /// @brief 持ち主の ReleaseResources から呼ぶ。プールの GPU バッファを返し、シェーダーの控えを空にする。
    void ReleaseAll(ResourceManager& resources)
    {
        // プールの GPU バッファをすべて返す。
        queuedInputs.ReleaseAll(resources);
        deformedInputs.ReleaseAll(resources);
        queuedBounds.ReleaseAll(resources);
        deformedOutputs.ReleaseAll(resources);
        inputs.ReleaseAll(resources);
        views.ReleaseAll(resources);
        outputs.ReleaseAll(resources);
        arguments.ReleaseAll(resources);
        // シェーダーのハンドルも空にして、次の Cull で読み直させる。
        shader = {};
        deformedShader = {};
        queuedShader = {};
    }

    /// 1 回のカリングへ渡す入力。境界球 (bounds) は、キュー提出のときだけ別のバッファで渡す。
    template<class Instance>
    struct CullInput {
        const math::Frustum& frustum;            ///< カメラの視錐台。
        std::span<const Instance> instances;     ///< 選別するインスタンス。
        std::span<const math::Vector4> bounds;   ///< 境界球 (キュー提出のとき)。
    };

    /// 1 回のカリングで貸し出しプールから借りる 5 つのバッファ。
    struct CullBuffers {
        ResourceHandle<StructuredBufferTag> input;       ///< インスタンス情報。
        ResourceHandle<StructuredBufferTag> spheres;     ///< 境界球 (キュー提出のとき)。
        ResourceHandle<StructuredBufferTag> viewInput;   ///< 視錐台。
        decltype(std::declval<DynamicRWStructuredBufferPool&>().Acquire(std::declval<ResourceManager&>(), size_t{}, size_t{})) output;         ///< 見えるものを詰めた結果。
        decltype(std::declval<DynamicRWStructuredBufferPool&>().Acquire(std::declval<ResourceManager&>(), size_t{}, size_t{})) drawArguments;  ///< 間接引数。
    };

    /// 配置の形式ごとに、カリングシェーダーを選んで (初回だけ) 読み込み、使えるハンドルを返す。
    template<class Instance>
    ResourceHandle<ShaderTag>& LoadedShader(ResourceManager& resources)
    {
        const char* shaderPath = "Assets/Shaders/Pipeline/GpuInstanceCull.cs.hlsl";
        auto* shaderHandle = &shader;
        if constexpr (std::is_same_v<Instance, GpuDeformedInstance>) {
            shaderPath = "Assets/Shaders/Pipeline/GpuDeformedInstanceCull.cs.hlsl";
            shaderHandle = &deformedShader;
        } else if constexpr (!std::is_same_v<Instance, GpuCullInstance>) {
            shaderPath = "Assets/Shaders/Pipeline/GpuQueuedInstanceCull.cs.hlsl";
            shaderHandle = &queuedShader;
        }
        // シェーダーは初回だけ読み込み、以降は使い回す。
        if (!resources.Get(*shaderHandle)) {
            *shaderHandle = resources.Shaders().Load(shaderPath);
        }
        return *shaderHandle;
    }

    /// 配置の形式ごとの、インスタンス入力のバッファプール (変形メッシュ・キュー提出・通常)。
    template<class Instance>
    DynamicStructuredBufferPool& InputPoolFor()
    {
        if constexpr (std::is_same_v<Instance, GpuDeformedInstance>) {
            return deformedInputs;
        } else if constexpr (!std::is_same_v<Instance, GpuCullInstance>) {
            return queuedInputs;
        } else {
            return inputs;
        }
    }

    /// 入力 (インスタンス情報)・境界球・視錐台・出力 (見えるものを詰めた結果)・間接引数の 5 つのバッファを貸し出しプールから借りて、確保できたかを返す。
    template<class Instance>
    bool AcquireBuffers(ResourceManager& resources, size_t instanceCount, size_t boundsCount, CullBuffers& buffers)
    {
        constexpr bool queued = !std::is_same_v<Instance, GpuCullInstance>;
        constexpr bool deformed = std::is_same_v<Instance, GpuDeformedInstance>;
        // 出力の 1 要素の大きさは、変形メッシュと通常で異なる。
        auto& inputPool = InputPoolFor<Instance>();
        auto& outputPool = deformed ? deformedOutputs : outputs;
        constexpr size_t outputStride = deformed ? sizeof(GpuDeformedInstance) : sizeof(PerInstanceData);
        buffers.input = inputPool.Acquire(resources, instanceCount, sizeof(Instance));
        buffers.spheres = queued ? queuedBounds.Acquire(resources, boundsCount, sizeof(math::Vector4))
            : ResourceHandle<StructuredBufferTag>{};
        buffers.viewInput = views.Acquire(resources, 1, sizeof(CullView));
        buffers.output = outputPool.Acquire(resources, instanceCount, outputStride);
        buffers.drawArguments = arguments.Acquire(resources, 1, sizeof(IndexedArguments));
        return resources.Get(buffers.input) && (!queued || resources.Get(buffers.spheres)) && resources.Get(buffers.viewInput)
            && resources.Get(buffers.output) && resources.Get(buffers.drawArguments);
    }

    /// 借りたバッファが、シェーダーから読める番号 (SRV の bindless index) と書ける番号 (UAV の bindless index) を持っているか調べる。
    /// bindless = テクスチャやバッファを番号でまとめて参照する方式で、番号が未割り当てだとシェーダーが使えない。
    template<bool queued>
    static bool HasBindlessIndices(ResourceManager& resources, const CullBuffers& buffers)
    {
        const auto hasSrv = [&](auto handle) { return resources.Get(handle)->GetBindlessIndex() != INVALID_BINDLESS_INDEX; };
        const auto hasUav = [&](auto handle) { return resources.Get(handle)->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX; };
        return hasSrv(buffers.input) && (!queued || hasSrv(buffers.spheres)) && hasSrv(buffers.viewInput)
            && hasSrv(buffers.output) && hasUav(buffers.output) && hasUav(buffers.drawArguments);
    }

    /// 可視インスタンス数は GPU が埋めるため、間接描画引数を 0 件で初期化してから渡す。
    /// その前に、インスタンス情報・境界球・視錐台を GPU バッファへコピーする。
    template<class Instance>
    static void UploadInputs(ResourceManager& resources, const CullBuffers& buffers, const CullInput<Instance>& in,
        const CullView& view, const DrawCall& call)
    {
        resources.Update(buffers.input, in.instances.data(), in.instances.size_bytes());
        if constexpr (!std::is_same_v<Instance, GpuCullInstance>) {
            resources.Update(buffers.spheres, in.bounds.data(), in.bounds.size_bytes());
        }
        resources.Update(buffers.viewInput, &view, sizeof(view));
        const auto initialArguments = MakeEmptyDrawArguments(call);
        resources.Update(buffers.drawArguments, &initialArguments, sizeof(initialArguments));
    }

    /// @note Prepare は境界球を各インスタンスと一緒に詰めて渡す。キュー提出では、どちらの配置でも境界球を別のバッファで渡す。
    template<class Instance>
    static bool Cull(std::unique_ptr<State>& storage, IRenderContext& commands, ResourceManager& resources,
        const CullInput<Instance>& in, DrawCall& call)
    {
        // Cull の本体。流れ: 視錐台を CullView にする → 配置の種類に合うシェーダーと入力プールを選ぶ → バッファを確保して検証
        // → CPU から GPU へデータを書く → コンピュートシェーダーを実行する → call を間接描画用に差し替える。
        // どこかで失敗したら false を返し、call は変えない (呼び出し側は通常の描画へ戻る)。
        CullView view;
        if (!BuildCullView(in.frustum, in.instances.size(), view)) {
            return false;
        }
        // 寿命は持ち主のフック (CreateResources / ReleaseResources) が持つ。ここでは世代を比べない。
        auto& state = *storage;
        // 配置の種類の判定 (コンパイル時に決まる)。queued = キュー提出方式 (境界球が別バッファ)。
        constexpr bool queued = !std::is_same_v<Instance, GpuCullInstance>;
        const auto cullShader = state.template LoadedShader<Instance>(resources);
        // GPU で選別を実行する前に、全バッファの確保と記述子を確認する。
        CullBuffers buffers;
        if (!resources.Get(cullShader) || !state.template AcquireBuffers<Instance>(resources, in.instances.size(), in.bounds.size(), buffers)
            || !HasBindlessIndices<queued>(resources, buffers)) {
            return false;
        }
        UploadInputs(resources, buffers, in, view, call);

        // コンピュートシェーダーの実行内容 (ComputeCall) を組み立てる: 使うシェーダーと、読み取り (SRV)・書き込み (UAV) のバッファを結び付ける。
        ComputeCall compute;
        compute.shader = cullShader;
        compute.srvBuffers[BOUNDS_SRV_SLOT] = buffers.spheres;
        compute.srvBuffers[INSTANCES_SRV_SLOT] = buffers.input;
        compute.srvBuffers[VIEW_SRV_SLOT] = buffers.viewInput;
        compute.uavBuffers[VISIBLE_INSTANCES_UAV_SLOT] = buffers.output;
        compute.uavBuffers[DRAW_ARGUMENTS_UAV_SLOT] = buffers.drawArguments;
        if constexpr (queued) {
            // キュー提出: 選別と間接描画を 1 組にして描画キューへ積む。
            // ネイティブ側の検証で拒否されたときは、選別せず元のインスタンス順のまま通常の描画 (fallback) にする。
            DrawCall fallback = call;
            fallback.instanceBuffer = buffers.input;
            fallback.instanceCount = view.count;
            DrawCall indirect = fallback;
            indirect.instanceBuffer = buffers.output;
            indirect.indirectArguments = buffers.drawArguments;
            gpu_cull_detail::SubmitCullDraw(commands, resources, compute, indirect, fallback);
            call = std::move(indirect);
        } else {
            // 即時提出: インスタンス 1 つにつき 1 スレッドを割り当て、必要なグループ数 (切り上げ) で Dispatch する。
            compute.dispatchX = (view.count + CULL_THREADS_PER_GROUP - 1) / CULL_THREADS_PER_GROUP;
            if (!commands.TryDispatch(compute, resources)) {
                return false;
            }
            // 描画を、選別後のバッファと GPU が書いた間接引数で行うように差し替える。instanceCount は選別前の上限で、実際の数は GPU が決める。
            call.instanceBuffer = buffers.output;
            call.instanceCount = view.count;
            call.indirectArguments = buffers.drawArguments;
        }
        return true;
    }
};

GpuInstanceCulling::GpuInstanceCulling() : m_state(std::make_unique<State>()) {}
GpuInstanceCulling::~GpuInstanceCulling()
{
    // 生成時は GPU リソースを持たず、State (空のプール) だけ作る。

    // メンバーの破棄前に登録を外し、ReleaseResources が破棄済みの State に触れないようにする。
    m_binding.Unbind();
}

void GpuInstanceCulling::CreateResources(ResourceManager&)
{
    // バッファとシェーダーは使う時に確保する。作り直しは ReleaseResources 後の最初の Cull が行う。
}

void GpuInstanceCulling::ReleaseResources(ResourceManager& resources)
{
    // ResourceManager のリセットや終了の通知で呼ばれ、借りていた GPU バッファを返す。
    m_state->ReleaseAll(resources);
}

bool GpuInstanceCulling::Prepare(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
    std::span<const GpuCullInstance> instances, DrawCall& call)
{
    // 静的インスタンスの選別を、その場でコンピュートシェーダーとして実行する (即時提出)。成功すると call が間接描画に書き換わる。
    // 条件: 間接描画に対応した GPU、インスタンス数が 1 回の Dispatch の上限以内、インデックス付きの三角形描画、インデックス範囲が正しいこと。
    if (!info.SupportsIndirectDraw() || instances.empty() || instances.size() > MAX_CULL_GROUPS * CULL_THREADS_PER_GROUP
        || !IsIndexedCullDraw(call)) {
        return false;
    }

    // インデックスバッファが実在し、読み取り範囲がバッファの大きさに収まるか確かめる (範囲外を読むと GPU がハングする恐れがあるため)。
    const auto* indices = resources.Get(call.indexBuffer);
    if (!indices || static_cast<uint64_t>(call.startIndex) + call.indexCount > indices->GetSize() / sizeof(uint32_t)) {
        return false;
    }
    // すべてのインスタンスの値が正常か確認する。
    for (const auto& instance : instances) {
        if (!IsFiniteCullInstance(instance)) {
            return false;
        }
    }

    // この持ち主を ResourceManager に登録する (リセット時に GPU バッファを返してもらうため)。
    m_binding.Bind(resources, *this);
    return State::Cull<GpuCullInstance>(m_state, commands, resources, {frustum, instances, {}}, call);
}

bool GpuInstanceCulling::SubmitDeformed(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources,
    const GpuDeformedBatch& batch, DrawCall& call)
{
    const auto [frustum, instances, bounds] = batch;
    // 変形メッシュ (スキニングなどで頂点が動くもの) の選別と描画を、描画キューへ積む (キュー提出)。成功すると call が書き換わる。
    // 変形メッシュは境界球を別バッファで渡し、頂点番号が有効かも確認する。
    if (!info.SupportsIndirectDraw() || instances.empty() || instances.size() > MAX_QUEUED_INSTANCES
        || instances.size() != bounds.size() || !IsIndexedCullDraw(call)
        || call.preparedSkinning || !call.indexBuffer.IsValid()) {
        return false;
    }
    // 各インスタンスの行列・境界球・頂点番号が正常か確認する。
    for (size_t index = 0; index < instances.size(); ++index) {
        const auto& instance = instances[index];
        if (!IsFiniteCullInstance({instance.world, instance.worldInvTranspose, bounds[index]})
            || instance.vertexIndex == INVALID_BINDLESS_INDEX) {
            return false;
        }
    }

    m_binding.Bind(resources, *this);
    return State::Cull<GpuDeformedInstance>(m_state, commands, resources, {frustum, instances, bounds}, call);
}

bool GpuInstanceCulling::SubmitStatic(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources, const math::Frustum& frustum,
    std::span<const GpuCullInstance> instances, DrawCall& call)
{
    // 静的メッシュの選別と描画を、描画キューへ積む (キュー提出)。成功すると call が書き換わる。
    // 入力 (行列と境界球が 1 組になった配列) を、シェーダーが読む形 (行列の配列と境界球の配列) に分けてから渡す。
    if (instances.empty() || instances.size() > MAX_QUEUED_INSTANCES) {
        return false;
    }

    // 行列だけの配列と、境界球だけの配列に分ける。
    std::vector<PerInstanceData> transforms;
    std::vector<math::Vector4> spheres;
    transforms.reserve(instances.size());
    spheres.reserve(instances.size());
    for (const auto& instance : instances) {
        transforms.push_back({instance.world, instance.worldInvTranspose});
        spheres.push_back(instance.bounds);
    }

    if (!info.SupportsIndirectDraw() || !IsIndexedCullDraw(call) || call.preparedSkinning || !call.indexBuffer.IsValid()) {
        return false;
    }
    for (size_t index = 0; index < transforms.size(); ++index) {
        const auto& transform = transforms[index];
        if (!IsFiniteCullInstance({transform.world, transform.worldInvTranspose, spheres[index]})) {
            return false;
        }
    }

    m_binding.Bind(resources, *this);
    return State::Cull<PerInstanceData>(m_state, commands, resources, {frustum, std::span<const PerInstanceData>(transforms), spheres}, call);
}

void GpuInstanceCulling::Release(ResourceManager& resources)
{
    // 呼び出し側が GPU バッファを明示的に返すための入口。登録先と同じ ResourceManager のときだけ解放する。
    if (!m_binding.IsBoundTo(resources.GetInstanceId())) {
        return;
    }
    ReleaseResources(resources);
}
} // namespace fbzz::renderer
