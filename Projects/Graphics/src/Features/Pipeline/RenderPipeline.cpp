/// @file    RenderPipeline.cpp
/// @brief   IRenderPass / raw pass の収集と RenderGraph への組み込み・実行。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "Graphics/Features/Pipeline/RenderPipeline.hpp"
#include "Graphics/Frame/Passes/RenderViewInputs.hpp"
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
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
#include <unordered_set>

namespace fbzz::renderer {

namespace {

/// @brief 動的な RenderPass 名を ProfilerRecord の寿命より長く保持する。
/// @note ProfilerMarker は const char* を保持するため、フレーム末尾で破棄される RenderGraph 内部文字列を直接渡すと AnalysisPanel がダングリングポインターを読む。
const char* InternRenderPassProfileName(std::string_view name)
{
    // パス名の文字列を、プログラムの終了まで消えない場所へ保存して、その先頭ポインターを返す。
    // 同じ名前は 1 つにまとめて保存する。プロファイラー (処理時間の計測) は文字列のポインターだけを持つので、元の文字列が消えると壊れた場所を読んでしまうのを防ぐ。
    static std::unordered_set<std::string> names;
    const auto [it, inserted] = names.emplace(name);
    (void)inserted;
    return it->c_str();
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
    m_graph.Blackboard().Clear();
    m_gpuBegin = {};
    m_gpuEnd = {};
}

std::vector<renderer::RenderResourceAccess> RenderPipeline::MakeAccesses(
    std::initializer_list<std::string_view> reads,
    std::initializer_list<std::string_view> writes)
{
    // 「読む資源」と「書く資源」の名前の並びから、アクセスの一覧 (どの資源をどう使うか) を作る。レンダーグラフはこの一覧から、パスの実行順を決める。
    using U  = renderer::RenderResourceUsage;
    using RA = renderer::RenderResourceAccess;
    std::vector<RA> accesses;
    accesses.reserve(reads.size() + writes.size());
    for (std::string_view r : reads) {
        accesses.push_back(RA{ std::string(r), U::Read });
    }
    for (std::string_view w : writes) {
        accesses.push_back(RA{ std::string(w), U::Write });
    }
    return accesses;
}

void RenderPipeline::DeclareTarget(std::string_view name,
                                    renderer::ResourceHandle<renderer::RenderTargetTag> handle,
                                    renderer::RenderGraphResourceDesc desc)
{
    // 描画先 (レンダーターゲット) をグラフへ申告する。確保はせず、名前とハンドルの対応だけを預かる。
    // 確保はしない。実体は呼び出し側 (ViewRenderTargets) が持ち、ここは «その名前が
    // どれを指すか» を申告と一緒に預かるだけ。記述の変更検出は Execute() の指紋が行う。
    m_resources.push_back({ std::string(name), desc, handle, {} });
}

void RenderPipeline::DeclareTexture(std::string_view name,
                                     renderer::ResourceHandle<renderer::TextureTag> handle,
                                     renderer::RenderGraphResourceDesc desc)
{
    // 読み書きできるテクスチャを、名前とハンドルの対応でグラフへ申告する。
    m_resources.push_back({ std::string(name), desc, {}, handle });
}

void RenderPipeline::DeclareBuffer(std::string_view name,
                                  renderer::ResourceHandle<renderer::BufferTag> handle,
                                  renderer::RenderGraphResourceDesc desc)
{
    // 通常のバッファ (GPU が読むデータの置き場) をグラフへ申告する。種類はバッファに固定する。
    desc.kind = renderer::RenderGraphResourceKind::Buffer;
    m_resources.push_back({ std::string(name), desc, {}, {}, handle });
}

void RenderPipeline::DeclareBuffer(std::string_view name,
                                  renderer::ResourceHandle<renderer::StructuredBufferTag> handle,
                                  renderer::RenderGraphResourceDesc desc)
{
    // 構造化バッファ版の別名。実処理は DeclareStructuredBuffer へ任せる。
    DeclareStructuredBuffer(name, handle, desc);
}

void RenderPipeline::DeclareStructuredBuffer(std::string_view name,
                                            renderer::ResourceHandle<renderer::StructuredBufferTag> handle,
                                            renderer::RenderGraphResourceDesc desc)
{
    // 構造化バッファ (同じ形の要素が並んだ GPU のバッファ) をグラフへ申告する。
    desc.kind = renderer::RenderGraphResourceKind::Buffer;
    m_resources.push_back({ std::string(name), desc, {}, {}, {}, handle });
}

void RenderPipeline::DeclareAccelerationStructure(std::string_view name,
                                                 renderer::ResourceHandle<renderer::AccelerationStructureTag> handle,
                                                 renderer::RenderGraphResourceDesc desc)
{
    // レイトレーシング用の加速構造 (光線と物の当たりを高速に調べる空間の索引) をグラフへ申告する。使い回し (エイリアス) は禁止する。
    desc.kind = renderer::RenderGraphResourceKind::AccelerationStructure;
    desc.allowAliasing = false;
    m_resources.push_back({ std::string(name), desc, {}, {}, {}, {}, handle });
}

void RenderPipeline::BindDeclaredResources(RenderViewInputs& ctx) const
{
    // 申告された資源の名前を、パスが名前から取り出せる登録簿 (resourceRegistry) へ登録する。
    // 呼ばれる時期: パスの実行前、毎フレーム。登録簿は毎回、申告から作り直す。
    // 登録簿はこのフレームの宣言から «導かれる» もの。別に持ち回らない。
    ctx.resourceRegistry.Clear();
    for (const auto& resource : m_resources) {
        if (resource.target.IsValid()) {
            ctx.resourceRegistry.BindTarget(resource.name, resource.target);
        }
        if (resource.texture.IsValid()) {
            ctx.resourceRegistry.BindTexture(resource.name, resource.texture);
        }
        if (resource.buffer.IsValid()) {
            ctx.resourceRegistry.BindBuffer(resource.name, resource.buffer);
        }
        if (resource.structuredBuffer.IsValid()) {
            ctx.resourceRegistry.BindStructuredBuffer(resource.name, resource.structuredBuffer);
        }
        if (resource.accelerationStructure.IsValid()) {
            ctx.resourceRegistry.BindAccelerationStructure(resource.name, resource.accelerationStructure);
        }
    }
}

void RenderPipeline::SetOutputs(std::initializer_list<std::string_view> outputs)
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
    // このビューが持つ資源を返却する。
    // 毒用の RT は呼び出し元 (ReleaseViewRenderTargets) がこの直後に RenderPipeline ごと
    // 作り直すので、ここで返さないとハンドルを握ったまま消える。
    m_bindingPoisonRT.Release(resources);
}

std::vector<size_t> RenderPipeline::CollectEnabledSetups(RenderViewInputs& ctx)
{
    // このフレームで実行するパスを選び、各パスに資源の申告 (Setup) をさせ、パイプラインの要求 (PSO) を集めて作らせる。実行するパスの番号の一覧を返す。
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
        && SupportsViewGpuOcclusion(ctx)
        && registeredAndEnabled(DEPTH_PREPASS) && registeredAndEnabled(BUILD_OCCLUSION_HIZ)
        && registeredAndEnabled(CULL_OCCLUDED_MESHES)
        && registeredAndEnabled(opaquePassName);

    // ビューごとのパス判定を先に終え、有効なパスだけに資源の申告を求める。
    // 有効なパスの番号を集める。無効なパス・上書きで無効にされたパスは飛ばす。
    std::vector<size_t> enabled;
    enabled.reserve(m_entries.size());
    for (size_t entryIndex = 0; entryIndex < m_entries.size(); ++entryIndex) {
        if (!m_entries[entryIndex] || !m_entries[entryIndex]->IsEnabled(ctx)) {
            continue;
        }
        const auto* override = FindOverride(m_entries[entryIndex]->Name());
        if (override && !override->enabled) {
            continue;
        }
        enabled.push_back(entryIndex);
    }

    // 各パスの Setup を呼び、そのパスが読む資源・書く資源・自動の描画先を申告させる。
    // 申告はこのフレームで 1 回だけ引く。Setup は Execute からも参照するので、グラフへ渡した後も生き続ける場所へ置く (ラムダは参照で掴む)。
    // 要素ごと作り直さない。assign すると全パスぶんの vector / string を毎フレーム確保し直すことになるため、中身だけ空にして容量は残す。
    m_setups.resize(m_entries.size());
    for (auto& setup : m_setups) {
        setup.accesses.clear();
        setup.autoTarget.clear();
        setup.allowCulling = true;
    }
    for (const size_t entryIndex : enabled) {
        PassBuilder builder(std::move(m_setups[entryIndex].accesses), std::move(m_setups[entryIndex].autoTarget));
        m_entries[entryIndex]->Setup(builder, ctx);
        PassSetup& setup = m_setups[entryIndex];
        builder.MoveOut(setup.accesses, setup.autoTarget);
        setup.allowCulling = m_entries[entryIndex]->AllowCulling();

        if (const auto* override = FindOverride(m_entries[entryIndex]->Name())) {
            ApplyOverride(*override, setup.accesses, setup.allowCulling);
        }
    }

    // 有効なパスの PSO 要求を集め、描画の記録前にまとめて作らせる。Execute 中は作成済みの PSO を探すだけになる。
    // 有効なパスの PSO の要求を集め、まとめて作らせる。描画の途中で PSO を作ると処理が止まるので、先に作っておく。
    m_pipelineRequests.Clear();
    for (const size_t entryIndex : enabled) {
        m_entries[entryIndex]->RequestPipelines(m_pipelineRequests, ctx);
    }
    for (const auto& request : m_pipelineRequests.Requests()) {
        ctx.commands.RequestPipeline(request, ctx.resources);
    }
    ctx.commands.FlushPipelineRequests();
    return enabled;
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
    MixBytes(&desc.kind, sizeof(desc.kind));
    MixBytes(&desc.width, sizeof(desc.width));
    MixBytes(&desc.height, sizeof(desc.height));
    MixBytes(&desc.format, sizeof(desc.format));
    MixBytes(&desc.colorCount, sizeof(desc.colorCount));
    MixBytes(&desc.withDepth, sizeof(desc.withDepth));
    MixBytes(&desc.external, sizeof(desc.external));
    MixBytes(&desc.transient, sizeof(desc.transient));
    MixBytes(&desc.byteSize, sizeof(desc.byteSize));
    MixBytes(&desc.stride, sizeof(desc.stride));
    MixBytes(&desc.allowAliasing, sizeof(desc.allowAliasing));
}

void RenderPipeline::GraphFingerprint::MixOutput(std::string_view name)
{
    // 出力の名前 (または方針を表す文字列) を指紋へ混ぜる。
    MixString(name);
}

void RenderPipeline::GraphFingerprint::MixPass(
    std::string_view name, bool allowCulling,
    const std::vector<renderer::RenderResourceAccess>& accesses)
{
    // パスの名前・カリング許可・資源へのアクセスを指紋へ混ぜる。
    MixString(name);
    MixBytes(&allowCulling, sizeof(allowCulling));
    for (const auto& access : accesses) {
        MixString(access.name);
        MixBytes(&access.usage, sizeof(access.usage));
        MixBytes(&access.purpose, sizeof(access.purpose));
    }
}

uint64_t RenderPipeline::ComputeGraphFingerprint(const std::vector<size_t>& enabled) const
{
    // 有効なパス・資源・出力から、グラフの構成を表す指紋を計算する。
    // 前フレームと指紋が同じなら構成は同じと見なして、実行計画 (依存の解析) の作り直しを省ける。
    GraphFingerprint fingerprint;
    // 実行順の決め方そのものも鍵に含める。方針が変われば同じ申告でも別の順序になる。
    fingerprint.MixOutput(m_policy == renderer::RenderGraphSchedulePolicy::MinimizeLifetimes
                          ? "policy:MinimizeLifetimes" : "policy:RegistrationOrder");
    // 寸法も混ぜる。パス依存が同じでも Viewport リサイズ後は旧寸法の
    // 物理 RT を再利用できないため。
    for (const auto& resource : m_resources) {
        fingerprint.MixResource(resource.name, resource.desc);
    }
    for (const auto& output : m_outputs) {
        fingerprint.MixOutput(output);
    }
    for (const size_t i : enabled) {
        fingerprint.MixPass(m_entries[i]->Name(), m_setups[i].allowCulling, m_setups[i].accesses);
    }
    return fingerprint.Value();
}

void RenderPipeline::BuildGraph(const std::vector<size_t>& enabled)
{
    // 申告された資源・出力・有効なパスを、レンダーグラフ (パスの依存から実行順を決める仕組み) へ登録する。
    // 呼ばれる時期: 構成が前フレームから変わったときだけ。
    FBZZ_PROFILE_SCOPE("RenderPipeline::BuildGraph");
    m_graph.Clear();
    m_graph.Planner().SetScheduleMode(m_policy == renderer::RenderGraphSchedulePolicy::MinimizeLifetimes
        ? renderer::RenderGraphScheduleMode::MinimizeLifetimes
        : renderer::RenderGraphScheduleMode::RegistrationOrder);

    for (const auto& resource : m_resources) {
        m_graph.Declaration().DeclareResource(resource.name, resource.desc);
    }
    for (const auto& output : m_outputs) {
        m_graph.Declaration().AddOutput(output);
    }
    for (const size_t index : enabled) {
        const auto& setup = m_setups[index];
        m_graph.Declaration().AddPass(m_entries[index]->Name(), setup.accesses, {}, setup.allowCulling);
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

bool RenderPipeline::PlanGraphIfChanged(const std::vector<size_t>& enabledNow, uint64_t fingerprint, bool topologyChanged)
{
    // 構成が変わったときだけ、グラフを作り直して依存の解析 (Plan) をやり直す。成功なら true。
    auto& graph = m_graph;
    {
        FBZZ_PROFILE_SCOPE("RenderPipeline::Plan");
        // 失敗 (循環した依存や、書き手の無い資源) したら、有効なパスを全部ログに出して終了する。
        if (topologyChanged) {
            BuildGraph(enabledNow);
            if (!graph.Plan()) {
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
    PrepareViewOcclusion(ctx, occlusionPasses);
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
    const uint64_t fingerprint = ComputeGraphFingerprint(enabledNow);
    const bool topologyChanged = !m_planValid
        || enabledNow != m_lastEnabledEntryIndices
        || fingerprint != m_lastGraphFingerprint;

    auto& graph = m_graph;
    if (!PlanGraphIfChanged(enabledNow, fingerprint, topologyChanged)) {
        return false;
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
            if (poisonBindings) {
                ctx.commands.SetRenderTarget(poison, ctx.resources);
            }
            // パスが自動の描画先を申告していれば、それを描画先に設定する。
            if (!setup.autoTarget.empty()) {
                const auto target = ctx.resourceRegistry.Target(setup.autoTarget);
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
    // GPU 計測を閉じて、フックを元に戻す。
    if (gpuViewAccepted) {
        gpuView->profiler.GpuProfEndRecordedView();
    }
    graph.Executor().SetPassCompletedHook({});
    graph.Executor().SetGpuProfilerHooks({}, {});

    return ok;
}

} // namespace fbzz::renderer
