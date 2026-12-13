/// @file    RenderPipeline.cpp
/// @brief   IRenderPass / raw pass の収集と RenderGraph への組み込み・実行。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "Graphics/Features/Pipeline/RenderPipeline.hpp"
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphPacking.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Graphics/RHI/Commands/RenderBindingGuard.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <unordered_set>

namespace fbzz::renderer {

namespace {

/// @brief 動的な RenderPass 名を ProfilerRecord の寿命より長く保持する。
/// @note ProfilerMarker は const char* を保持するため、フレーム末尾で破棄される RenderGraph 内部文字列を直接渡すと AnalysisPanel がダングリングポインターを読む。
const char* InternRenderPassProfileName(std::string_view name)
{
    // パス名の文字列を、プログラムの終了まで消えない場所へ保存して、その先頭ポインターを返す。
    // 同じ名前は 1 つにまとめて保存する。プロファイラー (処理時間の計測) は文字列のポインターだけを持つので、元の文字列が消えると壊れた場所を読んでしまうのを防ぐ。
    // 複数のビューが別々のスレッドでパイプラインを組み立てることがあるので、表の更新は mutex で守る。
    // unordered_set のノードは再ハッシュしても動かないので、返したポインターは mutex を離した後も有効。
    static std::mutex namesMutex;
    static std::unordered_set<std::string> names;
    const std::lock_guard<std::mutex> lock(namesMutex);
    const auto [it, inserted] = names.emplace(name);
    (void)inserted;
    return it->c_str();
}

/// 資源の形から、ヒープへ置く大きさ・位置の単位・ヒープの種類をデバイスへ問い合わせる。答えられなければ GPU を使わない見積もりに倒す。
renderer::RenderGraphAllocationInfo QueryAllocation(renderer::ResourceManager& resources, const renderer::RenderGraphResourceDesc& desc)
{
    PlacedAllocationInfo info;
    if (desc.kind == renderer::RenderGraphResourceKind::RenderTarget) {
        RenderTargetDesc target;
        target.colorCount = desc.colorCount;
        target.format = desc.format;
        target.withDepth = desc.withDepth;
        target.reversedZ = desc.reversedZ;
        target.withStencil = desc.withStencil;
        info = resources.RenderTargets().QueryRenderTargetAllocation(desc.width, desc.height, target);
    } else if (desc.kind == renderer::RenderGraphResourceKind::Texture) {
        info = resources.RenderTargets().QueryComputeTextureAllocation(desc.width, desc.height);
    }
    if (info.sizeBytes == 0) {
        return renderer::EstimateAllocation(desc);
    }
    return renderer::RenderGraphAllocationInfo{info.sizeBytes, info.alignment, static_cast<uint32_t>(info.kind)};
}

} // namespace

const RenderEnvironmentInput& RenderPassInputs::Environment() const
{
    // 環境 (空・雲・水中などの設定) の入力を返す。描画入力が無いときは、空の入力を返して呼び出し側が null を気にしなくてよいようにする。
    static const RenderEnvironmentInput empty;
    return renderInputs ? renderInputs->View().environment : empty;
}

void RenderPipeline::BeginBuild()
{
    // 1 フレーム分のパイプライン (パスの並びと資源の宣言) の組み立てを始める前に、前フレームの内容を空にする。
    // 呼ばれる時期: 描画グラフを組み立てる最初。
    // パス本体と raw pass のラムダは RenderViewInputs を参照するため毎フレーム破棄する。Plan 結果は別の永続状態として残し、構成不変フレームでは依存解析を省略できる。
    m_entries.clear();
    m_resources.clear();
    m_outputs.clear();
    m_afterPlanHook = {};
    m_graph.Blackboard().Clear();
    m_gpuBegin = {};
    m_gpuEnd = {};
}

void RenderPipeline::DeclareTarget(renderer::GraphTargetId id,
                                    renderer::ResourceHandle<renderer::RenderTargetTag> handle,
                                    renderer::RenderGraphResourceDesc desc)
{
    // 描画先 (レンダーターゲット) をグラフへ申告する。確保はせず、名前とハンドルの対応だけを預かる。
    // 確保はしない。実体は呼び出し側 (ViewRenderTargets) が持ち、ここは «その名前が
    // どれを指すか» を申告と一緒に預かるだけ。記述の変更検出は Execute() の指紋が行う。
    desc.owned = false;
    m_resources.push_back({ std::string(id.Name()), desc, handle, {} });
}

void RenderPipeline::DeclareTransientTarget(renderer::GraphTargetId id, renderer::RenderGraphResourceDesc desc)
{
    // グラフが所有する一時の描画先を申告する。実体 (ハンドル) は持たず、計画が置き場所を決めたあとに TransientResources が作る。
    desc.kind = renderer::RenderGraphResourceKind::RenderTarget;
    desc.owned = true;
    desc.transient = true;
    m_resources.push_back({ std::string(id.Name()), desc, {}, {} });
}

void RenderPipeline::DeclareTransientTexture(renderer::GraphTextureId id, renderer::RenderGraphResourceDesc desc)
{
    // グラフが所有する一時の Compute 用テクスチャを申告する。形式は Compute 用の 2D テクスチャに固定 (RGBA16F)。
    desc.kind = renderer::RenderGraphResourceKind::Texture;
    desc.format = renderer::Format::RGBA16F;
    desc.colorCount = 1;
    desc.owned = true;
    desc.transient = true;
    m_resources.push_back({ std::string(id.Name()), desc, {}, {} });
}

void RenderPipeline::DeclareTexture(renderer::GraphTextureId id,
                                     renderer::ResourceHandle<renderer::TextureTag> handle,
                                     renderer::RenderGraphResourceDesc desc)
{
    // 読み書きできるテクスチャを、名前とハンドルの対応でグラフへ申告する。
    m_resources.push_back({ std::string(id.Name()), desc, {}, handle });
}

void RenderPipeline::DeclareBuffer(renderer::GraphBufferId id,
                                  renderer::ResourceHandle<renderer::BufferTag> handle,
                                  renderer::RenderGraphResourceDesc desc)
{
    // 通常のバッファ (GPU が読むデータの置き場) をグラフへ申告する。種類はバッファに固定する。
    desc.kind = renderer::RenderGraphResourceKind::Buffer;
    desc.owned = false;
    m_resources.push_back({ std::string(id.Name()), desc, {}, {}, handle });
}

void RenderPipeline::DeclareStructuredBuffer(renderer::GraphStructuredBufferId id,
                                            renderer::ResourceHandle<renderer::StructuredBufferTag> handle,
                                            renderer::RenderGraphResourceDesc desc)
{
    // 構造化バッファ (同じ形の要素が並んだ GPU のバッファ) をグラフへ申告する。
    desc.kind = renderer::RenderGraphResourceKind::Buffer;
    desc.owned = false;
    m_resources.push_back({ std::string(id.Name()), desc, {}, {}, {}, handle });
}

void RenderPipeline::DeclareAccelerationStructure(renderer::GraphAccelId id,
                                                 renderer::ResourceHandle<renderer::AccelerationStructureTag> handle,
                                                 renderer::RenderGraphResourceDesc desc)
{
    // レイトレーシング用の加速構造 (光線と物の当たりを高速に調べる空間の索引) をグラフへ申告する。使い回し (エイリアス) は禁止する。
    desc.kind = renderer::RenderGraphResourceKind::AccelerationStructure;
    desc.allowAliasing = false;
    desc.owned = false;
    m_resources.push_back({ std::string(id.Name()), desc, {}, {}, {}, {}, handle });
}

void RenderPipeline::BindDeclaredResources(RenderViewInputs& ctx) const
{
    // 申告された資源の名前を、パスが名前から取り出せる登録簿 (resourceRegistry) へ登録する。
    // 呼ばれる時期: パスの実行前、毎フレーム。登録簿は毎回、申告から作り直す。
    // 登録簿はこのフレームの宣言から «導かれる» もの。別に持ち回らない。
    // 一時資源の実体は計画のあとで束縛する (Execute)。ここで束縛するのは、呼び出し側が実体を持つ資源だけ。
    // 宣言は ID の名前で覚えているので、有効なハンドルの種別に合わせて ID を作り直して束縛する (宣言した種別のハンドルだけが有効)。
    ctx.resourceRegistry.Clear();
    for (const auto& resource : m_resources) {
        if (resource.target.IsValid()) {
            ctx.resourceRegistry.BindTarget(renderer::GraphTargetId(resource.name), resource.target);
        }
        if (resource.texture.IsValid()) {
            ctx.resourceRegistry.BindTexture(renderer::GraphTextureId(resource.name), resource.texture);
        }
        if (resource.buffer.IsValid()) {
            ctx.resourceRegistry.BindBuffer(renderer::GraphBufferId(resource.name), resource.buffer);
        }
        if (resource.structuredBuffer.IsValid()) {
            ctx.resourceRegistry.BindStructuredBuffer(renderer::GraphStructuredBufferId(resource.name), resource.structuredBuffer);
        }
        if (resource.accelerationStructure.IsValid()) {
            ctx.resourceRegistry.BindAccelerationStructure(renderer::GraphAccelId(resource.name), resource.accelerationStructure);
        }
    }
}

void RenderPipeline::SetOutputNames(std::initializer_list<std::string_view> outputs)
{
    // グラフの最終出力 (最後に必要となる資源) の名前を設定する。出力へ繋がらないパスは、カリング (実行しないこと) の対象になる。
    m_outputs.clear();
    for (std::string_view o : outputs) {
        m_outputs.emplace_back(o);
    }
}

void RenderPipeline::SetPassOverrides(std::vector<renderer::RenderPassOverride> overrides)
{
    // 利用者や設定によるパス単位の上書き (無効化・追加の依存など) を保存する。
    m_overrides = std::move(overrides);
}

void RenderPipeline::ApplyOverride(const renderer::RenderPassOverride& over,
                                   std::vector<renderer::RenderResourceAccess>& accesses,
                                   bool& allowCulling)
{
    // パスの上書き設定を、そのパスのアクセス一覧とカリング許可へ反映する。
    // 追加の読み取りは「このパスはこの資源を待つ」という依存を足すことで実行順を間接的に指定する。
    allowCulling = allowCulling && over.allowCulling;

    // 追加の Read は «このパスはこれを待つ» という申告。順序を直に書かせない
    // 代わりに依存を足させるので、実行順が動いても理由がグラフに残る。
    for (const std::string& read : over.extraReads) {
        const bool declared = std::any_of(accesses.begin(), accesses.end(),
            [&read](const renderer::RenderResourceAccess& access) {
                return access.name == read;
            });
        if (!declared) {
            accesses.push_back({ read, renderer::RenderResourceUsage::Read });
        }
    }
}

const renderer::RenderPassOverride* RenderPipeline::FindOverride(std::string_view name) const
{
    // パス名に一致する上書き設定を探して返す。無ければ nullptr。
    const auto it = std::find_if(m_overrides.begin(), m_overrides.end(),
        [name](const renderer::RenderPassOverride& entry) { return entry.MatchesPass(name); });
    return it == m_overrides.end() ? nullptr : &*it;
}

void RenderPipeline::SetGpuProfilerHooks(std::function<void(std::string_view)> begin,
                                          std::function<void(std::string_view)> end)
{
    // GPU の処理時間計測の「開始」と「終了」の呼び出し先 (フック) を保存する。パスごとに前後で呼ばれる。
    m_gpuBegin = std::move(begin);
    m_gpuEnd   = std::move(end);
}

void RenderPipeline::ReleaseViewResources(renderer::ResourceManager& resources)
{
    // ビューの破棄。このビューが持つ資源を返却する。
    // 毒用の RT は呼び出し元がこの直後に RenderPipeline ごと捨てるので、ここで返さないとハンドルを握ったまま消える。
    m_bindingPoisonRT.Release(resources);
    // 一時資源 (ヒープに置いた中間テクスチャ) も返し、共有ヒープの申告も取り下げる。実体が無くなるので、次の Execute は必ず計画から作り直す。
    m_transients.Release(resources);
    m_planValid = false;
}

void RenderPipeline::ReleaseForResize(renderer::ResourceManager& resources)
{
    // 解像度の変更。一時資源の実体と専用ヒープだけを返し、共有ヒープの申告は持ち続ける。
    // 申告を取り下げると、ビューが 1 つだけのとき共有ヒープが返され、必要量が同じでも作り直しになる。
    // 毒用の 1x1 の RT は解像度に関係せず、パイプラインも使い続けるので返さない。
    m_transients.ReleasePlacement(resources);
    // 資源の大きさが変わるので、次の Execute は計画から作り直し、新しい必要量で申告を置き換える。
    m_planValid = false;
}

std::vector<size_t> RenderPipeline::CollectEnabledSetups(RenderViewInputs& ctx)
{
    // このフレームで実行するパスを選び、各パスに資源の申告 (Setup) をさせ、パイプラインの要求 (PSO) を集めて作らせる。実行するパスの番号の一覧を返す。
    FBZZ_PROFILE_SCOPE("RenderPipeline::CollectEnabledSetups");
    // 手順: (1) GPU オクルージョンカリングが使えるか判定、(2) 有効なパスを選別、(3) 有効なパスだけ Setup を呼ぶ、(4) PSO をまとめて作成。
    // GPU 遮蔽には、遮蔽深度ターゲットとパス列の両方が必要になる。
    // 名前のパスが、登録されていて、かつ上書きで無効にされていないかを調べるラムダ。
    const auto registeredAndEnabled = [&](std::string_view name) {
        const auto* override = FindOverride(name);
        if (override && !override->enabled) {
            return false;
        }
        return std::any_of(m_entries.begin(), m_entries.end(),
            [name](const auto& pass) { return pass && pass->Name() == name; });
    };
    const std::string_view opaquePassName = ctx.isDeferred ? passname::DEFERRED_GBUFFER : passname::FORWARD_OPAQUE;
    // GPU によるオクルージョンカリング (GPU 側で「他の物に隠れて見えない物」を除く処理) は、深度のターゲットと、必要な 4 つのパス + 不透明描画のパスが全部揃っているときだけ有効にする。
    ctx.gpuOcclusionEnabled = ctx.resourceRegistry.Target(OCCLUDER_DEPTH).IsValid()
        && SupportsViewGpuOcclusion(ViewVisibility{ctx})
        && registeredAndEnabled(DEPTH_PREPASS) && registeredAndEnabled(BUILD_OCCLUSION_HIZ)
        && registeredAndEnabled(CULL_OCCLUDED_MESHES)
        && registeredAndEnabled(opaquePassName);

    // ビューごとのパス判定を先に終え、有効なパスだけに資源の申告を求める。
    // 申告 (m_setups) は Execute からも参照するので、グラフへ渡した後も生き続ける場所へ置く (ラムダは参照で掴む)。
    // 要素ごと作り直さない。assign すると全パスぶんの vector / string を毎フレーム確保し直すことになるため、中身だけ空にして容量は残す。
    // 位置ごとの前フレームの記録 (PlanCache) も m_setups に同居するので、パスが増えた分だけ末尾を足す (縮んだら捨てる)。
    m_setups.resize(m_entries.size());

    // 有効なパスの番号を集める。無効なパス・上書きで無効にされたパスは飛ばす。
    std::vector<size_t> enabled;
    enabled.reserve(m_entries.size());
    for (size_t entryIndex = 0; entryIndex < m_entries.size(); ++entryIndex) {
        if (ResolvePassEnabled(ctx, entryIndex)) {
            enabled.push_back(entryIndex);
        }
    }

    // 各パスの Setup を呼び、そのパスが読む資源・書く資源・自動の描画先を申告させる。
    // 計画を省略できたパスは setupPending が false なので呼ばない (前フレームの申告をそのまま使う)。
    for (const size_t entryIndex : enabled) {
        if (m_setups[entryIndex].setupPending) {
            RunPassSetup(ctx, entryIndex);
        }
    }

    return enabled;
}

size_t RenderPipeline::WritePlanBytes(const RenderViewInputs& ctx, const IRenderPass& pass)
{
    // Plan のバイト列を作業用の置き場へ書く。WritePlanSnapshot は snprintf と同じ約束で、足りないときは必要な大きさを返す。
    // 大きさは Plan の型ごとに決まっているので、広げて書き直すのは最初のフレームだけ。
    size_t needed = pass.WritePlanSnapshot(ctx, m_snapshotScratch);
    if (needed > m_snapshotScratch.size()) {
        m_snapshotScratch.resize(needed);
        needed = pass.WritePlanSnapshot(ctx, m_snapshotScratch);
    }
    return needed;
}

bool RenderPipeline::IsPlanCacheHit(const PlanCache& cache, const IRenderPass& pass, const renderer::RenderPassOverride* over,
                                    size_t snapshotSize) const
{
    // 前フレームの記録と、今の入力が 1 つ残らず同じかを調べる。1 つでも違えば IsEnabled と Setup を呼び直す。
    // 並びの確認: 同じ位置に同じ型・同じ名前のパスが来ているか。型が違えば Plan のバイト列の意味も違う。
    if (!cache.valid || cache.passType == nullptr || *cache.passType != typeid(pass) || cache.passName != pass.Name()) {
        return false;
    }
    // パイプライン側の条件: 上書きの有無と中身。Plan の外から結果へ効く。GPU 遮蔽の可否は、読むパスの Plan に入っている。
    if (cache.over.has_value() != (over != nullptr)) {
        return false;
    }
    if (over != nullptr && !(*over == *cache.over)) {
        return false;
    }
    // 部品の中身: バイト列が完全に同じか。余白 (パディング) が違うと一致しないが、それは «不要に呼び直す» 側の失敗で安全。
    if (cache.snapshot.size() != snapshotSize) {
        return false;
    }
    // 大きさは同じと確かめ済み。作業用の置き場は大きさ以上あるので、記録の長さぶんだけ比べる。
    return std::equal(cache.snapshot.begin(), cache.snapshot.end(), m_snapshotScratch.begin());
}

bool RenderPipeline::ResolvePassEnabled(RenderViewInputs& ctx, size_t index)
{
    // 位置 index のパスが今フレームに載るかを決める。
    // 省略できる (HasPlanSnapshot) パスは、前フレームと入力が同じなら IsEnabled を呼ばず前回の結果を返す。
    // 省略できないパス、または入力が違ったパスは、今までどおり IsEnabled を呼び、結果と Setup の要否を記録する。
    PassSetup& slot = m_setups[index];
    slot.setupPending = false;
    if (!m_entries[index]) {
        slot.cache.valid = false;
        slot.accesses.clear();
        slot.autoTarget.clear();
        slot.allowCulling = true;
        slot.queue = renderer::GraphQueue::GRAPHICS;
        return false;
    }
    IRenderPass& pass = *m_entries[index];
    const auto* over = FindOverride(pass.Name());

    const bool skippable = pass.HasPlanSnapshot();
    size_t snapshotSize = 0;
    if (skippable) {
        snapshotSize = WritePlanBytes(ctx, pass);
        if (IsPlanCacheHit(slot.cache, pass, over, snapshotSize)) {
            // 前フレームの enabled・accesses・autoTarget・allowCulling・指紋をそのまま使う。slot は触らない。
            return slot.cache.enabled;
        }
    }

    // 省略できなかった。前フレームの申告を空にして (容量は残す)、IsEnabled から評価し直す。
    slot.accesses.clear();
    slot.autoTarget.clear();
    slot.allowCulling = true;
    slot.queue = renderer::GraphQueue::GRAPHICS;
    const bool enabled = pass.IsEnabled(ctx) && !(over && !over->enabled);
    slot.setupPending = enabled;

    PlanCache& cache = slot.cache;
    cache.valid = skippable;
    if (skippable) {
        cache.passType = &typeid(pass);
        cache.passName = std::string(pass.Name());
        cache.snapshot.assign(m_snapshotScratch.begin(), m_snapshotScratch.begin() + static_cast<std::ptrdiff_t>(snapshotSize));
        cache.over.reset();
        if (over) {
            cache.over = *over;
        }
        cache.enabled = enabled;
        cache.passHash = 0;
    }
    return enabled;
}

void RenderPipeline::RunPassSetup(RenderViewInputs& ctx, size_t index)
{
    // 位置 index のパスに Setup を呼ばせ、上書きを反映した確定値を m_setups へ置く。
    PassSetup& setup = m_setups[index];
    IRenderPass& pass = *m_entries[index];
    PassBuilder builder(std::move(setup.accesses), std::move(setup.autoTarget));
    pass.Setup(builder, ctx);
    setup.queue = builder.Queue();
    builder.MoveOut(setup.accesses, setup.autoTarget);
    setup.allowCulling = pass.AllowCulling();
    setup.setupPending = false;

    if (const auto* over = FindOverride(pass.Name())) {
        ApplyOverride(*over, setup.accesses, setup.allowCulling);
    }
    // 省略できるパスは、確定した申告の指紋を覚える。次フレームで省略できたとき、指紋の文字列混ぜも省ける。
    if (setup.cache.valid) {
        setup.cache.passHash = GraphFingerprint::HashPass(pass.Name(), setup.allowCulling, setup.accesses, setup.queue);
    }
}

void RenderPipeline::GraphFingerprint::MixBytes(const void* data, size_t size)
{
    // 指紋 (グラフの構成を表すハッシュ値) へ、バイト列を混ぜる。FNV-1a (1 バイトずつ XOR して素数を掛ける単純なハッシュ法) を使う。
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i) {
        m_value ^= bytes[i];
        // FNV-1a prime
        m_value *= ::fbzz::util::FNV1A_64_PRIME;
    }
}

void RenderPipeline::GraphFingerprint::MixString(std::string_view text)
{
    // 文字列を指紋へ混ぜる。末尾に区切りの文字を足して、"ab"+"c" と "a"+"bc" が同じ値にならないようにする。
    MixBytes(text.data(), text.size());
    const char separator = '\0';
    MixBytes(&separator, 1);
}

void RenderPipeline::GraphFingerprint::MixResource(
    std::string_view name, const renderer::RenderGraphResourceDesc& desc)
{
    // 資源の名前と、大きさ・形式などの記述を指紋へ混ぜる。画面サイズが変わったときに、指紋が変わって計画を作り直せるようにする。
    MixString(name);
    // 型ごとの大きさでそのまま混ぜる。順序を変えると指紋が変わるので、宣言の順に並べる。
    const auto mix = [this](const auto&... values) { (MixBytes(&values, sizeof(values)), ...); };
    mix(desc.kind, desc.width, desc.height, desc.format, desc.colorCount, desc.withDepth, desc.external, desc.transient,
        desc.byteSize, desc.stride, desc.allowAliasing, desc.withStencil, desc.reversedZ, desc.owned);
}

void RenderPipeline::GraphFingerprint::MixOutput(std::string_view name)
{
    // 出力の名前 (または方針を表す文字列) を指紋へ混ぜる。
    MixString(name);
}

uint64_t RenderPipeline::GraphFingerprint::HashPass(
    std::string_view name, bool allowCulling,
    const std::vector<renderer::RenderResourceAccess>& accesses, renderer::GraphQueue queue)
{
    // 1 つのパスの申告だけを、新しい累積器で FNV-1a に畳む。パスの並びの途中の値には依存しない。
    // 望むキューも混ぜる。キューが変われば区間と待つ位置 (と実行順) が変わるので、計画を作り直す必要がある。
    GraphFingerprint single;
    single.MixString(name);
    single.MixBytes(&allowCulling, sizeof(allowCulling));
    single.MixBytes(&queue, sizeof(queue));
    for (const auto& access : accesses) {
        single.MixString(access.name);
        single.MixBytes(&access.usage, sizeof(access.usage));
        single.MixBytes(&access.purpose, sizeof(access.purpose));
    }
    return single.Value();
}

void RenderPipeline::GraphFingerprint::MixPassHash(uint64_t passHash)
{
    // パス 1 つぶんの値を、並びの中の 1 要素として混ぜる。順序が変われば結果も変わる (FNV-1a は順序に依存する)。
    MixBytes(&passHash, sizeof(passHash));
}

void RenderPipeline::GraphFingerprint::MixPass(
    std::string_view name, bool allowCulling,
    const std::vector<renderer::RenderResourceAccess>& accesses, renderer::GraphQueue queue)
{
    // パスの名前・カリング許可・資源へのアクセス・望むキューを指紋へ混ぜる。
    MixPassHash(HashPass(name, allowCulling, accesses, queue));
}

uint64_t RenderPipeline::ComputeGraphFingerprint(const std::vector<size_t>& enabled, bool asyncComputeQueue) const
{
    // 有効なパス・資源・出力から、グラフの構成を表す指紋を計算する。
    // 前フレームと指紋が同じなら構成は同じと見なして、実行計画 (依存の解析) の作り直しを省ける。
    // 全体の指紋そのものは省略しない。資源の記述 (寸法など) と出力はパスの外から変わり、Plan の記録では捕まえられない。
    // 一方、費用の大半を占めるパスの申告 (名前と accesses の文字列) は、計画を省略できたパスなら覚えた値を混ぜるだけで済む。
    FBZZ_PROFILE_SCOPE("RenderPipeline::ComputeGraphFingerprint");
    GraphFingerprint fingerprint;
    // 実行順の決め方そのものも鍵に含める。方針が変われば同じ申告でも別の順序になる。
    fingerprint.MixOutput(m_policy == renderer::RenderGraphSchedulePolicy::MinimizeLifetimes
                          ? "policy:MinimizeLifetimes" : "policy:RegistrationOrder");
    // 別のキューを使えるかも鍵に含める。使えるかどうかで、同じ申告でもパスのキューと実行順が変わる。
    fingerprint.MixOutput(asyncComputeQueue ? "queue:AsyncCompute" : "queue:GraphicsOnly");
    // 寸法も混ぜる。パス依存が同じでも Viewport リサイズ後は旧寸法の
    // 物理 RT を再利用できないため。
    for (const auto& resource : m_resources) {
        fingerprint.MixResource(resource.name, resource.desc);
    }
    for (const auto& output : m_outputs) {
        fingerprint.MixOutput(output);
    }
    for (const size_t i : enabled) {
        const PassSetup& setup = m_setups[i];
        // 計画を省略できる (Plan だけで申告が決まる) パスは、Setup のたびに求めた指紋を使い回す。申告が変われば Setup が呼び直され、指紋も作り直される。
        if (setup.cache.valid) {
            fingerprint.MixPassHash(setup.cache.passHash);
        } else {
            fingerprint.MixPass(m_entries[i]->Name(), setup.allowCulling, setup.accesses, setup.queue);
        }
    }
    return fingerprint.Value();
}

void RenderPipeline::BuildGraph(const std::vector<size_t>& enabled, bool asyncComputeQueue)
{
    // 申告された資源・出力・有効なパスを、レンダーグラフ (パスの依存から実行順を決める仕組み) へ登録する。
    // 呼ばれる時期: 構成が前フレームから変わったときだけ。
    FBZZ_PROFILE_SCOPE("RenderPipeline::BuildGraph");
    m_graph.Clear();
    m_graph.Planner().SetScheduleMode(m_policy == renderer::RenderGraphSchedulePolicy::MinimizeLifetimes
        ? renderer::RenderGraphScheduleMode::MinimizeLifetimes
        : renderer::RenderGraphScheduleMode::RegistrationOrder);
    // 別のキューを使えない構成では、パスが望んでもすべて描画キューで走る (計画は望まなかったときと同じ)。
    m_graph.Planner().SetAsyncComputeQueue(asyncComputeQueue);

    for (const auto& resource : m_resources) {
        m_graph.Declaration().DeclareResource(resource.name, resource.desc);
    }
    for (const auto& output : m_outputs) {
        m_graph.Declaration().AddOutput(output);
    }
    for (const size_t index : enabled) {
        const auto& setup = m_setups[index];
        m_graph.Declaration().AddPass(m_entries[index]->Name(), setup.accesses, {}, setup.allowCulling, setup.queue);
    }
    // パスごとの CPU 時間を計測するため、パスの前後でプロファイラーの計測の開始と終了を呼ぶようにする。
    m_graph.Executor().SetProfilerHooks(
        [](std::string_view name) {
            profiler::Profiler::BeginSample(
                profiler::ProfilerMarker(InternRenderPassProfileName(name), "Rendering"));
        },
        [](std::string_view) { profiler::Profiler::EndSample(); });
    // 計画の作成中に問題が起きたときのエラーログの出力先を設定する。
    m_graph.Planner().SetDebugLogHook([](const char* msg) { FBZZ_LOG_ERROR("%s", msg); });
}

bool RenderPipeline::PlanGraphIfChanged(const std::vector<size_t>& enabledNow, uint64_t fingerprint, bool topologyChanged,
                                        bool asyncComputeQueue, renderer::ResourceManager& resources)
{
    // 構成が変わったときだけ、グラフを作り直して依存の解析 (Plan) をやり直す。成功なら true。
    auto& graph = m_graph;
    {
        FBZZ_PROFILE_SCOPE("RenderPipeline::Plan");
        // 失敗 (循環した依存や、書き手の無い資源) したら、有効なパスを全部ログに出して終了する。
        if (topologyChanged) {
            BuildGraph(enabledNow, asyncComputeQueue);
            // 資源の置く大きさはデバイスにしか分からない (テクスチャのタイル配置で、画素数から見積もった値より大きくなる)。計画のあいだだけ問い合わせる。
            graph.Planner().SetAllocationFn([&resources](const renderer::RenderGraphResourceDesc& desc) {
                return QueryAllocation(resources, desc);
            });
            const bool planned = graph.Plan();
            graph.Planner().SetAllocationFn({});
            if (!planned) {
                m_planValid = false;
                // どのパスが有効か・カリングされたかを出力して依存関係の問題を特定する
                FBZZ_LOG_ERROR("RenderGraph::Plan() failed — dependency cycle or missing resource writer.");
                for (size_t i : enabledNow) {
                    const std::string_view name = m_entries[i]->Name();
                    FBZZ_LOG_ERROR("  enabled pass[%zu]: %.*s", i,
                                   static_cast<int>(name.size()), name.data());
                }
                return false;
            }
            m_planValid = true;
            // 計画が決めた置き場所を一時資源へ渡す (配置が前回と同じなら何もしない)。実体は Execute が Realize で揃える。
            m_transients.Reconcile(resources, graph.GetLastReport());
            // 構成が変わったときだけ作る。毎フレーム作ると文字列連結が乗るうえ、
            // 差分を見たいのは «変わった瞬間» だけ。
            m_lastPlanDescription = graph.DescribeLastPlan();

            // 次のフレームが同じ構成か判定するため、計画を作った有効パスと資源のハッシュを保持する。
            m_lastEnabledEntryIndices = enabledNow;
            m_lastGraphFingerprint    = fingerprint;
        }
    }
    return true;
}

void RenderPipeline::PrepareOcclusionForPlan(RenderViewInputs& ctx, const std::vector<size_t>& enabledNow)
{
    // オクルージョンカリング (隠れた物を描かない処理) の準備。今フレームの実行順を見て、どのパスが深度を作るかを調べる。
    auto& graph = m_graph;
    ctx.gpuOcclusionTerrain = false;
    OcclusionPasses occlusionPasses{false, false, false, false};
    if (ctx.occlusionCullingEnabled && ctx.occlusionCuller) {
        bool deferredDepth = false;
        bool depthPrepass = false;
        const auto& passes = graph.Declaration().Passes();
        for (const size_t passIndex : graph.GetLastReport().executionOrder) {
            // グラフのパス番号は enabledNow の添字と同じ順 (BuildGraph が enabledNow の順に追加する)。
            const IRenderPass& entry = *m_entries[enabledNow[passIndex]];
            switch (entry.GetOcclusionDepthRole()) {
            case OcclusionDepthRole::MESH_GBUFFER:
                occlusionPasses.meshGBuffer = true;
                break;
            case OcclusionDepthRole::MESH_FORWARD:
                occlusionPasses.meshForward = true;
                break;
            case OcclusionDepthRole::TERRAIN_GBUFFER:
                occlusionPasses.terrainGBuffer = true;
                break;
            case OcclusionDepthRole::TERRAIN_FORWARD:
                occlusionPasses.terrainForward = true;
                break;
            case OcclusionDepthRole::DEFERRED_DEPTH_COPY:
                deferredDepth = true;
                break;
            case OcclusionDepthRole::NONE:
                break;
            }
            if (passes[passIndex].name == DEPTH_PREPASS) {
                depthPrepass = true;
            }
        }
        occlusionPasses.meshGBuffer = occlusionPasses.meshGBuffer && deferredDepth;
        occlusionPasses.terrainGBuffer = occlusionPasses.terrainGBuffer && deferredDepth;
        // GPU の深度はメッシュ選別に使う。地形・水面は同じビューの CPU 地形深度を参照する。
        ctx.gpuOcclusionTerrain = depthPrepass
            && (ctx.isDeferred ? occlusionPasses.terrainGBuffer : occlusionPasses.terrainForward);
    }
    PrepareViewOcclusion(ViewVisibility{ctx}, ctx, occlusionPasses);
}

bool RenderPipeline::BeginGpuProfilerView(const GpuViewRecording* gpuView, bool topologyChanged)
{
    // GPU の計測が、どの計画・どのビューのものかを識別できるようにする。計画が変わったら世代番号を進める。
    auto& graph = m_graph;
    bool gpuViewAccepted = false;
    if (gpuView) {
        if (topologyChanged || !m_gpuProfileRenderPlanValid || m_gpuProfileRenderPlan != gpuView->plan) {
            ++m_gpuProfilePlanGeneration;
            m_gpuProfileRenderPlan = gpuView->plan;
            m_gpuProfileRenderPlanValid = true;
        }
        m_lastGpuProfilerView = gpuView->metadata;
        m_lastGpuProfilerView.planGeneration = m_gpuProfilePlanGeneration;
        gpuViewAccepted = gpuView->profiler.GpuProfRecordView(m_lastGpuProfilerView);
    }
    // 受付後の native 開始失敗は executor がパス計測だけを抑止し、他ビューへの混入を防ぐ。
    if (!gpuView || gpuViewAccepted) {
        graph.Executor().SetGpuProfilerHooks(m_gpuBegin, m_gpuEnd);
    } else {
        graph.Executor().SetGpuProfilerHooks({}, {});
    }
    return gpuViewAccepted;
}

void RenderPipeline::SubmitPlannedBarriers(std::span<const renderer::RenderGraphBarrier> planned,
                                           const renderer::RenderResourceRegistry& registry,
                                           renderer::IRenderContext& commands, renderer::ResourceManager& resources)
{
    // 計画は資源を寿命の一覧の添字で指している。名前から今フレームの実体を引き、描画器が読める形 (GraphBarrierCommand) にする。
    const auto& lifetimes = m_graph.GetLastReport().lifetimes;
    m_barrierCommands.clear();
    for (const renderer::RenderGraphBarrier& barrier : planned) {
        renderer::GraphBarrierCommand command{barrier.kind, barrier.before, barrier.after, {}, {}, barrier.plane, barrier.queue};
        // 加速構造の同期とキューの受け渡しは資源を指さないので、そのまま渡す。
        if (barrier.resource != renderer::RenderGraphBarrier::NO_RESOURCE && barrier.resource < lifetimes.size()) {
            const renderer::RenderGraphResourceLifetime& lifetime = lifetimes[barrier.resource];
            if (lifetime.desc.kind == renderer::RenderGraphResourceKind::RenderTarget) {
                command.target = registry.Target(renderer::GraphTargetId(lifetime.name));
            } else {
                command.texture = registry.Texture(renderer::GraphTextureId(lifetime.name));
            }
            if (!command.target.IsValid() && !command.texture.IsValid()) {
                continue;
            }
        }
        m_barrierCommands.push_back(command);
    }
    if (!m_barrierCommands.empty()) {
        commands.SubmitGraphBarriers(m_barrierCommands, resources);
    }
}

bool RenderPipeline::Execute(RenderViewInputs& ctx, RenderPassOutputs& out, RenderPassCapture* capture, const GpuViewRecording* gpuView)
{
    // 1 ビューぶんの描画グラフを実行する。成功したら true。
    // 手順: (1) 資源の登録と有効なパスの決定、(2) 構成が変わっていれば実行計画を作り直す、(3) オクルージョンの準備、(4) GPU 計測の準備、(5) パスを実行順に呼び出して描画命令を記録する。
    FBZZ_PROFILE_SCOPE("RenderPipeline::Execute");
    m_lastGpuProfilerView = {};
    if (capture) {
        capture->Invalidate();
    }

    // 構成が変わったとき (topologyChanged) だけ、グラフを作り直して依存の解析 (Plan) をやり直す。
    // このフレームの資源とパスを確定し、前回の実行計画を再利用できるか調べる。
    BindDeclaredResources(ctx);
    const std::vector<size_t> enabledNow = CollectEnabledSetups(ctx);
    // パスを撮影するフレームは別のキューを使わない。撮影はパスの直後に描画キューで写すので、別のキューで走るパスの結果をまだ読めない。
    const bool asyncComputeQueue = m_asyncComputeQueue && capture == nullptr;
    const uint64_t fingerprint = ComputeGraphFingerprint(enabledNow, asyncComputeQueue);
    const bool topologyChanged = !m_planValid
        || enabledNow != m_lastEnabledEntryIndices
        || fingerprint != m_lastGraphFingerprint;

    auto& graph = m_graph;
    if (!PlanGraphIfChanged(enabledNow, fingerprint, topologyChanged, asyncComputeQueue, ctx.resources)) {
        return false;
    }
    // 実体を揃える。共有ヒープが他のビューの申告で作り直されていたら、ここで置き直す (毎フレーム、変化が無ければ epoch の比較だけ)。
    m_transients.Realize(ctx.resources);
    // 一時資源の実体を、論理名の束縛と、パスの入力へ配る (登録簿は毎フレーム作り直しているので、毎フレーム束縛する)。
    m_transients.Bind(ctx.resourceRegistry);
    if (m_afterPlanHook) {
        m_afterPlanHook(ctx);
    }

    // 遮蔽データはこのフレームの実行順から再構築し、除外されたパスの結果を使わない。
    // オクルージョンカリング (隠れた物を描かない処理) の準備。今フレームの実行順を見て、どのパスが深度を作るかを調べる。
    PrepareOcclusionForPlan(ctx, enabledNow);

    // GPU 計測の世代は実行計画とビュー構成に対応させ、後から対象の描画条件を追えるようにする。
    // GPU の計測が、どの計画・どのビューのものかを識別できるようにする。計画が変わったら世代番号を進める。
    const bool gpuViewAccepted = BeginGpuProfilerView(gpuView, topologyChanged);

    if (capture) {
        capture->Begin(graph.Declaration().Passes(), graph.GetLastReport());
        graph.Executor().SetPassCompletedHook([capture, &ctx](size_t index) { capture->Capture(index, ctx); });
    }

    // グラフに描画を記録し、このビューの GPU 計測を閉じて実行結果を保持する。
    // 検証用 (bindingguard): 有効なときは、パスの前に使わない描画先を結び付けて、前のパスの設定がパスをまたいで残っていても気づけるようにする。
    const bool poisonBindings = renderer::bindingguard::IsEnabled();
    if (poisonBindings) {
        m_bindingPoisonRT.Ensure(ctx.resources, 1, 1, 1);
    }
    const auto poison = m_bindingPoisonRT.Handle();
    bool ok = false;
    {
        FBZZ_PROFILE_SCOPE("RenderPipeline::GraphExecute");
        // グラフが決めた実行順に、パスを 1 つずつ実行する。
        ok = graph.Execute([&](size_t passIndex) {
            const size_t index = enabledNow[passIndex];
            auto& pass = *m_entries[index];
            const auto& setup = m_setups[index];
            // 計画で決めたこのパスの直前のバリア (使い方の切り替え・領域の引き継ぎと初期化・加速構造の同期) を出す。
            // ここで状態を決めた資源には、パスの中の束縛で描画器が自動の遷移を出さない。
            // 別のキューへ渡す区間の始まりと終わり・描画キューの待ちも、この並びに入っている (記録先のキューはここで切り替わる)。
            const auto& plannedBarriers = graph.GetLastReport().passBarriers;
            if (passIndex < plannedBarriers.size()) {
                SubmitPlannedBarriers(plannedBarriers[passIndex], ctx.resourceRegistry, ctx.commands, ctx.resources);
            }
            // 描画先の束縛は描画キューのパスだけ。コンピュートキューは描画先を持てない。
            const auto& passQueues = graph.GetLastReport().passQueues;
            const bool graphicsQueue = passIndex >= passQueues.size() || passQueues[passIndex] == renderer::GraphQueue::GRAPHICS;
            if (poisonBindings && graphicsQueue) {
                ctx.commands.SetRenderTarget(poison, ctx.resources);
            }
            // パスが自動の描画先を申告していれば、それを描画先に設定する。
            if (!setup.autoTarget.empty() && graphicsQueue) {
                const auto target = ctx.resourceRegistry.Target(renderer::GraphTargetId(setup.autoTarget));
                if (target.IsValid()) {
                    ctx.commands.SetRenderTarget(target, ctx.resources);
                }
            }
            // パスに、申告した資源だけを渡す。申告していない資源に触れるのを防ぐ。
            PassResources resources(ctx.resourceRegistry, setup.accesses, pass.Name(), &graph.Blackboard());
            ctx.passResources = &resources;
            pass.Execute(resources, ctx, out);
            ctx.passResources = nullptr;
        });
    }
    // グラフの外とやり取りする資源 (取り込んだ資源・グラフの後に読まれる資源) を、外の状態へ返す。
    SubmitPlannedBarriers(graph.GetLastReport().exitBarriers, ctx.resourceRegistry, ctx.commands, ctx.resources);
    // GPU 計測を閉じて、フックを元に戻す。
    if (gpuViewAccepted) {
        gpuView->profiler.GpuProfEndRecordedView();
    }
    graph.Executor().SetPassCompletedHook({});
    graph.Executor().SetGpuProfilerHooks({}, {});

    return ok;
}

} // namespace fbzz::renderer
