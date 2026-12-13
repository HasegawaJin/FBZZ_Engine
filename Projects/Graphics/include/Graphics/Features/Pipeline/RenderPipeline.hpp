/// @file    RenderPipeline.hpp
/// @brief   IRenderPass の登録と renderer::RenderGraph への変換を担う実行パイプライン。
/// @author  Hasegawa Jin
/// @date    2026-06-18

/// @note AddPass<T>() で型付きパスを、AddRawPass() でラムダ式パスをフレームごとに登録し、
/// @note Execute(ctx, out) が呼ばれた時点ですべてのパスを RenderGraph に組み込んで実行する。
/// @note 追加順が RenderGraph 上の優先度になる (依存関係が同一の場合のタイブレーク)。

/// @note GPU 実体の所有権は呼び出し側に残る。Declare 系 API が記述と型付きハンドルを同時に受け取る。
/// @note Execute() の冒頭で登録簿へ流し、パスは PassResources から同じ ID (GraphResourceId) で引く。
#pragma once
#include <Graphics/Api.hpp>
#include <Core/Util/Fnv1a.hpp>
#include "Graphics/Frame/Passes/IRenderPass.hpp"
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/RHI/Diagnostics/GpuProfiler.hpp>
#include <Graphics/RHI/IGpuProfiler.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraph.hpp>
#include <Graphics/Frame/Resources/TransientResources.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::renderer {

struct RenderViewInputs;

struct RenderPassOutputs;
class RenderPassCapture;

/// @note ラムダ式で書かれたパスを IRenderPass 契約へ載せるアダプタ。使い手はテストの観測用のパスと、移行待ちの RayTracing だけ。
/// @note 描画パスはラムダで登録しない (AgentLint の raw-pass-registration が止める)。ラムダ登録だと申告が登録側に残って本体から離れ、
/// @note 実際に Terrain / DeferredLighting で «読んでいるのに申告していない» が起きたため。申告は本体の隣 (RenderPassWith の Setup) へ置く。
/// @note 名前や読み書きの先が実行時に決まるパスも、引数を持つ型付きのパスで書ける (CustomPostProcessPass・SelectionOutlinePass)。
class LambdaPass final : public IRenderPass {
public:
    /// @note 申告した資源から実体を引く本体。
    using PassFn = std::function<void(PassResources&)>;
    /// @note 申告を書く関数。型付きのパスの Setup と同じ PassBuilder を受けるので、資源は種別つきの ID で申告する。空なら何も申告しない。
    using SetupFn = std::function<void(PassBuilder&)>;

    LambdaPass(std::string_view name,
               SetupFn setup,
               PassFn fn,
               bool allowCulling)
        : m_name(name), m_setup(std::move(setup)),
          m_fn(std::move(fn)), m_allowCulling(allowCulling) {}

    /// @note «引数なし» の本体 (テストの観測用のパスなど、資源を引かないもの)。
    LambdaPass(std::string_view name,
               SetupFn setup,
               renderer::RenderGraphExecuteFn fn,
               bool allowCulling)
        : LambdaPass(name, std::move(setup),
                     PassFn{ [fn = std::move(fn)](PassResources&) { fn(); } }, allowCulling) {}

    std::string_view Name() const override { return m_name; }

    void Setup(PassBuilder& builder, const RenderViewInputs&) const override
    {
        if (m_setup) {
            m_setup(builder);
        }
    }

    bool IsEnabled(const RenderViewInputs&) const override { return static_cast<bool>(m_fn); }
    bool AllowCulling() const override { return m_allowCulling; }

    void Execute(PassResources& resources, const RenderViewInputs&, RenderPassOutputs&) override { m_fn(resources); }

private:
    std::string                                        m_name; ///< グラフ登録とパス上書きに使う名前の所有文字列。
    SetupFn                                            m_setup; ///< 外部から登録されたパスの申告を書く関数。空なら何も申告しない。
    PassFn                                             m_fn; ///< パス実行時に呼び出す処理本体。
    bool                                               m_allowCulling = true; ///< 出力から到達しない場合にパスを省略できるかどうか。
};

/// @brief GPU 計測の対象ビューを記録する依頼。RenderPipeline::Execute の組み立て側 (RenderSystem) だけが作る。
/// @note パスの文脈は IGpuProfiler を持たない。ビューの計測の開始と終了 (GpuProfRecordView / GpuProfEndRecordedView) は、この依頼が運ぶ profiler だけが行う。
struct GpuViewRecording {
    IGpuProfiler& profiler; ///< ビューの計測区間を開始・終了するデバイスの計測窓口。呼び出し元所有で、Execute の間だけ有効。
    const GpuProfilerViewMetadata& metadata; ///< 計測するビューの識別情報。計画の世代は Execute が上書きして記録する。
    const ResolvedRenderPlan& plan; ///< 最終解決済みの描画計画。計測の出自として世代を数える。
};

class RenderPipeline {
public:
    /// @note Plan キャッシュの鍵を組み立てる FNV-1a 累積器。

    /// @note 混ぜ忘れた項目は «変わっても同じ鍵» になり、古い実行順を使い回す。
    /// @note 実際に colorCount / withDepth が抜けていた。項目を足したら
    /// @note RenderPipelineTests に «その項目だけ変えた 2 つが異なる» を足すこと。
    /// @note 確保を伴わない。毎フレーム全パスぶん回るため。
    class GraphFingerprint {
    public:
        /// @param[in] desc 寸法・形式だけでなく実体の «形» を決める項目もすべて混ぜる。
        FBZZ_GRAPHICS_API void MixResource(std::string_view name, const renderer::RenderGraphResourceDesc& desc);
        FBZZ_GRAPHICS_API void MixOutput(std::string_view name);
        FBZZ_GRAPHICS_API void MixPass(std::string_view name, bool allowCulling,
                     const std::vector<renderer::RenderResourceAccess>& accesses,
                     renderer::GraphQueue queue = renderer::GraphQueue::GRAPHICS);
        /// @brief 1 つのパスの申告 (名前・カリング可否・accesses・望むキュー) だけを畳んだ値を返す。累積器の途中の値には依存しない。
        /// @note 計画の省略で «前フレームと同じ申告» のパスは、この値を覚えておき MixPassHash で混ぜるだけにする (文字列を毎フレーム混ぜ直さない)。
        [[nodiscard]] FBZZ_GRAPHICS_API static uint64_t HashPass(std::string_view name, bool allowCulling,
                     const std::vector<renderer::RenderResourceAccess>& accesses,
                     renderer::GraphQueue queue = renderer::GraphQueue::GRAPHICS);
        /// @brief HashPass で求めた値を、パスの並びの 1 要素として混ぜる。MixPass(...) は HashPass と MixPassHash を続けて呼ぶのと同じ。
        FBZZ_GRAPHICS_API void MixPassHash(uint64_t passHash);

        [[nodiscard]] uint64_t Value() const { return m_value; }

    private:
        FBZZ_GRAPHICS_API void MixBytes(const void* data, size_t size);
        /// @note 末尾に区切りを足す。"ab"+"c" と "a"+"bc" を別の鍵にするため。
        FBZZ_GRAPHICS_API void MixString(std::string_view text);

        uint64_t m_value = ::fbzz::util::FNV1A_64_OFFSET_BASIS; ///< 資源・出力・パス宣言を混ぜた FNV-1a の累積値。
    };

    /// @note 上書きを «このフレームの確定した申告» へ畳み込む。

    /// @param[in,out] allowCulling 入出力。false 方向にしか変わらない。
    /// @note extraReads のうち既に申告済みの名前は足さない (重複した辺は無意味)。
    /// @note ctx を要らないので単体で試せる。判定の本体はここに閉じる。
    FBZZ_GRAPHICS_API static void ApplyOverride(const renderer::RenderPassOverride& over,
                              std::vector<renderer::RenderResourceAccess>& accesses,
                              bool& allowCulling);

    /// @note 前フレームの登録内容だけを破棄し、Plan とトランジェント RT のキャッシュは維持する。
    /// @note Scene/Game View ごとに RenderPipeline を永続化しつつ、フレーム固有のラムダが
    /// @note 前フレームの RenderViewInputs を参照し続けないよう毎フレーム登録し直す。
    FBZZ_GRAPHICS_API void BeginBuild();

    /// @brief 無効判定・カリング前の登録列を診断用に取得する。
    /// @note 実行順は LastReport で確認する。返した文字列は BeginBuild 後も有効。
    [[nodiscard]] std::vector<std::string> RegisteredPassNames() const
    {
        std::vector<std::string> names;
        names.reserve(m_entries.size());
        for (const auto& entry : m_entries) {
            names.emplace_back(entry->Name());
        }
        return names;
    }

    /// @note 型付きパスを末尾に追加する。コンストラクタ引数を渡せる。
    template<typename T, typename... Args>
    void AddPass(Args&&... args)
    {
        m_entries.push_back(std::make_unique<T>(std::forward<Args>(args)...));
    }

    /// @brief ラムダ式のパスを末尾に追加する。使い手はテストの観測用のパスと、移行待ちの RayTracing だけ (LambdaPass の注記)。
    /// @param[in] name パス名。
    /// @param[in] setup 申告を書く関数。型付きのパスの Setup と同じく、PassBuilder へ種別つきの ID で申告する。何も申告しないなら {}。
    /// @param[in] fn 本体。«引数なし» と «PassResources を受け取る» の両方を受け付ける。
    /// @param[in] allowCulling 出力へ寄与しないときに刈ってよいか。
    /// @note 本体の型でオーバーロードを分けないのは、std::function の変換制約で引数なしのラムダは PassFn、PassResources を取るラムダは
    /// @note RenderGraphExecuteFn へしか «変換できない» ため。契約は LambdaPass のコンストラクタ選択で決まる。
    template<typename Fn>
    void AddRawPass(std::string_view name,
                    LambdaPass::SetupFn setup,
                    Fn&& fn,
                    bool allowCulling = true)
    {
        m_entries.push_back(std::make_unique<LambdaPass>(name, std::move(setup), std::forward<Fn>(fn), allowCulling));
    }

    /// @note 論理リソースを «申告» と «実体» を揃えて登録する。
    /// @note 以前は DeclareResource (依存解析用の申告) と RenderResourceRegistry::BindTarget
    /// @note (実体の登録) が別々に維持され、片方だけ書いても Plan は通るため «申告したのに
    /// @note 実体が無い» が静かに成立した。同じ引数列に並べ片方だけ書けなくする。
    /// @note 束縛は Execute() の冒頭でまとめて登録簿へ流す。実体を差し替えるパス
    /// @note (TAA の ping-pong) はその後で上書きすればよい。
    FBZZ_GRAPHICS_API void DeclareTarget(renderer::GraphTargetId id,
                       renderer::ResourceHandle<renderer::RenderTargetTag> handle,
                       renderer::RenderGraphResourceDesc desc);
    FBZZ_GRAPHICS_API void DeclareTexture(renderer::GraphTextureId id,
                        renderer::ResourceHandle<renderer::TextureTag> handle,
                        renderer::RenderGraphResourceDesc desc);

    /// @brief グラフが所有する一時の描画先を宣言する。実体は持たない。計画が決めた置き場所へ、グラフが作る。
    /// @param[in] id 資源の ID。パスは PassResources::Target(id) で実体を引く。
    /// @param[in] desc 形 (寸法・形式・色の数・深度)。kind と owned はこの関数が決める。
    /// @note 宣言しただけでは確保しない。実行されるパスが触る資源だけが、計画の結果として確保される (使わない効果のぶんは確保しない)。
    /// @note 実体を呼び出し側が持つ資源 (履歴・出力先) は DeclareTarget を使う。
    FBZZ_GRAPHICS_API void DeclareTransientTarget(renderer::GraphTargetId id, renderer::RenderGraphResourceDesc desc);
    /// @brief グラフが所有する一時の Compute 用テクスチャ (UAV で書ける 2D) を宣言する。DeclareTransientTarget のテクスチャ版。
    FBZZ_GRAPHICS_API void DeclareTransientTexture(renderer::GraphTextureId id, renderer::RenderGraphResourceDesc desc);

    /// @brief 実行計画のあと、パスが走る前に呼ぶ関数を設定する。BeginBuild で消える。
    /// @note 計画後に実体が決まるもの (一時資源) を、パスの入力 (RenderViewInputs) へ配るために使う。
    void SetAfterPlanHook(std::function<void(RenderViewInputs&)> hook) { m_afterPlanHook = std::move(hook); }

    /// @brief このグラフが所有する一時資源。計画の結果の配置を実体にしたもの。
    [[nodiscard]] const renderer::TransientResources& Transients() const { return m_transients; }

    /// @note 実体の所有権は呼び出し側に残る。stride は頂点幅 [byte]、raw / index Buffer では 0。
    FBZZ_GRAPHICS_API void DeclareBuffer(renderer::GraphBufferId id,
                       renderer::ResourceHandle<renderer::BufferTag> handle,
                       renderer::RenderGraphResourceDesc desc);
    /// @note StructuredBuffer も ResourceKind::Buffer とし、byteSize / stride で記述する。
    FBZZ_GRAPHICS_API void DeclareStructuredBuffer(renderer::GraphStructuredBufferId id,
                                 renderer::ResourceHandle<renderer::StructuredBufferTag> handle,
                                 renderer::RenderGraphResourceDesc desc);
    /// @note AS は transient 宣言でも alias しない。状態と build 同期は backend の契約。
    FBZZ_GRAPHICS_API void DeclareAccelerationStructure(renderer::GraphAccelId id,
                                      renderer::ResourceHandle<renderer::AccelerationStructureTag> handle,
                                      renderer::RenderGraphResourceDesc desc);

    /// @brief グラフの最終出力を設定する。出力へ寄与しないパスは刈られる。
    /// @param[in] outputs 最終出力の資源。種別は混ざってよい (描画先とバッファなど)。
    template<class... Tags>
    void SetOutputs(renderer::GraphResourceId<Tags>... outputs)
    {
        SetOutputNames({outputs.Name()...});
    }

    /// @note エディターからのパス単位の上書き。BeginBuild では消えない (登録ではなく設定)。

    /// @note allowCulling は «false でだけ効く»。パス自身が false を返しているものを
    /// @note true にはできない。SkinningCompute のように «刈られては困る» と自分で言っている
    /// @note パスを、UI の既定値が黙って刈れるようにしてしまうため。
    FBZZ_GRAPHICS_API void SetPassOverrides(std::vector<renderer::RenderPassOverride> overrides);

    /// @note 実行順の決め方。次の Plan から効く。
    /// @note 指紋に含める。方針が変われば実行順が変わるので、Plan を作り直す必要がある。
    void SetSchedulePolicy(renderer::RenderGraphSchedulePolicy policy) { m_policy = policy; }

    /// @brief 描画キュー以外のキュー (非同期コンピュート) を使えるかを設定する。次の Plan から効き、指紋に含める。
    /// @param[in] available 設定 (GeometrySettings::asyncCompute) が有効で、描画器がコンピュートキューを持つ (GraphicsCapabilities::asyncComputeQueue) なら true。
    /// @note ビューを組む側が組み立てのたびに 1 回だけ決めて渡す。パスは UseQueue で望むだけで、使えるかを自分で調べない。
    /// @note パスの撮影 (RenderPassCapture) をするフレームは使わない。撮影はパスの直後に描画キューで写すので、別のキューで走るパスの結果をまだ読めない。
    void SetAsyncComputeQueue(bool available) { m_asyncComputeQueue = available; }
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

    const renderer::RenderGraphExecutionReport& LastReport() const { return m_graph.GetLastReport(); }

    /// @note 直近に Plan をやり直したときの構成テキスト (RenderGraph::DescribeLastPlan)。
    /// @note 毎フレームは作らない — トポロジが変わったフレームだけ更新する。
    /// @note 差分を取れば «絵は同じだが実行順が変わった» を捕まえられる。
    const std::string& LastPlanDescription() const { return m_lastPlanDescription; }

    /// @brief ビューを破棄するときに、保持している GPU リソースを ResourceManager へ返す。共有ヒープの申告も取り下げる。
    /// @param[in,out] resources 返却先。
    /// @note 実体が無くなるので、次の Execute は必ず計画から作り直す。
    FBZZ_GRAPHICS_API void ReleaseViewResources(renderer::ResourceManager& resources);

    /// @brief 解像度を変えるときに、画面の大きさで決まる一時資源 (実体と専用ヒープ) を返す。共有ヒープの申告は持ち続ける。
    /// @param[in,out] resources 返却先。
    /// @note 次の Execute が計画から作り直し、新しい必要量で申告を置き換える。必要量の最大が変わらなければ、共有ヒープは作り直されない。
    /// @note パイプライン自体 (計画の省略の記録・申告者の番号) は作り直さずに使い続ける。呼び出し側はパイプラインを捨てないこと。
    FBZZ_GRAPHICS_API void ReleaseForResize(renderer::ResourceManager& resources);

private:
    /// @note 契約は 1 つ。ラムダ式パスも LambdaPass として同じ列に並ぶ。
    using Entry = std::unique_ptr<IRenderPass>;

    /// @brief 最終出力の名前を設定する。SetOutputs が ID から名前を取り出して呼ぶ。
    FBZZ_GRAPHICS_API void SetOutputNames(std::initializer_list<std::string_view> outputs);

    /// @note 宣言された実体を登録簿へ流す。パス本体が名前から引けるのはここを通ったものだけ。
    FBZZ_GRAPHICS_API void BindDeclaredResources(RenderViewInputs& ctx) const;

    /// @note このフレームに載せるパスの添字列を確定し、同時に Setup を引き直す。
    /// @note HasPlanSnapshot のパスは、Plan・並び・上書きが前フレームと同じなら IsEnabled / Setup を呼ばず前回の結果を使う。
    FBZZ_GRAPHICS_API std::vector<size_t> CollectEnabledSetups(RenderViewInputs& ctx);

    /// @note 申告 (リソース記述 / 出力 / パス名 / accesses / allowCulling / 望むキュー) と、別のキューを使えるかの FNV-1a 指紋。
    /// @note 前フレームと一致すれば Plan の結果をそのまま使い回せる。
    FBZZ_GRAPHICS_API uint64_t ComputeGraphFingerprint(const std::vector<size_t>& enabled, bool asyncComputeQueue) const;

    FBZZ_GRAPHICS_API void BuildGraph(const std::vector<size_t>& enabled, bool asyncComputeQueue);

    /// @note 構成が変わったときだけグラフを作り直して Plan する。失敗したら有効パスをログに出して false。
    FBZZ_GRAPHICS_API bool PlanGraphIfChanged(const std::vector<size_t>& enabled, uint64_t fingerprint, bool topologyChanged,
                                              bool asyncComputeQueue, renderer::ResourceManager& resources);

    /// @note 今フレームの実行順から、深度を作るパスを調べて遮蔽の準備 (PrepareViewOcclusion) まで行う。
    FBZZ_GRAPHICS_API void PrepareOcclusionForPlan(RenderViewInputs& ctx, const std::vector<size_t>& enabled);

    /// @note このビューの GPU 計測を記録開始し、計測フックを設定する。受け付けられたら true (終了時に閉じる)。
    FBZZ_GRAPHICS_API bool BeginGpuProfilerView(const GpuViewRecording* gpuView, bool topologyChanged);

    FBZZ_GRAPHICS_API const renderer::RenderPassOverride* FindOverride(std::string_view name) const;

    /// @brief 計画のバリアの並びを、今フレームの実体のハンドルへ引いて描画器へ渡す。パスの直前と、グラフの最後に呼ぶ。
    /// @param[in] planned 計画のバリア (RenderGraphExecutionReport の passBarriers の 1 つか exitBarriers)。
    /// @param[in] registry 論理名 → 今フレームの実体の登録簿。履歴の入れ替えなどで実体はフレームごとに変わるので毎回引く。
    /// @param[in,out] commands 記録先。
    /// @param[in] resources ハンドルの解決元。
    /// @note 実体の無い資源 (この構成で束縛されなかったもの) のバリアは飛ばす。
    void SubmitPlannedBarriers(std::span<const renderer::RenderGraphBarrier> planned, const renderer::RenderResourceRegistry& registry,
                               renderer::IRenderContext& commands, renderer::ResourceManager& resources);

    /// @brief 計画の省略 (HasPlanSnapshot が true のパス) のために、前フレームの «入力と結果» を位置ごとに覚えておく表。
    /// @note 省略してよい根拠: pass オブジェクトは毎フレーム作り直され状態を持たない。IsEnabled と Setup は Plan の部品だけから決まる。
    /// @note よって «同じ型・同じ名前・Plan のバイト列が同じ・パイプライン側の条件が同じ» なら、前フレームの結果と必ず同じになる。
    /// @note パイプライン側の条件とは、パス上書き (FindOverride)。Plan の外から結果へ効くので一緒に比べる。GPU 遮蔽を使う見込み (gpuOcclusionEnabled) は、読むパスが RenderGpuOcclusionPlan を Plan に書くので、バイト列の比較に含まれる。
    /// @note 部品の中のポインターは値 (アドレス) だけを比べる。指す先の中身が変わる部品は、Plan に入れず Inputs に置く契約。
    struct PlanCache {
        bool                                 valid = false; ///< 下の入力が有効な記録か。HasPlanSnapshot が false のパスの位置では常に false。
        const std::type_info*                passType = nullptr; ///< 記録したときのパスの動的な型。並びが変わって別の型が来たら使わない。
        std::string                          passName; ///< 記録したときのパス名 (同じ型で名前が動的な LambdaPass 等との取り違えを防ぐ)。
        std::vector<std::byte>               snapshot; ///< 記録したときの Plan のバイト列 (WritePlanSnapshot の出力)。
        std::optional<renderer::RenderPassOverride> over; ///< 記録したときに適用された上書きの写し。無ければ上書き無し。
        bool                                 enabled = false; ///< 前回の結果: パスがこのビューのグラフに載ったか (IsEnabled と上書きの結果)。
        uint64_t                             passHash = 0; ///< enabled のとき、確定した申告の GraphFingerprint::HashPass の値。
    };

    /// @note Setup が返した申告に上書きを適用した «このフレームの確定値»。グラフへ渡すラムダが
    /// @note 参照で掴むので、Execute の間ずっと生きている場所へ置く。添字は m_entries と揃える。
    struct PassSetup {
        std::vector<renderer::RenderResourceAccess> accesses; ///< Setup の宣言とビュー上書きを反映した読み書き一覧。
        std::string                                        autoTarget; ///< 実行前に自動束縛する論理ターゲット名。空なら自動束縛しない。
        bool                                               allowCulling = true; ///< このフレームの上書きまで反映したカリング可否。
        renderer::GraphQueue                               queue = renderer::GraphQueue::GRAPHICS; ///< Setup が望んだキュー (PassBuilder::UseQueue)。
        bool                                               setupPending = false; ///< 今回の CollectEnabledSetups で Setup を呼ぶ必要があるか (省略できたパスは false)。
        PlanCache                                          cache; ///< 計画の省略に使う前フレームの記録。
    };
    std::vector<PassSetup> m_setups; ///< m_entries と同じ添字で保持する、そのフレームの確定済み申告。

    /// @brief 位置 index のパスが今フレームに載るかを決める。省略できれば前回の結果を返し、できなければ IsEnabled と上書きから求める。
    /// @return 載るなら true。載る場合、Setup が必要かは m_setups[index].setupPending に書く。
    bool ResolvePassEnabled(RenderViewInputs& ctx, size_t index);

    /// @brief Plan のバイト列を m_snapshotScratch へ書き、必要な大きさを返す。足りなければ広げて書き直す。
    size_t WritePlanBytes(const RenderViewInputs& ctx, const IRenderPass& pass);

    /// @brief 今の入力が PlanCache の記録と完全に同じか。同じなら前回の結果を使ってよい。
    [[nodiscard]] bool IsPlanCacheHit(const PlanCache& cache, const IRenderPass& pass, const renderer::RenderPassOverride* over,
                                      size_t snapshotSize) const;

    /// @brief 位置 index の Setup を呼び、上書きを反映して確定値にする。HasPlanSnapshot のパスは申告の指紋も記録する。
    void RunPassSetup(RenderViewInputs& ctx, size_t index);

    /// @note 一時資源の実体は m_transients が持つ。計画の置き場所 (RenderGraphPlanner の lifetimes) に従ってヒープへ置き、
    /// @note 寿命の重ならない資源どうしが同じ領域を使い回す。計画が変わったときだけ作り直し、毎フレームの確保は無い。
    /// @note 確保する資源は «実行されるパスが触るもの» だけで、領域の共有は計画が決める。

    /// @note 1 つの論理リソースについて «申告» と «実体» を同じ行に持つ。
    /// @note 各ハンドルのうち宣言した型だけが有効になる。StructuredBuffer は Buffer 種別。
    struct ResourceEntry {
        std::string                                         name; ///< パスが資源の読み書きを宣言する際の論理名。
        renderer::RenderGraphResourceDesc                 desc; ///< グラフへ渡す資源の形式、寸法、所有・寿命の属性。
        renderer::ResourceHandle<renderer::RenderTargetTag> target; ///< RenderTarget 宣言が参照する非所有ハンドル。
        renderer::ResourceHandle<renderer::TextureTag>      texture; ///< Texture 宣言が参照する非所有ハンドル。
        renderer::ResourceHandle<renderer::BufferTag> buffer; ///< Buffer 宣言が参照する非所有ハンドル。
        renderer::ResourceHandle<renderer::StructuredBufferTag> structuredBuffer; ///< 構造化 Buffer 宣言が参照する非所有ハンドル。
        renderer::ResourceHandle<renderer::AccelerationStructureTag> accelerationStructure; ///< レイ用加速構造の宣言が参照する非所有ハンドル。
    };

    std::vector<Entry> m_entries; ///< 登録順に保持したフレームの描画パス本体。
    std::vector<ResourceEntry> m_resources; ///< 論理資源ごとの宣言と実体の参照を保持する登録列。
    renderer::TransientResources m_transients; ///< このグラフが所有する一時資源の実体とヒープ。計画が変わったときだけ作り直す。
    std::function<void(RenderViewInputs&)> m_afterPlanHook; ///< 計画のあと・パスの前に呼ぶ関数 (一時資源の実体を入力へ配る)。
    std::vector<std::string> m_outputs; ///< 依存解決時にグラフの最終出力として残す論理資源名。
    std::vector<renderer::RenderPassOverride> m_overrides; ///< フレームをまたいで適用するパス単位の上書き設定。
    renderer::RenderGraphSchedulePolicy m_policy = renderer::RenderGraphSchedulePolicy::RegistrationOrder; ///< 複数の実行順が有効な場合に選択するグラフの方針。
    bool m_asyncComputeQueue = false; ///< 描画キュー以外のキュー (非同期コンピュート) を使える構成か。組み立てで決まる。
    renderer::RenderGraph m_graph; ///< 構成の変化時だけ再生成するグラフと実行順。
    std::string m_lastPlanDescription; ///< パス構成が変わった時点で生成するグラフの診断テキスト。

    /// @note 束縛毒用の 1x1 RT (RenderBindingGuard)。診断を立てたときだけ確保する。
    renderer::SizedRenderTarget m_bindingPoisonRT; ///< 診断有効時に各パス直前へ束縛する 1×1 ターゲット。
    std::function<void(std::string_view)> m_gpuBegin; ///< グラフのパス開始時に GPU 計測を始めるフック。
    std::function<void(std::string_view)> m_gpuEnd; ///< グラフのパス終了時に GPU 計測を閉じるフック。

    /// @note Plan キャッシュ: 有効パスのインデックス列と依存宣言の指紋が変わらなければ
    /// @note 毎フレームの Plan() をスキップし、前フレームの実行順を注入する。
    std::vector<size_t> m_lastEnabledEntryIndices; ///< 前回の実行計画を作った時点の m_entries 内の有効パス添字。
    /// @note リソース記述 + outputs + パス名 + accesses + allowCulling の FNV-1a ハッシュ。
    /// @note index 列だけでは Setup() の申告内容の変化 (設定トグル等) を検出できない。
    uint64_t m_lastGraphFingerprint = 0; ///< 前回の実行計画を作った資源とパス宣言のハッシュ。
    bool m_planValid = false; ///< 前回の実行計画を後続フレームで再利用できるかどうか。
    std::vector<std::byte> m_snapshotScratch; ///< Plan のバイト列の書き込み先。パスごとに使い回し、容量を残して確保を避ける。
    std::vector<renderer::GraphBarrierCommand> m_barrierCommands; ///< SubmitPlannedBarriers が実体へ引いたバリアの並び。容量を残して毎フレームの確保を避ける。
    uint64_t m_gpuProfilePlanGeneration = 0; ///< GPU 計測で別の描画構成を区別する計画世代。
    ResolvedRenderPlan m_gpuProfileRenderPlan; ///< GPU 計測の世代番号を決めた解決済みのビュー構成。
    bool m_gpuProfileRenderPlanValid = false; ///< GPU 計測用の比較元となるビュー構成を保持しているかどうか。
    GpuProfilerViewMetadata m_lastGpuProfilerView; ///< 直近の実行で GPU プロファイラーに記録したビュー情報。
};

} // namespace fbzz::renderer
