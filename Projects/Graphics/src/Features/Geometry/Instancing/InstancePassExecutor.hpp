/// @file    InstancePassExecutor.hpp
/// @brief   配置物の 1 パスぶんの実行。入力を選別し、GPU カリングの Dispatch をまとめて記録してから、セットごとに描画を送る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstancePassPlan.hpp"
#include "InstanceResidentSet.hpp"
#include "InstanceViewData.hpp"
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace fbzz::renderer::instancing {
/// @brief 1 つのビューに対する、配置物の 1 パス (G-buffer・Forward・影・選択・速度・撮影) の実行。
/// @note GPU カリングを使うセットは Dispatch を貯め、同じ配置元の差し替えや終了の時点でまとめて記録して描く。
/// @note 資源の世代・資源フレーム・遮蔽データの公開状態は、コールバックで入れ替わりうるので、記録の前後で照合する。
class InstancePassExecutor {
public:
    /// @param[in] parts 描画先・設定・遮蔽・資源を読む部品の束。実行の間、有効であること。
    /// @param[in,out] out 統計と提出数の書き込み先。実行の間、有効であること。
    /// @param[in] plan 対象の選別方法と、このビューで必要な入力。実行の間、有効であること。
    InstancePassExecutor(const GeometryDrawParts& parts, RenderPassOutputs& out, const InstancePassPlan& plan);

    /// @brief パスを 1 回実行する。配置物が無ければ何もしない。
    void Run();

private:
    /// @brief GPU のカリング結果を待つ、または CPU 判定の順序を保つために貯めておく配置セット。
    struct PendingSet {
        const RenderInstanceInput* input; ///< 描画する配置セット。
        InstanceSource* source; ///< 常駐データ。
        InstanceView view; ///< このセットのビュー入力。
        size_t selection; ///< m_dispatches 内の自分の Dispatch の添字。GPU を使わなければ NO_SELECTION。
        VegetationCandidates vegetation; ///< 植生の候補数の内訳。
    };
    static constexpr size_t NO_SELECTION = SIZE_MAX; ///< PendingSet::selection で GPU のカリング結果が無いことを示す値。

    /// @return Run の開始以降に、資源が作り直されず、資源フレームも変わっていなければ true。
    [[nodiscard]] bool ResourcesCurrent() const;

    /// @return 遮蔽データの公開状態 (シーン・カリング器・版・資源フレーム・世代) が Run の開始時と同じなら true。
    [[nodiscard]] bool SameOcclusionPublication() const;

    /// @return 公開状態が同じで、かつビューの遮蔽が現在のものなら true。
    [[nodiscard]] bool OcclusionCurrent() const;

    /// @return Dispatch が Hi-Z か遮蔽行を読み、遮蔽データが現在のものであることの証明を要するなら true。
    [[nodiscard]] static bool UsesOcclusion(const ComputeCall& call);

    /// @brief 配置セット 1 つを描く。
    /// @param[in] input 描画する配置セット。
    /// @param[in,out] source 常駐データ。
    /// @param[in] view このセットのビュー入力。
    /// @param[in] selection GPU のカリングの Dispatch。nullptr なら CPU で可視判定する。
    /// @param[in] vegetation 植生の候補数の内訳。
    void SubmitSet(const RenderInstanceInput& input, InstanceSource& source, const InstanceView& view,
        const ComputeCall* selection, const VegetationCandidates& vegetation) const;

    /// @brief 貯めた Dispatch を記録し、貯めたセットを順に描いて空にする。
    /// @return 資源が現在のままなら true。途中で世代かフレームが変われば false。
    [[nodiscard]] bool SubmitPending();

    /// @brief 入力 1 つを検査し、描く・貯める・捨てるのどれかを決める。
    /// @param[in] input 配置セット。
    /// @return 次の入力へ進んでよければ true。資源が失効して実行を打ち切るときは false。
    [[nodiscard]] bool ProcessInput(const RenderInstanceInput& input);

    /// @return このパスで描かない入力 (選択専用・不正・計画が拒否・除外指定) なら true。
    [[nodiscard]] bool IsInputRejected(const RenderInstanceInput& input) const;

    /// @brief 配置元全体を、影の LOD・視錐台と距離・CPU の遮蔽データで粗く判定する。外れたら統計を加える。
    /// @return 描かないなら true。
    [[nodiscard]] bool IsSourceCulled(const RenderInstanceInput& input, InstanceSource& source, const InstanceView& view) const;

    /// @brief 常駐データで描くためのシェーダーが部品ごとにそろうかを調べる。
    /// @return 描く部品すべてのシェーダーがそろうなら true。
    [[nodiscard]] bool AreResidentShadersReady(const RenderInstanceInput& input) const;

    /// @brief セットを GPU カリング付きで貯めるか、順序のために貯めるか、すぐ CPU で描くかを決めて実行する。
    void QueueOrSubmitSet(const RenderInstanceInput& input, InstanceSource& source, const InstanceView& view, bool residentShaders);

    GeometryDrawParts m_parts; ///< 描画先・設定・遮蔽・資源を読む部品の束。
    ResourceManager& m_resources; ///< m_parts の資源の管理器 (毎回引かないための別名)。
    RenderPassOutputs& m_out; ///< 統計と提出数の書き込み先。
    const InstancePassPlan& m_plan; ///< 対象の選別方法と、このビューで必要な入力。
    InstancePass m_pass; ///< m_plan のパス種別。
    std::shared_ptr<const RenderInputs> m_scene; ///< Run の間保持する、このフレームの不変シーン入力。
    InstanceResources* m_cache = nullptr; ///< 現在の資源世代のインスタンスキャッシュ。Run の開始で引く。
    uint64_t m_resourceGeneration = 0; ///< Run の開始時の資源世代。
    uint64_t m_resourceFrame = 0; ///< Run の開始時の資源フレーム。
    PerFrameCB m_frame{}; ///< このパスのカメラ定数。
    math::Frustum m_cameraFrustum; ///< 描画候補の視錐台判定に使うカメラの錐台。検証用の別カメラがあればその錐台 (ViewCullingFrustum)。
    math::Matrix4 m_hizViewProjection{}; ///< このビューの Hi-Z を作ったカメラのワールドからクリップ空間への変換 (OcclusionViewProjection)。
    const math::Frustum* m_frustum = nullptr; ///< 判定に使う視錐台。ライトの視錐台があればそれ、なければ m_cameraFrustum。
    bool m_countStatistics = false; ///< 主描画ビューの可視性統計を加算するか。
    decltype(OcclusionPreparationStamp::culler) m_preparedCuller{}; ///< Run の開始時に公開されていた遮蔽のカリング器。
    decltype(OcclusionPreparationStamp::cullerVersion) m_preparedCullerVersion{}; ///< 同じく、カリング器の内容版。
    decltype(OcclusionPreparationStamp::resourceFrame) m_occlusionFrame{}; ///< 同じく、遮蔽準備時の資源フレーム。
    decltype(OcclusionPreparationStamp::resourceEpoch) m_occlusionEpoch{}; ///< 同じく、遮蔽準備時の資源の世代。
    std::vector<PendingSet> m_pending; ///< Dispatch の記録を待つ、または順序を保つために貯めたセット。
    std::vector<ComputeCall> m_dispatches; ///< まとめて記録する GPU カリングの Dispatch。
};
} // namespace fbzz::renderer::instancing
