/// @file    RenderDebugOverlay.hpp
/// @brief   パスごとの RT サムネイルと CPU タイミングを表示する ImGui デバッグオーバーレイ。
/// @author  Hasegawa Jin
/// @date    2026-05-28
/// @note RenderSettings::graph.passViewerEnabled が true のとき RenderSystem の末尾から呼ばれる。
/// @note ImGui フレーム内 (ImGui::NewFrame() と ImGui::Render() の間) での呼び出しが前提。
#pragma once
#include <Graphics/Api.hpp>

#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include "GpuProfiler.hpp"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {

class IImGuiRenderer;
class ResourceManager;

/// @note パスごとの RT を ImGui ウィンドウにサムネイルタイルで表示するデバッグユーティリティ。
/// @note スタティックユーティリティとして使い、所有権は持たない。
class RenderDebugOverlay {
public:
    /// @note 表示するレンダーターゲットとタイミングのスナップショット。
    /// @note RenderSystem が各パス終了後にハンドルを詰めて Draw() に渡す。
    /// @note 無効なハンドルは自動でスキップされるため、パイプライン種別 (Forward/Deferred)
    /// @note に関わらず同じ構造体を使いまわせる。
    /// @note 1 フレームあたりのレンダリング統計。RenderSystem が集計し Snapshot に詰める。
    struct RenderStats {
        /// @note カリング前の描画候補オブジェクト数
        int totalObjects    = 0;
        /// @note フラスタム除外数。GPU で判定した候補 (gpuVisibilityEstimatedObjects) は CPU で同じ規則で見積もった値を含む。
        int frustumCulled   = 0;
        /// @note CPU のオクルージョン除外数。GPU の判定結果は含まない。
        int occlusionCulled = 0;
        /// @note 描画距離 (Max Draw Distance / Layer Cull Distances) で除外した数
        int distanceCulled    = 0;
        /// @note 画面上で小さすぎるとして除外した数
        int smallObjectCulled = 0;
        /// @note GPU で可視判定し、結果を CPU へ読み戻していない候補数。
        int gpuVisibilityUnknownObjects = 0;
        /// @note GPU で可視判定し、統計のために CPU で同じ規則で見積もった候補数。0 より大きければ、除外数に見積もりが含まれる。
        int gpuVisibilityEstimatedObjects = 0;
        /// @note GPU 未確定候補を除いた可視数。gpuVisibilityUnknownObjects > 0 なら全体の下限。
        [[nodiscard]] constexpr int64_t KnownVisibleObjects() const noexcept
        {
            const int64_t count=static_cast<int64_t>(totalObjects)-frustumCulled-occlusionCulled
                -distanceCulled-smallObjectCulled-gpuVisibilityUnknownObjects;
            return count>0 ? count : 0;
        }
        /// @note カメラ視点で実際に発行した DrawCall 数 (不透明・半透明合計)
        int drawCalls       = 0;
        /// @note 描画した総頂点数
        int vertexCount     = 0;
        /// @note 描画した総三角形数 (indexCount / 3)。個数を GPU が決める間接描画は、CPU で個数を見積もったときだけ含む。
        int triangleCount   = 0;
        /// @note 個数を GPU が決める間接描画のうち、三角形数・頂点数へ足さなかった描画の数。0 より大きければ、triangleCount と vertexCount は下限。
        int gpuDeterminedDrawCalls = 0;
        /// @note SkinningComputePass の処理頂点数
        uint64_t skinningVertexCount = 0;
        /// @note SkinningComputePass の Dispatch 数
        uint32_t skinningDispatchCount = 0;
        uint64_t skinningPaletteUploadBytes = 0;  ///< ボーンパレットを GPU へ転送したバイト数。
        uint32_t skinningPaletteUploads = 0;  ///< ボーンパレットの転送回数。
        uint64_t skinningDemandMode = 0;  ///< スキニング要求の判定モード。
        uint64_t skinningDemandCandidates = 0;  ///< スキニング要求の候補数。
        uint64_t skinningDemandRequired = 0;  ///< スキニングが必要と判定した数。
        uint64_t skinningDemandPrepared = 0;  ///< スキニングを事前に準備した数。
        uint64_t skinningDemandSubmitted = 0;  ///< スキニングを提出した数。
        uint64_t skinningDemandSkipped = 0;  ///< スキニングを省略した数。
        /// @note シャドウマップは同じジオメトリを光源視点で再描画する別パスのため、
        /// @note       カメラ統計に混ぜず内訳として分けて表示する。
        int shadowDrawCalls     = 0;
        int shadowTriangleCount = 0;  ///< シャドウパスで描いた三角形数。
        uint32_t staticShadowUpdateMask = 0;  ///< 静的シャドウを更新したタイルのビットマスク。
        uint32_t staticShadowReadyMask = 0;  ///< 静的シャドウが使用可能なタイルのビットマスク。
        /// @note 束ねて発行した Instanced Draw の回数と、それで減ったドロー数。
        /// @see Docs/design/gpu-instancing.md
        int instancedBatches    = 0;
        int instancedDrawsSaved = 0;  ///< インスタンシングで減ったドロー数。
        bool frustumCullingEnabled = false;  ///< 視錐台カリングが有効か。
        bool occlusionCullingEnabled = false;  ///< オクルージョンカリングが有効か。
        /// @note 視錐台を CPU で判定すると候補集めに含まれ、GPU で判定するとコンピュートに含まれる。同じパスの CPU と GPU の時間を並べて比べる。
        double meshCullCpuMs = -1.0;  ///< メッシュ判定パス (CullOccludedMeshes) の CPU 時間 [ms]。パスが動かなかったフレームは負。
    };

    struct Snapshot {
        ResourceHandle<RenderTargetTag> hdrRT;           ///< HDR カラーバッファ (フォワード/ディファード共通)。他のビューと領域を共有しないときだけ入る
        ResourceHandle<RenderTargetTag> ldrRT;           ///< トーンマップ後 LDR バッファ。hdrRT と同じく共有しないときだけ入る
        ResourceHandle<RenderTargetTag> gbufferRT;       ///< G-Buffer (ディファードのみ有効)

        /// @note RenderGraphExecutionReport::profiles から詰めた {パス名, CPU時間(ms)} リスト。
        /// @note 空のままにするとタイミング表示をスキップする。
        std::vector<std::pair<std::string, double>> passTimings;

        /// @note 同じビュー・構成の完了済み非同期 sample。現在画像の計測値ではない。
        std::vector<std::pair<std::string, double>> gpuPassTimings;

        uint32_t width  = 0;  ///< 描画先の幅 [px]。
        uint32_t height = 0;  ///< 描画先の高さ [px]。

        /// @note レンダリング統計 (Stats UI で使用)
        RenderStats renderStats;

        /// @note RenderGraph::DescribeLastPlan() の結果。実行順・カリング・エイリアス割り当てを
        /// @note 1 行 1 項目で並べたテキストで、計測値は含まない。
        /// @note 実行順が変わったことは絵を見ても分からず «差分が取れること» が唯一の価値なので、
        /// @note       毎フレーム動く数値は混ぜない。パス構成が変わったフレームだけ更新されるため、
        /// @note       そのままでは前回の内容が残る。
        std::string planDescription;
        GpuProfilerViewMetadata gpuCurrentView;  ///< GPU 計測の対象になっているビュー。
        GpuProfilerSnapshot gpuProfiler;  ///< GPU プロファイラーのスナップショット。
    };

    /// @note 最後の UpdateSnapshot() で保存されたスナップショットを返す。
    /// @note ViewportPanel の Stats オーバーレイから renderStats を読む用途を想定。
    FBZZ_GRAPHICS_API static const Snapshot& GetLastSnapshot();

    /// @note RenderSystem 末尾から呼ぶ。ハンドルを静的領域に保存するだけで ImGui / GPU に触れない。
    /// @note ImGui フレーム外 (GPU レンダリング中) から安全に呼べる。
    FBZZ_GRAPHICS_API static void UpdateSnapshot(const Snapshot& snapshot, bool enabled);

    /// @note ImGui フレーム内・GPU レンダリング完了後に呼ぶ (EditorApp::RenderPanels 等)。
    /// @note UpdateSnapshot で enabled=false が渡されていれば即リターンする。
    FBZZ_GRAPHICS_API static void DrawIfEnabled(IImGuiRenderer& imguiRenderer, ResourceManager& resources);

private:
    /// @note 実際の ImGui 描画ロジック。DrawIfEnabled からのみ呼ぶ。
    FBZZ_GRAPHICS_API static void Draw(IImGuiRenderer& imguiRenderer, ResourceManager& resources,
                     const Snapshot& snapshot);
};

} // namespace fbzz::renderer
