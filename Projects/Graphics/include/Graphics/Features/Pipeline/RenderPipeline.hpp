/// @file    RenderPipeline.hpp
/// @brief   1 ビューのパスの登録と、描画グラフの計画・実行の段取り。
/// @author  Hasegawa Jin
/// @date    2026-06-18

/// @note AddPass<T>() で型付きパスをフレームごとに登録し、Execute(ctx, out) が呼ばれた時点ですべてのパスを RenderGraph に組み込んで実行する。
/// @note 追加順が RenderGraph 上の優先度になる (依存関係が同一の場合のタイブレーク)。
/// @note GPU 実体の所有権は呼び出し側に残る。Declare 系 API が記述と型付きハンドルを同時に受け取る。
/// @note Execute() の冒頭で登録簿へ流し、パスは PassResources から同じ ID (GraphResourceId) で引く。
/// @note 中身は部品に分けてある。資源と出力の表は GraphResourceTable、有効判定と申告の収集 (計画の省略・パスの上書き) は
/// @note PassSetupCollector、構成の鍵は GraphFingerprint、計画したバリアの記録は GraphBarrierSubmitter。
/// @note このクラスはパスの並びを持ち、部品を順に呼んで計画・実行をつなぐ。遮蔽の準備と GPU 計測の世代だけは自分で持つ。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/LambdaPass.hpp>
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/RHI/Diagnostics/GpuProfiler.hpp>
#include <Graphics/RHI/IGpuProfiler.hpp>
#include <Graphics/Frame/RenderGraph/GraphBarrierSubmitter.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceTable.hpp>
#include <Graphics/Frame/RenderGraph/PassSetupCollector.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraph.hpp>
#include <Graphics/Frame/Resources/TransientResources.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::renderer {

struct RenderViewInputs;
struct RenderPassOutputs;
class RenderPassCapture;

/// @brief GPU 計測の対象ビューを記録する依頼。RenderPipeline::Execute の組み立て側 (RenderSystem) だけが作る。
/// @note パスの文脈は IGpuProfiler を持たない。ビューの計測の開始と終了 (GpuProfRecordView / GpuProfEndRecordedView) は、この依頼が運ぶ profiler だけが行う。
struct GpuViewRecording {
    IGpuProfiler& profiler; ///< ビューの計測区間を開始・終了するデバイスの計測窓口。呼び出し元所有で、Execute の間だけ有効。
    const GpuProfilerViewMetadata& metadata; ///< 計測するビューの識別情報。計画の世代は Execute が上書きして記録する。
    const ResolvedRenderPlan& plan; ///< 最終解決済みの描画計画。計測の出自として世代を数える。
};

class RenderPipeline {
public:
    /// @note 前フレームの登録内容だけを破棄し、計画と一時資源の実体は維持する。
    /// @note Scene/Game View ごとに RenderPipeline を永続化しつつ、フレーム固有のパスが
    /// @note 前フレームの RenderViewInputs を参照し続けないよう毎フレーム登録し直す。
    FBZZ_GRAPHICS_API void BeginBuild();

    /// @brief 無効判定・カリング前の登録列を診断用に取得する。
    /// @note 実行順は LastReport で確認する。返した文字列は BeginBuild 後も有効。
    [[nodiscard]] std::vector<std::string> RegisteredPassNames() const
    {
        std::vector<std::string> names;
        names.reserve(m_passes.size());
        for (const auto& pass : m_passes) {
            names.emplace_back(pass->Name());
        }
        return names;
    }

    /// @brief 型付きパスを末尾に追加する。コンストラクタ引数を渡せる。
    /// @return 追加したパス。次の BeginBuild で破棄されるまで有効。
    template<typename T, typename... Args>
    T& AddPass(Args&&... args)
    {
        auto pass = std::make_unique<T>(std::forward<Args>(args)...);
        T& added = *pass;
        m_passes.push_back(std::move(pass));
        return added;
    }

    /// @brief ラムダ式のパスを末尾に追加する。使い手はテストの観測用のパスだけ (LambdaPass の注記)。
    /// @param[in] name パス名。
    /// @param[in] setup 申告を書く関数。型付きのパスの Setup と同じく、PassBuilder へ種別つきの ID で申告する。何も申告しないなら {}。
    /// @param[in] fn 本体。«引数なし» と «PassResources を受け取る» の両方を受け付ける。
    /// @param[in] allowCulling 出力へ寄与しないときに刈ってよいか。
    /// @note 本体の型でオーバーロードを分けないのは、std::function の変換制約で引数なしのラムダは PassFn、PassResources を取るラムダは
    /// @note RenderGraphExecuteFn へしか «変換できない» ため。契約は LambdaPass のコンストラクタ選択で決まる。
    template<typename Fn>
    void AddRawPass(std::string_view name, LambdaPass::SetupFn setup, Fn&& fn, bool allowCulling = true)
    {
        m_passes.push_back(std::make_unique<LambdaPass>(name, std::move(setup), std::forward<Fn>(fn), allowCulling));
    }

    /// @note 論理リソースを «申告» と «実体» を揃えて登録する (GraphResourceTable の注記)。
    /// @note 束縛は Execute() の冒頭でまとめて登録簿へ流す。実体を差し替えるパス (TAA の ping-pong) はその後で上書きすればよい。
    void DeclareTarget(GraphTargetId id, ResourceHandle<RenderTargetTag> handle, RenderGraphResourceDesc desc)
    {
        m_resourceTable.DeclareTarget(id, handle, desc);
    }
    void DeclareTexture(GraphTextureId id, ResourceHandle<TextureTag> handle, RenderGraphResourceDesc desc)
    {
        m_resourceTable.DeclareTexture(id, handle, desc);
    }

    /// @brief グラフが所有する一時の描画先を宣言する。実体は持たない。計画が決めた置き場所へ、グラフが作る。
    /// @param[in] id 資源の ID。パスは PassResources::Target(id) で実体を引く。
    /// @param[in] desc 形 (寸法・形式・色の数・深度)。kind と owned はこの関数が決める。
    /// @note 宣言しただけでは確保しない。実行されるパスが触る資源だけが、計画の結果として確保される (使わない効果のぶんは確保しない)。
    /// @note 実体を呼び出し側が持つ資源 (履歴・出力先) は DeclareTarget を使う。
    void DeclareTransientTarget(GraphTargetId id, RenderGraphResourceDesc desc) { m_resourceTable.DeclareTransientTarget(id, desc); }
    /// @brief グラフが所有する一時の Compute 用テクスチャ (UAV で書ける 2D) を宣言する。DeclareTransientTarget のテクスチャ版。
    void DeclareTransientTexture(GraphTextureId id, RenderGraphResourceDesc desc) { m_resourceTable.DeclareTransientTexture(id, desc); }

    /// @note 実体の所有権は呼び出し側に残る。stride は頂点幅 [byte]、raw / index Buffer では 0。
    void DeclareBuffer(GraphBufferId id, ResourceHandle<BufferTag> handle, RenderGraphResourceDesc desc)
    {
        m_resourceTable.DeclareBuffer(id, handle, desc);
    }
    /// @note StructuredBuffer も ResourceKind::Buffer とし、byteSize / stride で記述する。
    void DeclareStructuredBuffer(GraphStructuredBufferId id, ResourceHandle<StructuredBufferTag> handle, RenderGraphResourceDesc desc)
    {
        m_resourceTable.DeclareStructuredBuffer(id, handle, desc);
    }
    /// @note AS は transient 宣言でも alias しない。状態と build 同期は backend の契約。
    void DeclareAccelerationStructure(GraphAccelId id, ResourceHandle<AccelerationStructureTag> handle, RenderGraphResourceDesc desc)
    {
        m_resourceTable.DeclareAccelerationStructure(id, handle, desc);
    }

    /// @brief グラフの最終出力を設定する。出力へ寄与しないパスは刈られる。
    /// @param[in] outputs 最終出力の資源。種別は混ざってよい (描画先とバッファなど)。
    template<class... Tags>
    void SetOutputs(GraphResourceId<Tags>... outputs)
    {
        m_resourceTable.SetOutputNames({outputs.Name()...});
    }

    /// @brief 実行計画のあと、パスが走る前に呼ぶ関数を設定する。BeginBuild で消える。
    /// @note 計画後に実体が決まるもの (一時資源) を、パスの入力 (RenderViewInputs) へ配るために使う。
    void SetAfterPlanHook(std::function<void(RenderViewInputs&)> hook) { m_afterPlanHook = std::move(hook); }

    /// @brief このグラフが所有する一時資源。計画の結果の配置を実体にしたもの。
    [[nodiscard]] const TransientResources& Transients() const { return m_transients; }

    /// @brief エディターからのパス単位の上書きを設定する。BeginBuild では消えない (登録ではなく設定)。
    /// @note allowCulling は «false でだけ効く» (PassSetupCollector::SetOverrides の注記)。
    void SetPassOverrides(std::vector<RenderPassOverride> overrides) { m_setupCollector.SetOverrides(std::move(overrides)); }

    /// @note 実行順の決め方。次の Plan から効く。
    /// @note 指紋に含める。方針が変われば実行順が変わるので、Plan を作り直す必要がある。
    void SetSchedulePolicy(RenderGraphSchedulePolicy policy) { m_policy = policy; }

    /// @brief 描画キュー以外のキュー (非同期コンピュート) を使えるかを設定する。次の Plan から効き、指紋に含める。
    /// @param[in] available 設定 (GeometrySettings::asyncCompute) が有効で、描画器がコンピュートキューを持つ (GraphicsCapabilities::asyncComputeQueue) なら true。
    /// @note ビューを組む側が組み立てのたびに 1 回だけ決めて渡す。パスは UseQueue で望むだけで、使えるかを自分で調べない。
    /// @note パスの撮影 (RenderPassCapture) をするフレームは使わない。撮影はパスの直後に描画キューで写すので、別のキューで走るパスの結果をまだ読めない。
    void SetAsyncComputeQueue(bool available) { m_asyncComputeQueue = available; }

    /// @brief パスごとの GPU 計測の開始・終了のフックを設定する。BeginBuild で消える。
    FBZZ_GRAPHICS_API void SetGpuProfilerHooks(std::function<void(std::string_view)> begin,
                                               std::function<void(std::string_view)> end);

    /// @note 登録されたすべてのパスを RenderGraph に組み込んで実行する。
    /// @note IsEnabled が false のパスはスキップされる。
    /// @note GPU の出自は最終解決済み Plan と実際の Graph 計画世代を記録する。準備処理は計測範囲外。
    /// @param[in,out] ctx 当該ビューのパスの入力。組み立て (遮蔽の導出・資源の登録簿) のためこの関数だけ非 const で受ける。パスには const 相当で渡す。
    /// @param[in,out] out パスの出力の書き込み先。呼び出し側が実行後に読む。
    /// @param[in] capture パス出力の撮影先。撮影しないなら nullptr。
    /// @param[in] gpuView GPU 計測の対象ビューの依頼。計測しないなら nullptr。計測用のデバイス機能 (IGpuProfiler) は文脈ではなくここで受け取る。
    FBZZ_GRAPHICS_API bool Execute(RenderViewInputs& ctx, RenderPassOutputs& out, RenderPassCapture* capture = nullptr,
                                   const GpuViewRecording* gpuView = nullptr);

    const GpuProfilerViewMetadata& LastGpuProfilerView() const { return m_lastGpuProfilerView; }

    /// @brief パス間で受け渡す値のブラックボード。BeginBuild で空になり、Execute の間にパスが読み書きする。
    /// @note 計画時に決まる値は BeginBuild の後・Execute の前に書いておける。実行後も同じフレームの値を読める。
    [[nodiscard]] RenderBlackboard& Blackboard() { return m_graph.Blackboard(); }
    [[nodiscard]] const RenderBlackboard& Blackboard() const { return m_graph.Blackboard(); }

    const RenderGraphExecutionReport& LastReport() const { return m_graph.GetLastReport(); }

    /// @note 直近に Plan をやり直したときの構成テキスト (RenderGraph::DescribeLastPlan)。
    /// @note 毎フレームは作らない — トポロジが変わったフレームだけ更新する。
    /// @note 差分を取れば «絵は同じだが実行順が変わった» を捕まえられる。
    const std::string& LastPlanDescription() const { return m_lastPlanDescription; }

    /// @brief ビューを破棄するときに、保持している GPU リソースを ResourceManager へ返す。共有ヒープの申告も取り下げる。
    /// @param[in,out] resources 返却先。
    /// @note 実体が無くなるので、次の Execute は必ず計画から作り直す。
    FBZZ_GRAPHICS_API void ReleaseViewResources(ResourceManager& resources);

    /// @brief 解像度を変えるときに、画面の大きさで決まる一時資源 (実体と専用ヒープ) を返す。共有ヒープの申告は持ち続ける。
    /// @param[in,out] resources 返却先。
    /// @note 次の Execute が計画から作り直し、新しい必要量で申告を置き換える。必要量の最大が変わらなければ、共有ヒープは作り直されない。
    /// @note パイプライン自体 (計画の省略の記録・申告者の番号) は作り直さずに使い続ける。呼び出し側はパイプラインを捨てないこと。
    FBZZ_GRAPHICS_API void ReleaseForResize(ResourceManager& resources);

private:
    /// @brief 有効なパス・資源・出力・方針から、グラフの構成の鍵を求める。前フレームと一致すれば計画を使い回せる。
    /// @note 全体の鍵そのものは省略しない。資源の記述 (寸法など) と出力はパスの外から変わり、計画の省略の記録では捕まえられない。
    FBZZ_GRAPHICS_API uint64_t ComputeGraphFingerprint(const std::vector<size_t>& enabled, bool asyncComputeQueue) const;

    /// @brief 申告された資源・出力・有効なパスを、グラフの宣言へ書き直す。構成が変わったときだけ呼ぶ。
    FBZZ_GRAPHICS_API void BuildGraph(const std::vector<size_t>& enabled, bool asyncComputeQueue);

    /// @note 構成が変わったときだけグラフを作り直して Plan する。失敗したら有効パスをログに出して false。
    FBZZ_GRAPHICS_API bool PlanGraphIfChanged(const std::vector<size_t>& enabled, uint64_t fingerprint, bool topologyChanged,
                                              bool asyncComputeQueue, ResourceManager& resources);

    /// @brief GPU 遮蔽カリングを今フレームのビューで使えるかを決め、ctx.gpuOcclusionEnabled へ書く。パスの有効判定より前に呼ぶ。
    /// @note 遮蔽深度の描画先と、深度プリパス・Hi-Z の構築・遮蔽の判定・不透明描画のパスが揃っているときだけ使える。
    void ResolveGpuOcclusion(RenderViewInputs& ctx) const;

    /// @note 今フレームの実行順から、深度を作るパスを調べて遮蔽の準備 (PrepareViewOcclusion) まで行う。
    void PrepareOcclusionForPlan(RenderViewInputs& ctx, const std::vector<size_t>& enabled);

    /// @note このビューの GPU 計測を記録開始し、計測フックを設定する。受け付けられたら true (終了時に閉じる)。
    FBZZ_GRAPHICS_API bool BeginGpuProfilerView(const GpuViewRecording* gpuView, bool topologyChanged);

    /// @brief 計画した順に、パスを 1 つずつ記録する。各パスの直前に計画のバリアと描画先の束縛を出す。
    /// @return グラフの実行が成功したら true。
    bool RecordPasses(RenderViewInputs& ctx, RenderPassOutputs& out, const std::vector<size_t>& enabled);

    std::vector<std::unique_ptr<IRenderPass>> m_passes; ///< 登録順に保持したフレームの描画パス本体。ラムダ式のパスも LambdaPass として同じ列に並ぶ。
    GraphResourceTable m_resourceTable; ///< このフレームに申告された資源と最終出力。BeginBuild で空になる。
    PassSetupCollector m_setupCollector; ///< パスの有効判定と申告の収集。計画の省略の記録とパスの上書きはフレームをまたいで持つ。
    GraphBarrierSubmitter m_barrierSubmitter; ///< 計画のバリアを実体へ引いて記録する。
    TransientResources m_transients; ///< このグラフが所有する一時資源の実体とヒープ。計画が変わったときだけ作り直す。
    std::function<void(RenderViewInputs&)> m_afterPlanHook; ///< 計画のあと・パスの前に呼ぶ関数 (一時資源の実体を入力へ配る)。
    RenderGraphSchedulePolicy m_policy = RenderGraphSchedulePolicy::RegistrationOrder; ///< 複数の実行順が有効な場合に選択するグラフの方針。
    bool m_asyncComputeQueue = false; ///< 描画キュー以外のキュー (非同期コンピュート) を使える構成か。組み立てで決まる。
    RenderGraph m_graph; ///< 構成の変化時だけ再生成するグラフと実行順。
    std::string m_lastPlanDescription; ///< パス構成が変わった時点で生成するグラフの診断テキスト。

    /// @note 束縛毒用の 1x1 RT (RenderBindingGuard)。診断を立てたときだけ確保する。
    SizedRenderTarget m_bindingPoisonRT; ///< 診断有効時に各パス直前へ束縛する 1×1 ターゲット。
    std::function<void(std::string_view)> m_gpuBegin; ///< グラフのパス開始時に GPU 計測を始めるフック。
    std::function<void(std::string_view)> m_gpuEnd; ///< グラフのパス終了時に GPU 計測を閉じるフック。

    /// @note 計画のキャッシュ: 有効パスの添字列と構成の鍵が変わらなければ、毎フレームの Plan() を省き前フレームの実行順を使う。
    std::vector<size_t> m_lastEnabledPassIndices; ///< 前回の実行計画を作った時点の m_passes 内の有効パス添字。
    /// @note 添字列だけでは Setup() の申告内容の変化 (設定トグル等) を検出できないので、鍵も比べる。
    uint64_t m_lastGraphFingerprint = 0; ///< 前回の実行計画を作った資源とパス宣言のハッシュ。
    bool m_planValid = false; ///< 前回の実行計画を後続フレームで再利用できるかどうか。
    uint64_t m_gpuProfilePlanGeneration = 0; ///< GPU 計測で別の描画構成を区別する計画世代。
    ResolvedRenderPlan m_gpuProfileRenderPlan; ///< GPU 計測の世代番号を決めた解決済みのビュー構成。
    bool m_gpuProfileRenderPlanValid = false; ///< GPU 計測用の比較元となるビュー構成を保持しているかどうか。
    GpuProfilerViewMetadata m_lastGpuProfilerView; ///< 直近の実行で GPU プロファイラーに記録したビュー情報。
};

} // namespace fbzz::renderer
