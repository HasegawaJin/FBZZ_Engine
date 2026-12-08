/// @file    InstanceSourcePartitions.cpp
/// @brief   配置元の常駐行から、植生のセル分割と CPU 遮蔽用の境界階層 (BVH) を作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceResidentSet.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace fbzz::renderer::instancing {
namespace {
constexpr float PARTITION_POSITIVE_INFINITY=std::numeric_limits<float>::infinity();
} // namespace

void InstanceSource::PrepareVegetationCells()
{
    vegetationPrepared=true;
    if (!finiteBounds || !hasBounds) {
        return;
    }
    struct CellSlot {
        std::array<float,2> cell;
        uint32_t priority, slot;
    };
    constexpr float CELL_SIZE=128.0f;
    std::vector<CellSlot> sorted;
    sorted.reserve(activeCount);
    for (uint32_t slot=0;slot<rows.size();++slot) {
        const auto& row=rows[slot];
        if (row.bounds.w<0.0f) {
            continue;
        }
        const std::array cell{std::floor(row.world.m[0][3]/CELL_SIZE), std::floor(row.world.m[2][3]/CELL_SIZE)};
        if (!std::isfinite(cell[0]) || !std::isfinite(cell[1])) {
            return;
        }
        // 安定 ID の順位は視点や入力順を問わず、連番の配置を空間的に偏らせない。
        uint32_t priority=data->placements[slot].id;
        priority=(priority^(priority>>16u))*0x7feb352du;
        priority=(priority^(priority>>15u))*0x846ca68bu;
        priority^=priority>>16u;
        sorted.push_back({cell,priority,slot});
    }
    std::sort(sorted.begin(),sorted.end(),[](const auto& a,const auto& b) {
        if (a.cell!=b.cell) {
            return a.cell<b.cell;
        }
        if (a.priority!=b.priority) {
            return a.priority<b.priority;
        }
        return a.slot<b.slot;
    });
    vegetationSlots.reserve(sorted.size());
    const auto negative = [](float value) { return std::nextafter(value, -PARTITION_POSITIVE_INFINITY); };
    const auto positive = [](float value) { return std::nextafter(value, PARTITION_POSITIVE_INFINITY); };
    for (size_t i=0;i<sorted.size();++i) {
        const auto slot=sorted[i].slot;
        const auto& sphere=rows[slot].bounds;
        const math::Vector3 low{negative(sphere.x-sphere.w),negative(sphere.y-sphere.w),negative(sphere.z-sphere.w)};
        const math::Vector3 high{positive(sphere.x+sphere.w),positive(sphere.y+sphere.w),positive(sphere.z+sphere.w)};
        if (i==0 || sorted[i-1].cell!=sorted[i].cell) {
            vegetationCells.push_back({low,high,static_cast<uint32_t>(i),1});
        }
        else {
            auto& cell=vegetationCells.back();
            cell.low={std::min(cell.low.x,low.x),std::min(cell.low.y,low.y),std::min(cell.low.z,low.z)};
            cell.high={std::max(cell.high.x,high.x),std::max(cell.high.y,high.y),std::max(cell.high.z,high.z)};
            ++cell.count;
        }
        vegetationSlots.push_back(slot);
    }
}
/// @note 葉の変位を含む常駐球を包む。個体・owner・モデル境界の変更時に破棄し、ビューの可視結果は保存しない。
void InstanceSource::PrepareSpatialBounds()
{
    if (!spatialNodes.empty()) {
        return;
    }
    for (uint32_t i = 0; i < rows.size(); ++i) {
        if (rows[i].bounds.w >= 0) {
            spatialSlots.push_back(i);
        }
    }
    if (spatialSlots.empty()) {
        return;
    }
    spatialNodes.reserve(spatialSlots.size() / 8 + 1);
    const auto build = [&](auto&& self,uint32_t first,uint32_t count) -> uint32_t {
        const uint32_t index = uint32_t(spatialNodes.size());
        InstanceBoundsNode node;
        node.first = first;
        node.count = count;
        for (uint32_t i = first; i < first + count; ++i) {
            const auto b = rows[spatialSlots[i]].bounds;
            const math::Vector3 low{std::nextafter(b.x - b.w,-INFINITY),std::nextafter(b.y - b.w,-INFINITY),std::nextafter(b.z - b.w,-INFINITY)};
            const math::Vector3 high{std::nextafter(b.x + b.w,INFINITY),std::nextafter(b.y + b.w,INFINITY),std::nextafter(b.z + b.w,INFINITY)};
            if (i == first) {
                node.low = low;
                node.high = high;
            }
            else {
                node.low = {std::min(node.low.x,low.x),std::min(node.low.y,low.y),std::min(node.low.z,low.z)};
                node.high = {std::max(node.high.x,high.x),std::max(node.high.y,high.y),std::max(node.high.z,high.z)};
            }
        }
        spatialNodes.push_back(node);
        if (count > 32) {
            // 最長軸上の中央で分割する。長さが等しい場合の軸の優先順位も固定しておく。
            const auto extents = node.high - node.low;
            int splitAxis = 0;
            if (extents.y > extents.x && extents.y > extents.z) {
                splitAxis = 1;
            } else if (extents.z > extents.x) {
                splitAxis = 2;
            }
            const auto coordinate = [&](uint32_t slot) {
                const auto& bounds = rows[slot].bounds;
                switch (splitAxis) {
                case 0:
                    return bounds.x;
                case 1:
                    return bounds.y;
                default:
                    return bounds.z;
                }
            };
            const uint32_t half = count / 2;
            const auto begin = spatialSlots.begin() + first;
            std::nth_element(begin, begin + half, begin + count,
                [&](uint32_t a, uint32_t b) { return coordinate(a) < coordinate(b); });
            const auto left = self(self, first, half);
            const auto right = self(self, first + half, count - half);
            spatialNodes[index].left = left;
            spatialNodes[index].right = right;
        }
        return index;
    };
    build(build,0,uint32_t(spatialSlots.size()));
}
} // namespace fbzz::renderer::instancing
