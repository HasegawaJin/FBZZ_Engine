/// @file    RenderPipeline.cpp
/// @brief   IRenderPass / raw pass の収集と RenderGraph への組み込み・実行。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "Graphics/Pipeline/RenderPipeline.hpp"
#include "Graphics/Pipeline/Passes/RenderPassContext.hpp"
#include <Graphics/Pipeline/Capture/RenderPassCapture.hpp>
#include <Graphics/Pipeline/Culling/GpuHiZ.hpp>
#include <Graphics/Renderer/View/RenderPassNames.hpp>
#include <Graphics/Passes/Geometry/GeometryPasses.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Commands/RenderBindingGuard.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <algorithm>
#include <unordered_set>

namespace fbzz::renderer {

namespace {

/// @brief 動的な RenderPass 名を ProfilerRecord の寿命より長く保持する。
/// @note ProfilerMarker は const char* を保持するため、フレーム末尾で破棄される RenderGraph 内部文字列を直接渡すと AnalysisPanel がダングリングポインターを読む。
const char* InternRenderPassProfileName(std::string_view name)
{
    static std::unordered_set<std::string> names;
    const auto [it, inserted] = names.emplace(name);
    (void)inserted;
    return it->c_str();
}

} // namespace

const RenderEnvironmentInput& RenderPassInputs::Environment() const
{
    static const RenderEnvironmentInput empty;
    return renderInputs ? renderInputs->View().environment : empty;
}

void RenderPipeline::BeginBuild()
{
    // パス本体と raw pass のラムダは RenderPassContext を参照するため毎フレーム破棄する。Plan 結果は別の永続状態として残し、構成不変フレームでは依存解析を省略できる。
    m_entries.clear();
    m_resources.clear();
    m_outputs.clear();
    m_gpuBegin = {};
    m_gpuEnd = {};
}

std::vector<renderer::RenderGraph::ResourceAccess> RenderPipeline::MakeAccesses(
    std::initializer_list<std::string_view> reads,
    std::initializer_list<std::string_view> writes)
{
    using U  = renderer::RenderGraph::ResourceUsage;
    using RA = renderer::RenderGraph::ResourceAccess;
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
                                    renderer::RenderGraph::ResourceDesc desc)
{
    // 確保はしない。実体は呼び出し側 (ViewRenderTargets) が持ち、ここは «その名前が
    // どれを指すか» を申告と一緒に預かるだけ。記述の変更検出は Execute() の指紋が行う。
    m_resources.push_back({ std::string(name), desc, handle, {} });
}

void RenderPipeline::DeclareTexture(std::string_view name,
                                     renderer::ResourceHandle<renderer::TextureTag> handle,
                                     renderer::RenderGraph::ResourceDesc desc)
{
    m_resources.push_back({ std::string(name), desc, {}, handle });
}

void RenderPipeline::DeclareBuffer(std::string_view name,
                                  renderer::ResourceHandle<renderer::BufferTag> handle,
                                  renderer::RenderGraph::ResourceDesc desc)
{
    desc.kind = renderer::RenderGraph::ResourceKind::Buffer;
    m_resources.push_back({ std::string(name), desc, {}, {}, handle });
}

void RenderPipeline::DeclareBuffer(std::string_view name,
                                  renderer::ResourceHandle<renderer::StructuredBufferTag> handle,
                                  renderer::RenderGraph::ResourceDesc desc)
{
    DeclareStructuredBuffer(name, handle, desc);
}

void RenderPipeline::DeclareStructuredBuffer(std::string_view name,
                                            renderer::ResourceHandle<renderer::StructuredBufferTag> handle,
                                            renderer::RenderGraph::ResourceDesc desc)
{
    desc.kind = renderer::RenderGraph::ResourceKind::Buffer;
    m_resources.push_back({ std::string(name), desc, {}, {}, {}, handle });
}

void RenderPipeline::DeclareAccelerationStructure(std::string_view name,
                                                 renderer::ResourceHandle<renderer::AccelerationStructureTag> handle,
                                                 renderer::RenderGraph::ResourceDesc desc)
{
    desc.kind = renderer::RenderGraph::ResourceKind::AccelerationStructure;
    desc.allowAliasing = false;
    m_resources.push_back({ std::string(name), desc, {}, {}, {}, {}, handle });
}

void RenderPipeline::BindDeclaredResources(RenderPassContext& ctx) const
{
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
    m_outputs.clear();
    for (std::string_view o : outputs) {
        m_outputs.emplace_back(o);
    }
}

void RenderPipeline::SetPassOverrides(std::vector<renderer::RenderPassOverride> overrides)
{
    m_overrides = std::move(overrides);
}

void RenderPipeline::ApplyOverride(const renderer::RenderPassOverride& over,
                                   std::vector<renderer::RenderGraph::ResourceAccess>& accesses,
                                   bool& allowCulling)
{
    allowCulling = allowCulling && over.allowCulling;

    // 追加の Read は «このパスはこれを待つ» という申告。順序を直に書かせない
    // 代わりに依存を足させるので、実行順が動いても理由がグラフに残る。
    for (const std::string& read : over.extraReads) {
        const bool declared = std::any_of(accesses.begin(), accesses.end(),
            [&read](const renderer::RenderGraph::ResourceAccess& access) {
                return access.name == read;
            });
        if (!declared) {
            accesses.push_back({ read, renderer::RenderGraph::ResourceUsage::Read });
        }
    }
}

const renderer::RenderPassOverride* RenderPipeline::FindOverride(std::string_view name) const
{
    const auto it = std::find_if(m_overrides.begin(), m_overrides.end(),
        [name](const renderer::RenderPassOverride& entry) { return entry.MatchesPass(name); });
    return it == m_overrides.end() ? nullptr : &*it;
}

void RenderPipeline::SetGpuProfilerHooks(std::function<void(std::string_view)> begin,
                                          std::function<void(std::string_view)> end)
{
    m_gpuBegin = std::move(begin);
    m_gpuEnd   = std::move(end);
}

void RenderPipeline::ReleaseViewResources(renderer::ResourceManager& resources)
{
    // 毒用の RT は呼び出し元 (ReleaseViewRenderTargets) がこの直後に RenderPipeline ごと
    // 作り直すので、ここで返さないとハンドルを握ったまま消える。
    m_bindingPoisonRT.Release(resources);
}

std::vector<size_t> RenderPipeline::CollectEnabledSetups(RenderPassContext& ctx)
{
    // GPU 遮蔽には、遮蔽深度ターゲットとパス列の両方が必要になる。
    const auto registeredAndEnabled = [&](std::string_view name) {
        const auto* override = FindOverride(name);
        if (override && !override->enabled) {
            return false;
        }
        return std::any_of(m_entries.begin(), m_entries.end(),
            [name](const auto& pass) { return pass && pass->Name() == name; });
    };
    const std::string_view opaquePassName = ctx.isDeferred ? passname::DEFERRED_GBUFFER : passname::FORWARD_OPAQUE;
    ctx.gpuOcclusionEnabled = ctx.resourceRegistry.Target(OCCLUDER_DEPTH).IsValid()
        && SupportsViewGpuOcclusion(ctx)
        && registeredAndEnabled(DEPTH_PREPASS) && registeredAndEnabled(BUILD_OCCLUSION_HIZ)
        && registeredAndEnabled(CULL_OCCLUDED_MESHES)
        && registeredAndEnabled(opaquePassName);

    // ビューごとのパス判定を先に終え、有効なパスだけに資源の申告を求める。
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
    m_pipelineRequests.Clear();
    for (const size_t entryIndex : enabled) {
        m_entries[entryIndex]->RequestPipelines(m_pipelineRequests, ctx);
    }
    for (const auto& request : m_pipelineRequests.Requests()) {
        ctx.renderer.RequestPipeline(request, ctx.resources);
    }
    ctx.renderer.FlushPipelineRequests();
    return enabled;
}

void RenderPipeline::GraphFingerprint::MixBytes(const void* data, size_t size)
{
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i) {
        m_value ^= bytes[i];
        // FNV-1a prime
        m_value *= 1099511628211ull;
    }
}

void RenderPipeline::GraphFingerprint::MixString(std::string_view text)
{
    MixBytes(text.data(), text.size());
    const char separator = '\0';
    MixBytes(&separator, 1);
}

void RenderPipeline::GraphFingerprint::MixResource(
    std::string_view name, const renderer::RenderGraph::ResourceDesc& desc)
{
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
    MixString(name);
}

void RenderPipeline::GraphFingerprint::MixPass(
    std::string_view name, bool allowCulling,
    const std::vector<renderer::RenderGraph::ResourceAccess>& accesses)
{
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
    FBZZ_PROFILE_SCOPE("RenderPipeline::BuildGraph");
    m_graph.Clear();
    m_graph.SetSchedulePolicy(m_policy == renderer::RenderGraphSchedulePolicy::MinimizeLifetimes
        ? renderer::RenderGraph::SchedulePolicy::MinimizeLifetimes
        : renderer::RenderGraph::SchedulePolicy::RegistrationOrder);

    for (const auto& resource : m_resources) {
        m_graph.DeclareResource(resource.name, resource.desc);
    }
    for (const auto& output : m_outputs) {
        m_graph.AddOutput(output);
    }
    for (const size_t index : enabled) {
        const auto& setup = m_setups[index];
        m_graph.AddPass(m_entries[index]->Name(), setup.accesses, {}, setup.allowCulling);
    }
    m_graph.SetProfilerHooks(
        [](std::string_view name) {
            profiler::Profiler::BeginSample(
                profiler::ProfilerMarker(InternRenderPassProfileName(name), "Rendering"));
        },
        [](std::string_view) { profiler::Profiler::EndSample(); });
    m_graph.SetDebugLogHook([](const char* msg) { FBZZ_LOG_ERROR("%s", msg); });
}

bool RenderPipeline::Execute(RenderPassContext& ctx, RenderPassCapture* capture,
                             const GpuProfilerViewMetadata* gpuView,
                             const ResolvedRenderPlan* gpuPlan)
{
    FBZZ_PROFILE_SCOPE("RenderPipeline::Execute");
    m_lastGpuProfilerView = {};
    if (capture) {
        capture->Invalidate();
    }

    // このフレームの資源とパスを確定し、前回の実行計画を再利用できるか調べる。
    BindDeclaredResources(ctx);
    const std::vector<size_t> enabledNow = CollectEnabledSetups(ctx);
    const uint64_t fingerprint = ComputeGraphFingerprint(enabledNow);
    const bool topologyChanged = !m_planValid
        || enabledNow != m_lastEnabledEntryIndices
        || fingerprint != m_lastGraphFingerprint;

    auto& graph = m_graph;
    {
        FBZZ_PROFILE_SCOPE("RenderPipeline::Plan");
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

    // 遮蔽データはこのフレームの実行順から再構築し、除外されたパスの結果を使わない。
    ctx.gpuOcclusionTerrain = false;
    ctx.gpuOccluderDepthReady = false;
    ctx.gpuOcclusionArguments.clear();
    ctx.gpuOccluderItems.clear();
    ctx.gpuOcclusionCounted.clear();
    OcclusionPasses occlusionPasses{false, false, false, false};
    if (ctx.occlusionCullingEnabled && ctx.occlusionCuller) {
        bool deferredDepth = false;
        bool depthPrepass = false;
        const auto& passes = graph.GetPasses();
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

    // GPU 計測の世代は実行計画とビュー構成に対応させ、後から対象の描画条件を追えるようにする。
    bool gpuViewAccepted = false;
    if (gpuView && gpuPlan) {
        if (topologyChanged || !m_gpuProfileRenderPlanValid || m_gpuProfileRenderPlan != *gpuPlan) {
            ++m_gpuProfilePlanGeneration;
            m_gpuProfileRenderPlan = *gpuPlan;
            m_gpuProfileRenderPlanValid = true;
        }
        m_lastGpuProfilerView = *gpuView;
        m_lastGpuProfilerView.planGeneration = m_gpuProfilePlanGeneration;
        gpuViewAccepted = ctx.renderer.GpuProfRecordView(m_lastGpuProfilerView);
    }
    // 受付後の native 開始失敗は executor がパス計測だけを抑止し、他ビューへの混入を防ぐ。
    if (!gpuView || gpuViewAccepted) {
        graph.SetGpuProfilerHooks(m_gpuBegin, m_gpuEnd);
    } else {
        graph.SetGpuProfilerHooks({}, {});
    }

    if (capture) {
        capture->Begin(graph.GetPasses(), graph.GetLastReport());
        graph.SetPassCompletedHook([capture, &ctx](size_t index) { capture->Capture(index, ctx); });
    }

    // グラフに描画を記録し、このビューの GPU 計測を閉じて実行結果を保持する。
    const bool poisonBindings = renderer::bindingguard::IsEnabled();
    if (poisonBindings) {
        m_bindingPoisonRT.Ensure(ctx.resources, 1, 1, 1);
    }
    const auto poison = m_bindingPoisonRT.Handle();
    bool ok = false;
    {
        FBZZ_PROFILE_SCOPE("RenderPipeline::GraphExecute");
        ok = graph.Execute([&](size_t passIndex) {
            const size_t index = enabledNow[passIndex];
            auto& pass = *m_entries[index];
            const auto& setup = m_setups[index];
            if (poisonBindings) {
                ctx.renderer.SetRenderTarget(poison, ctx.resources);
            }
            if (!setup.autoTarget.empty()) {
                const auto target = ctx.resourceRegistry.Target(setup.autoTarget);
                if (target.IsValid()) {
                    ctx.renderer.SetRenderTarget(target, ctx.resources);
                }
            }
            PassResources resources(ctx.resourceRegistry, setup.accesses, pass.Name());
            ctx.passResources = &resources;
            pass.Execute(resources, ctx);
            ctx.passResources = nullptr;
        });
    }
    if (gpuViewAccepted) {
        ctx.renderer.GpuProfEndRecordedView();
    }
    graph.SetPassCompletedHook({});
    graph.SetGpuProfilerHooks({}, {});

    return ok;
}

} // namespace fbzz::renderer
