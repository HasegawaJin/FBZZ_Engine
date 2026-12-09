/// @file    InstanceCpuSelector.hpp
/// @brief   配置物 1 セットの CPU 側の可視判定。視錐台・距離・小物・CPU 遮蔽を通った配置スロットを LOD ごとに集める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceResidentSet.hpp"
#include "InstanceViewData.hpp"
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <array>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {
struct RenderViewInputs;
} // namespace fbzz::renderer

namespace fbzz::renderer::instancing {
/// @brief InstanceCpuSelector が判定する対象と条件。
struct InstanceCpuSelectorTarget {
    const RenderInstanceInput& input; ///< 描画する配置セット。植生の予算を読む。
    InstanceSource& source; ///< 配置元。遮蔽用の境界階層を必要になったときに作る。
    const InstanceView& view; ///< 距離・小物・LOD・植生の上限を持つビュー入力。
    const math::Frustum& frustum; ///< カメラまたはライトの視錐台。
    OcclusionCuller* occlusion; ///< CPU 遮蔽の判定器。nullptr なら遮蔽判定を行わない。判定と同時に遮蔽物を深度へ描く。
    bool countStatistics; ///< 主描画ビューの棄却数を統計へ加算するか。
};

/// @brief 配置元の各スロットを CPU で判定し、見えるものを LOD 別のスロット列に分ける。
/// @note 判定の順序は 植生の区画、遮蔽用の境界階層 (BVH)、全スロットの走査の 3 通り。どれも各 LOD の列を昇順で返す。
/// @note 棄却数は countStatistics が true のときだけ統計へ加算する。
class InstanceCpuSelector {
public:
    using VisibleSlots = std::array<std::vector<uint32_t>, 4>; ///< LOD 番号ごとの、可視な配置スロット (昇順)。

    /// @param[in,out] ctx 描画の文脈。
    /// @param[in,out] out 統計の加算先。
    /// @param[in] target 判定の対象と条件 (配置セット・配置元・ビュー・視錐台・遮蔽判定器・統計の可否)。
    InstanceCpuSelector(const RenderViewInputs& ctx, RenderPassOutputs& out, const InstanceCpuSelectorTarget& target)
        : m_ctx(ctx), m_out(out), m_input(target.input), m_source(target.source), m_view(target.view), m_frustum(target.frustum),
          m_occlusion(target.occlusion), m_countStatistics(target.countStatistics)
    {
    }

    /// @brief 可視な配置スロットを LOD ごとに集めて返す。1 つのインスタンスにつき 1 回だけ呼ぶ。
    /// @return LOD 別の可視スロット列。
    [[nodiscard]] VisibleSlots Select();

private:
    /// @brief 1 つのスロットを判定し、見えるなら LOD を決めて m_visible へ加える。
    /// @param[in] slot 配置スロットの添字。
    /// @param[in] rank 植生のセル内での順位。セルを使わないときは 0。
    void AcceptPlacement(uint32_t slot, uint32_t rank = 0);

    /// @brief 植生の区画ごとに判定し、可視な区画の配置スロットを調べる。
    void SelectFromVegetationCells();

    /// @brief 遮蔽用の境界階層 (BVH) をたどり、可視な葉の配置スロットを調べる。
    void SelectFromSpatialBounds();

    const RenderViewInputs& m_ctx; ///< 描画の文脈。
    RenderPassOutputs& m_out; ///< 統計の加算先。
    const RenderInstanceInput& m_input; ///< 描画する配置セット。
    InstanceSource& m_source; ///< 判定する配置元。
    const InstanceView& m_view; ///< 距離・小物・LOD の判定入力。
    const math::Frustum& m_frustum; ///< 判定に使う視錐台。
    OcclusionCuller* m_occlusion; ///< CPU 遮蔽の判定器。使わなければ nullptr。
    bool m_countStatistics; ///< 棄却数を統計へ加算するか。
    VisibleSlots m_visible{}; ///< LOD 別の可視スロット。
};
} // namespace fbzz::renderer::instancing
