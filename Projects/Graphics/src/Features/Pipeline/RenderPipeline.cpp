/// @file    RenderPipeline.cpp
/// @brief   1 ビューのパスの登録と、描画グラフの計画・実行の段取り。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "Graphics/Features/Pipeline/RenderPipeline.hpp"
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/RenderGraph/GraphFingerprint.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphPacking.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Commands/RenderBindingGuard.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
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

/// @brief 資源の形から、ヒープへ置く大きさ・位置の単位・ヒープの種類をデバイスへ問い合わせる。答えられなければ GPU を使わない見積もりに倒す。
RenderGraphAllocationInfo QueryGraphResourceAllocation(ResourceManager& resources, const RenderGraphResourceDesc& desc)
{
    // 描画先とテクスチャだけが、置き方 (タイル配置) によって画素数からの見積もりより大きくなる。デバイスに聞く。
    PlacedAllocationInfo info;
    if (desc.kind == RenderGraphResourceKind::RenderTarget) {
        RenderTargetDesc target;
        target.colorCount = desc.colorCount;
        target.format = desc.format;
        target.withDepth = desc.withDepth;
        target.reversedZ = desc.reversedZ;
        target.withStencil = desc.withStencil;
        info = resources.RenderTargets().QueryRenderTargetAllocation(desc.width, desc.height, target);
    } else if (desc.kind == RenderGraphResourceKind::Texture) {
        info = resources.RenderTargets().QueryComputeTextureAllocation(desc.width, desc.height);
    }

    // デバイスが答えられない (GPU が無いテスト・未対応の形) ときは、GPU を使わない見積もりを使う。
    if (info.sizeBytes == 0) {
        return EstimateAllocation(desc);
    }
    return RenderGraphAllocationInfo{info.sizeBytes, info.alignment, static_cast<uint32_t>(info.kind)};
}

} // namespace

void RenderPipeline::BeginBuild()
{
    // 1 フレーム分のパイプライン (パスの並びと資源の宣言) の組み立てを始める前に、前フレームの内容を空にする。
    // パス本体は RenderViewInputs を参照するため毎フレーム破棄する。計画の結果は別の永続状態として残し、構成不変フレームでは依存解析を省略できる。
    m_passes.clear();
    m_resourceTable.Clear();
    m_afterPlanHook = {};
    m_graph.Blackboard().Clear();
    m_gpuBegin = {};
    m_gpuEnd = {};
}

void RenderPipeline::SetGpuProfilerHooks(std::function<void(std::string_view)> begin, std::function<void(std::string_view)> end)
{
    // GPU の処理時間計測の「開始」と「終了」の呼び出し先 (フック) を保存する。パスごとに前後で呼ばれる。
    m_gpuBegin = std::move(begin);
    m_gpuEnd = std::move(end);
}

void RenderPipeline::ReleaseViewResources(ResourceManager& resources)
{
    // ビューの破棄。このビューが持つ資源を返却する。
    // 毒用の RT は呼び出し元がこの直後に RenderPipeline ごと捨てるので、ここで返さないとハンドルを握ったまま消える。
    m_bindingPoisonRT.Release(resources);
    // 一時資源 (ヒープに置いた中間テクスチャ) も返し、共有ヒープの申告も取り下げる。実体が無くなるので、次の Execute は必ず計画から作り直す。
    m_transients.Release(resources);
    m_planValid = false;
}

void RenderPipeline::ReleaseForResize(ResourceManager& resources)
{
    // 解像度の変更。一時資源の実体と専用ヒープだけを返し、共有ヒープの申告は持ち続ける。
    // 申告を取り下げると、ビューが 1 つだけのとき共有ヒープが返され、必要量が同じでも作り直しになる。
    // 毒用の 1x1 の RT は解像度に関係せず、パイプラインも使い続けるので返さない。
    m_transients.ReleasePlacement(resources);
    // 資源の大きさが変わるので、次の Execute は計画から作り直し、新しい必要量で申告を置き換える。
    m_planValid = false;
}

uint64_t RenderPipeline::ComputeGraphFingerprint(const std::vector<size_t>& enabled, bool asyncComputeQueue) const
{
    // 有効なパス・資源・出力から、グラフの構成を表す指紋を計算する。
    // 前フレームと指紋が同じなら構成は同じと見なして、実行計画 (依存の解析) の作り直しを省ける。
    FBZZ_PROFILE_SCOPE("RenderPipeline::ComputeGraphFingerprint");
    GraphFingerprint fingerprint;
    // 実行順の決め方そのものも鍵に含める。方針が変われば同じ申告でも別の順序になる。
    fingerprint.MixOutput(m_policy == RenderGraphSchedulePolicy::MinimizeLifetimes
                          ? "policy:MinimizeLifetimes" : "policy:RegistrationOrder");
    // 別のキューを使えるかも鍵に含める。使えるかどうかで、同じ申告でもパスのキューと実行順が変わる。
    fingerprint.MixOutput(asyncComputeQueue ? "queue:AsyncCompute" : "queue:GraphicsOnly");
    // 資源の記述 (寸法を含む) と出力、有効なパスの申告を、この順に混ぜる。
    m_resourceTable.MixInto(fingerprint);
    m_setupCollector.MixInto(fingerprint, m_passes, enabled);
    return fingerprint.Value();
}

void RenderPipeline::BuildGraph(const std::vector<size_t>& enabled, bool asyncComputeQueue)
{
    // 申告された資源・出力・有効なパスを、レンダーグラフ (パスの依存から実行順を決める仕組み) へ登録する。
    // 呼ばれる時期: 構成が前フレームから変わったときだけ。
    FBZZ_PROFILE_SCOPE("RenderPipeline::BuildGraph");
    m_graph.Clear();
    m_graph.Planner().SetScheduleMode(m_policy == RenderGraphSchedulePolicy::MinimizeLifetimes
        ? RenderGraphScheduleMode::MinimizeLifetimes
        : RenderGraphScheduleMode::RegistrationOrder);
    // 別のキューを使えない構成では、パスが望んでもすべて描画キューで走る (計画は望まなかったときと同じ)。
    m_graph.Planner().SetAsyncComputeQueue(asyncComputeQueue);

    // 資源と出力は表から、パスは確定した申告から書く。グラフのパスの番号は enabled の添字と同じ順になる。
    m_resourceTable.DeclareInto(m_graph.Declaration());
    for (const size_t index : enabled) {
        const PassSetupCollector::PassSetup& setup = m_setupCollector.Setup(index);
        m_graph.Declaration().AddPass(m_passes[index]->Name(), setup.accesses, {}, setup.allowCulling, setup.queue);
    }

    // パスごとの CPU 時間を計測するため、パスの前後でプロファイラーの計測の開始と終了を呼ぶようにする。
    m_graph.Executor().SetProfilerHooks(
        [](std::string_view name) {
            profiler::Profiler::BeginSample(profiler::ProfilerMarker(InternRenderPassProfileName(name), "Rendering"));
        },
        [](std::string_view) { profiler::Profiler::EndSample(); });
    // 計画の作成中に問題が起きたときのエラーログの出力先を設定する。
    m_graph.Planner().SetDebugLogHook([](const char* msg) { FBZZ_LOG_ERROR("%s", msg); });
}

bool RenderPipeline::PlanGraphIfChanged(const std::vector<size_t>& enabled, uint64_t fingerprint, bool topologyChanged,
                                        bool asyncComputeQueue, ResourceManager& resources)
{
    // 構成が変わったときだけ、グラフを作り直して依存の解析 (Plan) をやり直す。成功なら true。
    FBZZ_PROFILE_SCOPE("RenderPipeline::Plan");
    if (!topologyChanged) {
        return true;
    }

    BuildGraph(enabled, asyncComputeQueue);
    // 資源の置く大きさはデバイスにしか分からない (テクスチャのタイル配置で、画素数から見積もった値より大きくなる)。計画のあいだだけ問い合わせる。
    m_graph.Planner().SetAllocationFn([&resources](const RenderGraphResourceDesc& desc) {
        return QueryGraphResourceAllocation(resources, desc);
    });
    const bool planned = m_graph.Plan();
    m_graph.Planner().SetAllocationFn({});

    // 失敗 (循環した依存や、書き手の無い資源) したら、有効なパスを全部ログに出して終了する。どのパスが原因かを追えるようにする。
    if (!planned) {
        m_planValid = false;
        FBZZ_LOG_ERROR("RenderGraph::Plan() failed — dependency cycle or missing resource writer.");
        for (const size_t index : enabled) {
            const std::string_view name = m_passes[index]->Name();
            FBZZ_LOG_ERROR("  enabled pass[%zu]: %.*s", index, static_cast<int>(name.size()), name.data());
        }
        return false;
    }
    m_planValid = true;

    // 計画が決めた置き場所を一時資源へ渡す (配置が前回と同じなら何もしない)。実体は Execute が Realize で揃える。
    m_transients.Reconcile(resources, m_graph.GetLastReport());
    // 構成テキストは構成が変わったときだけ作る。毎フレーム作ると文字列連結が乗るうえ、差分を見たいのは «変わった瞬間» だけ。
    m_lastPlanDescription = m_graph.DescribeLastPlan();

    // 次のフレームが同じ構成か判定するため、計画を作った有効パスと鍵を保持する。
    m_lastEnabledPassIndices = enabled;
    m_lastGraphFingerprint = fingerprint;
    return true;
}

bool RenderPipeline::BeginGpuProfilerView(const GpuViewRecording* gpuView, bool topologyChanged)
{
    // GPU の計測が、どの計画・どのビューのものかを識別できるようにする。計画が変わったら世代番号を進める。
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
        m_graph.Executor().SetGpuProfilerHooks(m_gpuBegin, m_gpuEnd);
    } else {
        m_graph.Executor().SetGpuProfilerHooks({}, {});
    }
    return gpuViewAccepted;
}

bool RenderPipeline::RecordPasses(RenderViewInputs& ctx, RenderPassOutputs& out, const std::vector<size_t>& enabled)
{
    // 計画した順にパスを 1 つずつ記録する。
    FBZZ_PROFILE_SCOPE("RenderPipeline::GraphExecute");

    // 検証用 (bindingguard): 有効なときは、パスの前に使わない描画先を結び付けて、前のパスの設定がパスをまたいで残っていても気づけるようにする。
    const bool poisonBindings = bindingguard::IsEnabled();
    if (poisonBindings) {
        m_bindingPoisonRT.Ensure(ctx.resources, 1, 1, 1);
    }
    const auto poison = m_bindingPoisonRT.Handle();

    return m_graph.Execute([&](size_t passIndex) {
        const size_t index = enabled[passIndex];
        IRenderPass& pass = *m_passes[index];
        const PassSetupCollector::PassSetup& setup = m_setupCollector.Setup(index);
        const RenderGraphExecutionReport& report = m_graph.GetLastReport();

        // 計画で決めたこのパスの直前のバリア (使い方の切り替え・領域の引き継ぎと初期化・加速構造の同期) を出す。
        // ここで状態を決めた資源には、パスの中の束縛で描画器が自動の遷移を出さない。
        // 別のキューへ渡す区間の始まりと終わり・描画キューの待ちも、この並びに入っている (記録先のキューはここで切り替わる)。
        if (passIndex < report.passBarriers.size()) {
            m_barrierSubmitter.Submit(report.passBarriers[passIndex], report.lifetimes, ctx.resourceRegistry, ctx.graphCommands,
                                      ctx.resources);
        }

        // 描画先の束縛は描画キューのパスだけ。コンピュートキューは描画先を持てない。
        const bool graphicsQueue = passIndex >= report.passQueues.size() || report.passQueues[passIndex] == GraphQueue::GRAPHICS;
        if (poisonBindings && graphicsQueue) {
            ctx.commands.SetRenderTarget(poison, ctx.resources);
        }
        // パスが自動の描画先を申告していれば、それを描画先に設定する。
        if (!setup.autoTarget.empty() && graphicsQueue) {
            const auto target = ctx.resourceRegistry.Target(GraphTargetId(setup.autoTarget));
            if (target.IsValid()) {
                ctx.commands.SetRenderTarget(target, ctx.resources);
            }
        }

        // パスに、申告した資源だけを渡す。申告していない資源に触れるのを防ぐ。
        PassResources resources(ctx.resourceRegistry, setup.accesses, pass.Name(), &m_graph.Blackboard());
        ctx.passResources = &resources;
        pass.Execute(resources, ctx, out);
        ctx.passResources = nullptr;
    });
}

bool RenderPipeline::Execute(RenderViewInputs& ctx, RenderPassOutputs& out, RenderPassCapture* capture, const GpuViewRecording* gpuView)
{
    // 1 ビューぶんの描画グラフを実行する。成功したら true。
    // 手順: (1) 資源の登録と有効なパスの決定、(2) 構成が変わっていれば実行計画を作り直す、(3) 一時資源の実体を揃える、
    //       (4) オクルージョンの準備、(5) GPU 計測の準備、(6) パスを実行順に呼び出して描画命令を記録する、(7) 後始末。
    FBZZ_PROFILE_SCOPE("RenderPipeline::Execute");
    m_lastGpuProfilerView = {};
    if (capture) {
        capture->Invalidate();
    }

    // (1) このフレームの資源を登録簿へ流し、GPU 遮蔽の可否を決めてから、載るパスと申告を集める。
    // GPU 遮蔽の可否は、読むパスの Plan に入るので、パスの有効判定より先に決める。
    m_resourceTable.BindTo(ctx.resourceRegistry);
    ResolveGpuOcclusion(ctx);
    const std::vector<size_t> enabled = m_setupCollector.Collect(m_passes, ctx);

    // (2) 前回の実行計画を再利用できるか調べ、構成が変わったとき (topologyChanged) だけ計画し直す。
    // パスを撮影するフレームは別のキューを使わない。撮影はパスの直後に描画キューで写すので、別のキューで走るパスの結果をまだ読めない。
    const bool asyncComputeQueue = m_asyncComputeQueue && capture == nullptr;
    const uint64_t fingerprint = ComputeGraphFingerprint(enabled, asyncComputeQueue);
    const bool topologyChanged = !m_planValid || enabled != m_lastEnabledPassIndices || fingerprint != m_lastGraphFingerprint;
    if (!PlanGraphIfChanged(enabled, fingerprint, topologyChanged, asyncComputeQueue, ctx.resources)) {
        return false;
    }

    // (3) 実体を揃える。共有ヒープが他のビューの申告で作り直されていたら、ここで置き直す (毎フレーム、変化が無ければ世代の比較だけ)。
    // 一時資源の実体を、論理名の束縛と、パスの入力へ配る (登録簿は毎フレーム作り直しているので、毎フレーム束縛する)。
    m_transients.Realize(ctx.resources);
    m_transients.Bind(ctx.resourceRegistry);
    if (m_afterPlanHook) {
        m_afterPlanHook(ctx);
    }

    // (4) 遮蔽データはこのフレームの実行順から再構築し、除外されたパスの結果を使わない。
    PrepareOcclusionForPlan(ctx, enabled);

    // (5) GPU 計測の世代は実行計画とビュー構成に対応させ、後から対象の描画条件を追えるようにする。
    const bool gpuViewAccepted = BeginGpuProfilerView(gpuView, topologyChanged);
    if (capture) {
        capture->Begin(m_graph.Declaration().Passes(), m_graph.GetLastReport());
        m_graph.Executor().SetPassCompletedHook([capture, &ctx](size_t index) { capture->Capture(index, ctx); });
    }

    // (6) グラフに描画を記録する。
    const bool ok = RecordPasses(ctx, out, enabled);

    // (7) グラフの外とやり取りする資源 (取り込んだ資源・グラフの後に読まれる資源) を、外の状態へ返す。
    // GPU 計測を閉じて、フックを元に戻す。
    const RenderGraphExecutionReport& report = m_graph.GetLastReport();
    m_barrierSubmitter.Submit(report.exitBarriers, report.lifetimes, ctx.resourceRegistry, ctx.graphCommands, ctx.resources);
    if (gpuViewAccepted) {
        gpuView->profiler.GpuProfEndRecordedView();
    }
    m_graph.Executor().SetPassCompletedHook({});
    m_graph.Executor().SetGpuProfilerHooks({}, {});
    return ok;
}

} // namespace fbzz::renderer
