/// @file    InstanceCpuSelector.hpp
/// @brief   配置物 1 セットの CPU 側の可視判定。視錐台・距離・小物・CPU 遮蔽を通った配置スロットを LOD ごとに集める (または数える)。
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

namespace fbzz::renderer::instancing {
/// @brief InstanceCpuSelector が判定する対象と条件。
struct InstanceCpuSelectorTarget {
    const RenderInstanceInput& input; ///< 描画する配置セット。植生の予算を読む。
    InstanceSource& source; ///< 配置元。遮蔽用の境界階層を必要になったときに作る。
    const InstanceView& view; ///< 距離・小物・LOD・植生の上限を持つビュー入力。
    const math::Frustum& frustum; ///< カメラまたはライトの視錐台。
    OcclusionCuller* occlusion; ///< CPU 遮蔽の判定器。nullptr なら遮蔽判定を行わない。球の判定は検査だけで、深度へは描かない。
    bool countStatistics; ///< 主描画ビューの棄却数を統計へ加算するか。
    bool occlusionOnGpuHiZ = false; ///< 個体ごとの遮蔽を GPU の Hi-Z が判定するセットか。真なら区画より細かい遮蔽を CPU で判定しない (Count だけで使う)。
};

/// @brief 配置元の各スロットを CPU で判定し、見えるものを LOD 別の可視 ID の列に分ける (Select)、または LOD 別に数える (Count)。
/// @note 判定の順序は 植生の区画、遮蔽用の境界階層 (BVH)、全スロットの走査の 3 通り。Select はどれも各 LOD の列をスロットの昇順で返す。
/// @note LOD の境目の近くで混ぜる配置は、選んだ LOD と 1 段粗い LOD の両方の列に 1 回ずつ入る。
/// @note 棄却数は countStatistics が true のときだけ統計へ加算する。Select と Count は同じ判定の関数を通るので、規則は 1 か所にしかない。
class InstanceCpuSelector {
public:
    using VisibleInstances = std::array<std::vector<uint32_t>, 4>; ///< LOD 番号ごとの可視 ID (InstanceLodRules.hpp の PackVisibleInstance)。スロットの昇順。
    using LodCounts = std::array<uint32_t, 4>; ///< LOD 番号ごとの、描く配置の数。

    /// @brief Count が返す、可視な配置の数。
    struct VisibleCounts {
        LodCounts drawn{}; ///< LOD 番号ごとの、描く配置の数。混ぜる途中の配置は 2 つの LOD で 1 回ずつ数える。
        uint32_t placements = 0; ///< 可視な配置の数。混ぜる途中の配置も 1 つと数える。
    };

    /// @param[in,out] out 統計の加算先。
    /// @param[in] target 判定の対象と条件 (配置セット・配置元・ビュー・視錐台・遮蔽判定器・統計の可否)。
    InstanceCpuSelector(RenderPassOutputs& out, const InstanceCpuSelectorTarget& target)
        : m_out(out), m_input(target.input), m_source(target.source), m_view(target.view), m_frustum(target.frustum),
          m_occlusion(target.occlusion), m_placementOcclusion(target.occlusionOnGpuHiZ ? nullptr : target.occlusion),
          m_countStatistics(target.countStatistics)
    {
    }

    /// @brief 可視な配置を LOD ごとに集めて返す。1 つのインスタンスにつき 1 回だけ呼ぶ。
    /// @return LOD 別の可視 ID の列。
    [[nodiscard]] VisibleInstances Select();

    /// @brief 可視な配置を LOD ごとに数えて返す。GPU で判定したセットの統計の見積もりに使う。1 つのインスタンスにつき 1 回だけ呼ぶ。
    /// @return 可視な配置の数。occlusionOnGpuHiZ のセットでは、Hi-Z で隠れるかもしれない配置も含む。
    /// @note 描画用の可視 ID の列を作らない。全走査を減らすため、遮蔽判定が無くても 512 個以上なら境界階層で視錐台・距離をまとめて外す。
    [[nodiscard]] VisibleCounts Count();

private:
    /// @brief 判定の方法 (区画・境界階層・全走査) を選び、全スロットを判定する。
    void Visit();

    /// @brief 続けて並ぶ配置を判定する。視錐台との判定だけを先にまとめて済ませ、残りを AcceptPlacement へ渡す。
    /// @tparam SlotAt 並びの番号 (0 から count - 1) を、配置スロットの添字へ直す関数の型。
    /// @param[in] count 並んでいる配置の数。
    /// @param[in] ranked 並びの番号を、植生のセル内での順位として使うか。偽なら順位は全部 0。
    /// @param[in] slotAt 並びの番号から配置スロットの添字を返す関数。
    template <typename SlotAt>
    void AcceptPlacements(uint32_t count, bool ranked, const SlotAt& slotAt);

    /// @brief 1 つのスロットを判定し、見えるなら LOD を決めて m_visible へ加える。
    /// @param[in] slot 配置スロットの添字。
    /// @param[in] insideFrustum 余白を足した境界球が視錐台と交わるか。視錐台で判定しないビューでは真。
    /// @param[in] rank 植生のセル内での順位。セルを使わないときは 0。
    void AcceptPlacement(uint32_t slot, bool insideFrustum, uint32_t rank);

    /// @brief 可視な配置を、描く LOD の列へ加える (Count の間は数だけを増やす)。
    /// @param[in] lod 描く LOD 番号。
    /// @param[in] visible 配置スロットと画素の残し方を詰めた可視 ID。
    void DrawAt(uint32_t lod, uint32_t visible);

    /// @brief 植生の区画ごとに判定し、可視な区画の配置スロットを調べる。
    void SelectFromVegetationCells();

    /// @brief 遮蔽用の境界階層 (BVH) をたどり、可視な葉の配置スロットを調べる。
    void SelectFromSpatialBounds();

    RenderPassOutputs& m_out; ///< 統計の加算先。
    const RenderInstanceInput& m_input; ///< 描画する配置セット。
    InstanceSource& m_source; ///< 判定する配置元。
    const InstanceView& m_view; ///< 距離・小物・LOD の判定入力。
    const math::Frustum& m_frustum; ///< 判定に使う視錐台。
    OcclusionCuller* m_occlusion; ///< CPU 遮蔽の判定器。使わなければ nullptr。区画の判定と、区画を使うかの選択に使う。
    OcclusionCuller* m_placementOcclusion; ///< 境界階層の枝と個々の配置の遮蔽を判定する器。Hi-Z に任せるセットでは nullptr。
    bool m_countStatistics; ///< 棄却数を統計へ加算するか。
    bool m_countOnly = false; ///< 真なら可視 ID を集めず、m_counts だけを数える (Count の間)。
    VisibleInstances m_visible{}; ///< LOD 別の可視 ID。
    VisibleCounts m_counts{}; ///< 可視な配置の数 (Count の間)。
};
} // namespace fbzz::renderer::instancing
