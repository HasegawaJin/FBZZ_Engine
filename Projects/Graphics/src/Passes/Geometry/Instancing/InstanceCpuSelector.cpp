/// @file    InstanceCpuSelector.cpp
/// @brief   配置物 1 セットの CPU 側の可視判定の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceCpuSelector.hpp"
#include "InstanceLodRules.hpp"
#include "InstanceVisibility.hpp"
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace fbzz::renderer::instancing {
InstanceCpuSelector::VisibleSlots InstanceCpuSelector::Select()
{
    FBZZ_PROFILE_SCOPE("InstanceVisibility::CpuSelection");
    const bool useCells = m_input.vegetationBudget.enabled || (m_occlusion && m_source.vegetationCells.size() > 1);
    if (useCells && !m_source.vegetationCells.empty()) {
        SelectFromVegetationCells();
    } else if (m_occlusion && m_source.activeCount >= 512 && m_source.hasBounds && m_source.finiteBounds) {
        SelectFromSpatialBounds();
    } else {
        for (uint32_t i=0;i<m_source.rows.size();++i) {
            AcceptPlacement(i);
        }
    }
    return std::move(m_visible);
}

void InstanceCpuSelector::AcceptPlacement(uint32_t slot, uint32_t rank)
{
    const auto& sphere=m_source.rows[slot].bounds;
    if (sphere.w<0) {
        return;
    }
    const uint32_t minimumLod=ShadowCasterMinimumLod(m_view.forward.w,sphere);
    if (minimumLod==SHADOW_CASTER_CULLED) {
        return;
    }
    const float radius=sphere.w+m_view.culling.x;
    if (m_view.counts[3] && !m_frustum.IntersectsSphere({sphere.x,sphere.y,sphere.z},radius)) {
        if (m_countStatistics) {
            CountRejected(m_ctx,VisibilityResult::FRUSTUM_CULLED,1);
        }
        return;
    }
    if (m_view.metrics.z>0 || m_view.culling.y>0) {
        const auto delta=math::Vector3{sphere.x-m_view.cameraProjection.x,sphere.y-m_view.cameraProjection.y,sphere.z-m_view.cameraProjection.z};
        const float distance=m_view.culling.z>0.5f ? math::Vector3::Dot(delta,{m_view.forward.x,m_view.forward.y,m_view.forward.z}) : delta.Length();
        if (m_view.metrics.z>0 && distance-radius>m_view.metrics.z) {
            if (m_countStatistics) {
                CountRejected(m_ctx,VisibilityResult::DISTANCE_CULLED,1);
            }
            return;
        }
        const float screenHeight=2*radius*m_view.cameraProjection.w/m_view.metrics.x/(m_view.metrics.w>0.5f ? 1.0f : std::max(distance,m_view.metrics.y));
        if (m_view.culling.y>0 && distance>0 && screenHeight<m_view.culling.y) {
            if (m_countStatistics) {
                CountRejected(m_ctx,VisibilityResult::SMALL_OBJECT_CULLED,1);
            }
            return;
        }
    }
    if (m_occlusion && !m_occlusion->TestAndRaster({sphere.x,sphere.y,sphere.z}, radius)) {
        if (m_countStatistics) {
            ++m_ctx.statsOcclusionCulled;
        }
        return;
    }
    m_visible[VegetationLod(m_view,CpuLod(m_view,sphere),rank,minimumLod)].push_back(slot);
}

void InstanceCpuSelector::SelectFromVegetationCells()
{
    FBZZ_PROFILE_SCOPE("InstanceVisibility::VegetationCells");
    for (const auto& cell : m_source.vegetationCells) {
        const auto result=BoundsVisibility(cell.low,cell.high,m_view,m_frustum);
        if (result!=VisibilityResult::VISIBLE) {
            if (m_countStatistics) {
                CountRejected(m_ctx,result,static_cast<int>(cell.count));
            }
            continue;
        }
        if (IsVegetationCellOccluded(cell, m_view.culling.x, m_occlusion)) {
            if (m_countStatistics) {
                m_ctx.statsOcclusionCulled += static_cast<int>(cell.count);
            }
            continue;
        }
        for (uint32_t rank=0;rank<cell.count;++rank) {
            AcceptPlacement(m_source.vegetationSlots[cell.first+rank],rank);
        }
    }
    for (auto& ids : m_visible) {
        std::sort(ids.begin(),ids.end());
    }
}

void InstanceCpuSelector::SelectFromSpatialBounds()
{
    m_source.PrepareSpatialBounds();
    const math::Vector3 padding{m_view.culling.x,m_view.culling.x,m_view.culling.x};
    const auto visit = [&](auto&& self,uint32_t index) -> void {
        const auto& node = m_source.spatialNodes[index];
        const auto result = BoundsVisibility(node.low,node.high,m_view,m_frustum);
        if (result != VisibilityResult::VISIBLE) {
            if (m_countStatistics) {
                CountRejected(m_ctx,result,int(node.count));
            }
            return;
        }
        if (!m_occlusion->TestAabb(node.low - padding,node.high + padding)) {
            if (m_countStatistics) {
                m_ctx.statsOcclusionCulled += int(node.count);
            }
            return;
        }
        if (node.left) {
            self(self,node.left);
            self(self,node.right);
        }
        else {
            for (uint32_t i = node.first; i < node.first + node.count; ++i) {
                AcceptPlacement(m_source.spatialSlots[i]);
            }
        }
    };
    visit(visit,0);
    constexpr uint32_t BITS_PER_WORD = std::numeric_limits<uint64_t>::digits;
    const size_t wordCount = (m_source.rows.size() + BITS_PER_WORD - 1) / BITS_PER_WORD;
    for (auto& ids : m_visible) {
        // 少数の可視個体に対して全スロットのビット列を走査するコストを避ける。
        if (ids.size() < BITS_PER_WORD || ids.size() < wordCount) {
            std::sort(ids.begin(),ids.end());
            continue;
        }
        // BVH の葉は各スロットを一度だけ列挙する。昇順を保ち、callback のない範囲で LOD 間の作業領域を再利用する。
        thread_local std::vector<uint64_t> words;
        words.assign(wordCount,0);
        for (uint32_t slot : ids) {
            words[slot / BITS_PER_WORD] |= uint64_t{1} << (slot % BITS_PER_WORD);
        }
        size_t output = 0;
        for (size_t word = 0; word < wordCount; ++word) {
            for (uint64_t bits = words[word]; bits != 0; bits &= bits - 1) {
                ids[output++] = static_cast<uint32_t>(word * BITS_PER_WORD + std::countr_zero(bits));
            }
        }
    }
}
} // namespace fbzz::renderer::instancing
