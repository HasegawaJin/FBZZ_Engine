/// @file    WaterPatchDraw.hpp
/// @brief   水面パッチの選択 (WaterPatchVisitor) と、同じ索引の連続パッチを束ねた描画列挙 (VisitWaterPatchDraws)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Constants/WaterConstantsCB.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
namespace fbzz::renderer {

/// @brief 呼び出し側の呼び出し可能オブジェクトを借りて呼ぶだけの軽い参照 (所有もコピーもしない)。
/// @note パッチごとに呼ぶ描画コールバックを、確保なしで非テンプレートの関数へ渡すために使う。
/// @note 借りるだけなので、参照先は呼び出し (関数の戻り) が終わるまで生きている必要がある。
template<class Signature>
class WaterCallbackRef;

template<class Result, class... Args>
class WaterCallbackRef<Result(Args...)> {
public:
    template<class Callable>
        requires (!std::is_same_v<std::remove_cvref_t<Callable>, WaterCallbackRef>)
    WaterCallbackRef(Callable&& callable) noexcept
        : m_object(const_cast<void*>(static_cast<const void*>(std::addressof(callable))))
        , m_invoke([](void* object, Args... args) -> Result {
            return (*static_cast<std::add_pointer_t<std::remove_reference_t<Callable>>>(object))(std::forward<Args>(args)...);
        })
    {
    }

    Result operator()(Args... args) const
    {
        return m_invoke(m_object, std::forward<Args>(args)...);
    }

private:
    void* m_object = nullptr; ///< 借りている呼び出し可能オブジェクト。
    Result (*m_invoke)(void*, Args...) = nullptr; ///< m_object を元の型へ戻して呼ぶ関数。
};

/// @brief 水面メッシュの索引範囲 (三角形リストまたは面ストリップ) と、DrawCall への反映。
struct WaterRasterIndices {
    ResourceHandle<BufferTag> buffer;  ///< インデックスバッファ。
    uint32_t count = 0;  ///< インデックス数。
    uint32_t stripTriangleCount = 0;  ///< ストリップの三角形数。
    uint32_t startIndex = 0;  ///< 開始インデックス。

    /// @brief 全項目が等しいかを比較する。
    bool operator==(const WaterRasterIndices&) const = default;

    void Apply(DrawCall& call) const
    {
        call.indexBuffer = buffer;
        call.indexCount = count;
        call.stripTriangleCount = stripTriangleCount;
        call.startIndex = startIndex;
        if (stripTriangleCount != 0) {
            call.topology = PrimitiveTopology::TRIANGLE_STRIP;
        }
    }
};

/// @brief GPU 間接描画の準備結果。無効なら indirect.indirectArguments が無効のまま。
struct WaterGpuDraw {
    ComputeCall compute; ///< 間接引数を作る GPU 選択の計算呼び出し。
    GpuGeometryDispatch indirect; ///< 間接描画の引数バッファと候補数。
    uint32_t visibleInstancesForStatistics = 0; ///< 統計用に CPU で見積もった可視インスタンス数。
};

/// @brief WaterPatchVisitor の動作を決める引数。
struct WaterPatchVisitOptions {
    bool countStatistics = false; ///< true なら総数・錐台カリング・遮蔽カリングを統計へ加える。
    const Camera* cameraOverride = nullptr; ///< 別カメラで描くときのカメラ。nullptr ならメインカメラ。
    uint32_t viewportHeight = 0; ///< LOD 計算に使うビューポート高さ。0 なら ctx.height。
    bool allowFarOcean = true; ///< false なら Horizon の遠景海面を扱わない。
    const Camera* lodCameraOverride = nullptr; ///< LOD 選択だけに使うカメラ。nullptr なら描画カメラ。
    bool gpuCulling = false; ///< true なら錐台外のパッチも候補として残す (GPU 側で落とす)。
    bool useStrip = false; ///< true なら面ストリップの索引を選ぶ。
};

/// @brief 選んだパッチごとに呼ばれるコールバック (頂点バッファ・索引範囲・定数・ローカル境界の下端と上端)。
using WaterPatchSink = WaterCallbackRef<void(ResourceHandle<BufferTag>, const WaterRasterIndices&, const WaterCB&,
    const math::Vector3&, const math::Vector3&)>;

/// @brief 1 つの水面入力について、ビューから見えるパッチ (クラスター・適応パッチ・チャンク) を選んで列挙する。
/// @note 選択方式は入力で決まる。クラスターが有効ならクラスター、adaptivePatchLod なら四分木パッチ、それ以外は固定チャンク。
/// @note 内部に自身を指すポインター (錐台) を持つのでコピー・ムーブできない。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/water-meshing-system-and-surface-rendering-in-unreal-engine View-dependent water mesh density.
class WaterPatchVisitor {
public:
    /// @param[in] input 列挙する水面入力。
    /// @param[in,out] ctx 描画パスの文脈。カメラ・錐台・統計・パッチ選択キャッシュを使う。
    /// @param[in] options 選択の動作。
    WaterPatchVisitor(const RenderWaterInput& input, const RenderViewInputs& ctx, RenderPassOutputs& out, const WaterPatchVisitOptions& options);
    WaterPatchVisitor(const WaterPatchVisitor&) = delete;
    WaterPatchVisitor& operator=(const WaterPatchVisitor&) = delete;

    /// @brief 選んだパッチを順に submit へ渡す。
    /// @param[in] submit パッチごとのコールバック。
    void Visit(const WaterPatchSink& submit);

    /// @brief ローカル AABB (波の余白込み) がワールド空間の錐台と交わるか。
    /// @param[in] frustum ワールド空間の視錐台。
    /// @param[in] world ローカルからワールドへの行列。
    /// @param[in] localMin ローカル AABB の下端。
    /// @param[in] localMax ローカル AABB の上端。
    /// @param[in] margin 波の変位による水平・垂直の安全域。
    [[nodiscard]] static bool IsAabbVisible(const math::Frustum& frustum, const math::Matrix4& world,
        const math::Vector3& localMin, const math::Vector3& localMax, const WaterWaveMargin& margin = {});

private:
    [[nodiscard]] bool VisitClusters(const WaterPatchSink& submit);
    void VisitAdaptivePatches(const WaterPatchSink& submit);
    /// @brief クラスターの階層を後ろから見て、描くクラスターを選ぶ (視錐台・遮蔽・誤差で飛ばす)。
    /// @param[out] selected 選んだクラスター。
    /// @param[out] selectedFineIndices 選んだ葉 (最も細かいクラスター) の索引数の合計。
    void SelectClusters(std::vector<const WaterSurfaceCluster*>& selected, uint32_t& selectedFineIndices);
    /// @brief 選んだクラスターを位置順に並べ、隣り合うものを 1 つの範囲にまとめて提出する。
    /// @param[in] submit パッチごとのコールバック。
    /// @param[in,out] selected 選んだクラスター (並べ替える)。
    /// @param[in] vertexBuffer 描く頂点バッファー。
    /// @param[in] patch 境界を渡すもとのパッチ。
    void SubmitClusterRanges(const WaterPatchSink& submit, std::vector<const WaterSurfaceCluster*>& selected,
        ResourceHandle<BufferTag> vertexBuffer, const RenderWaterPatch& patch);
    /// @brief パッチ自動調整 (LOD) で選んだパッチを、可視判定しながら提出する。
    /// @param[in] submit パッチごとのコールバック。
    /// @param[in] selection 選択結果。
    /// @param[in] surface 選択に使った水面の情報。
    /// @param[in] view 可視判定に使う視点の情報。
    /// @param[in] patchLod パッチ分割の設定。
    void SubmitAdaptivePatches(const WaterPatchSink& submit, const SurfacePatchSelection& selection,
        const SurfacePatchSurface& surface, const SurfacePatchView& view, const SurfacePatchLodSettings& patchLod);
    void VisitChunks(const WaterPatchSink& submit);
    [[nodiscard]] bool IsOccluded(const math::Vector3& low, const math::Vector3& high, float margin = 0.0f,
        bool includedInStatistics = true);

    static void FocusChunkBounds(const RenderWaterInput& input, const math::Vector2& focus,
        math::Vector3& outMin, math::Vector3& outMax);
    /// @brief クラスターの画面上の誤差を測るための、行列と画面の大きさ。
    struct ClusterProjection {
        const math::Matrix4& localToClip; ///< 水面のローカル空間からクリップ空間への行列。
        const math::Matrix4& worldToClip; ///< ワールド空間からクリップ空間への行列。
        uint32_t width = 0; ///< 画面の幅 [px]。
        uint32_t height = 0; ///< LOD の判定に使う画面の高さ [px]。
    };
    [[nodiscard]] static bool ClusterErrorFits(const WaterSurfaceCluster& cluster, const ClusterProjection& projection,
        const WaterWaveMargin& margin, float maximumErrorPixels);
    static void SetPatchConstants(WaterCB& cb, const SurfacePatch& patch, uint32_t cellsPerPatch);
    static void SetPatchMorphConstants(WaterCB& cb, const SurfacePatch& patch,
        const SurfacePatchLodSettings& settings, bool enabled, uint8_t axisMask);
    [[nodiscard]] static WaterRasterIndices SelectRasterIndices(ResourceHandle<BufferTag> list, uint32_t listCount,
        const WaterStripIndices& strip, bool useStrip);

    const RenderWaterInput& m_input; ///< 列挙する水面入力 (借用)。
    const RenderViewInputs& m_ctx; ///< 描画パスの文脈 (借用)。
    RenderPassOutputs& m_out; ///< 統計の書き込み先 (借用)。
    WaterPatchVisitOptions m_options; ///< 選択の動作。
    const Camera& m_lodCamera; ///< LOD 選択に使うカメラ。
    bool m_frustumEnabled = false; ///< 錐台カリングを行うか。
    uint32_t m_lodViewportHeight = 0; ///< LOD 計算に使うビューポート高さ。
    std::optional<math::Frustum> m_computedFrustum; ///< ctx に錐台が無いとき、描画カメラから作った錐台。
    const math::Frustum* m_frustum = nullptr; ///< 使う錐台。ctx のものか m_computedFrustum を指す。
    WaterCB m_cb; ///< パッチごとに書き換えて submit へ渡す定数 (input.constants の複製が元)。
};

/// @brief 束ごとに呼ばれる描画コールバック (頂点バッファ・索引範囲・定数・インスタンスバッファ・インスタンス数・GPU 間接描画の準備結果)。
using WaterDrawSink = WaterCallbackRef<void(ResourceHandle<BufferTag>, const WaterRasterIndices&, const WaterCB&,
    ResourceHandle<StructuredBufferTag>, uint32_t, const WaterGpuDraw&)>;

/// @brief VisitWaterPatchDraws の動作設定。
struct WaterDrawOptions {
    bool countStatistics = false; ///< true なら選択の統計を加える。
    bool enableInstances = true; ///< true なら連続パッチをインスタンスバッファへ束ねる。カスタムシェーダーは false。
    const Camera* cameraOverride = nullptr; ///< 別カメラで描くときのカメラ。
    uint32_t viewportHeight = 0; ///< LOD 計算のビューポート高さ。0 なら ctx.height。
    bool allowFarOcean = true; ///< false なら Horizon の遠景海面を扱わない。
    const Camera* lodCameraOverride = nullptr; ///< LOD 選択だけに使うカメラ。
    bool enableGpuGeometry = false; ///< true なら GPU 間接描画の準備を許す。
    bool allowStrip = true; ///< false なら面ストリップを使わない。
};

/// @brief 同じ索引を使う連続パッチだけを束ね、半透明の元のプリミティブ順を保って描画コールバックへ渡す。
/// @param[in] input 描く水面入力。
/// @param[in,out] ctx 描画パスの文脈。
/// @param[in] options 統計・インスタンス化・カメラ・LOD・GPU 間接描画・ストリップの設定。
/// @param[in] submit 束ごとのコールバック。
/// @note バッファは束・パス・ビューごとに借り直し、GPU が読む前の上書きを防ぐ。カスタムシェーダーは従来の CB を使う。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-drawindexedinstanced DrawIndexedInstanced
void VisitWaterPatchDraws(const RenderWaterInput& input, const RenderViewInputs& ctx, RenderPassOutputs& out,
    const WaterDrawOptions& options, const WaterDrawSink& submit);
}
