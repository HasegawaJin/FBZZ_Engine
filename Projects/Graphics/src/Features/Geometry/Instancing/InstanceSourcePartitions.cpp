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
    // 植生 (草木) の配置を、水平方向の区画 (セル) に分ける関数。区画ごとに境界の箱を作り、区画ごとにまとめて、見える・見えないを判定できるようにする。
    vegetationPrepared=true;
    if (!finiteBounds || !hasBounds) {
        return;
    }
    // 配置 1 つの並べ替え用の情報。区画の座標、区画内の順位を決める優先度、配置のスロット番号。
    struct CellSlot {
        std::array<float,2> cell;
        uint32_t priority, slot;
    };
    // 区画の一辺の長さ 128 m。X と Z の位置を 128 で割って、切り捨てた値を区画の座標とする。
    constexpr float CELL_SIZE=128.0f;
    std::vector<CellSlot> sorted;
    sorted.reserve(activeCount);
    // 配置を 1 つずつ調べ、有効なもの (半径が 0 以上) の区画の座標と優先度を求める。
    for (uint32_t slot=0;slot<rows.size();++slot) {
        const auto& row=rows[slot];
        if (row.bounds.w<0.0f) {
            continue;
        }
        const std::array cell{std::floor(row.world.m[0][3]/CELL_SIZE), std::floor(row.world.m[2][3]/CELL_SIZE)};
        if (!std::isfinite(cell[0]) || !std::isfinite(cell[1])) {
            return;
        }
        // 優先度は、配置の ID を混ぜ合わせたハッシュ値にする。ID 順をそのまま使うと、連番で並べた配置が空間的に偏る。ID から決めるので、視点や入力の順序によらず同じになる。
        // 安定 ID の順位は視点や入力順を問わず、連番の配置を空間的に偏らせない。
        uint32_t priority=data->placements[slot].id;
        priority=(priority^(priority>>16u))*0x7feb352du;
        priority=(priority^(priority>>15u))*0x846ca68bu;
        priority^=priority>>16u;
        sorted.push_back({cell,priority,slot});
    }
    // 区画ごとにまとめ、区画内は優先度の順に並べる。優先度が同じなら、スロット番号の順。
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
    // 境界の箱を、浮動小数点の次に小さい (大きい) 値へ広げる関数。丸め誤差で、境界が配置の球より、わずかに小さくなって、見える配置を誤って除かないための安全策。
    const auto negative = [](float value) { return std::nextafter(value, -PARTITION_POSITIVE_INFINITY); };
    const auto positive = [](float value) { return std::nextafter(value, PARTITION_POSITIVE_INFINITY); };
    // 並べ終えた配置を順に見て、区画が変わったら新しい区画を作り、同じなら前の区画の境界の箱を広げて、個数を足す。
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
    // 空間分割 (BVH: 境界の箱の木構造) を作る関数。一度作ったら、配置が変わるまで使い回す。CPU で見える配置を速く絞るのに使う。
    if (!spatialNodes.empty()) {
        return;
    }
    // 有効な配置 (半径が 0 以上) のスロットを集める。
    for (uint32_t i = 0; i < rows.size(); ++i) {
        if (rows[i].bounds.w >= 0) {
            spatialSlots.push_back(i);
        }
    }
    if (spatialSlots.empty()) {
        return;
    }
    spatialNodes.reserve(spatialSlots.size() / 8 + 1);
    // 木のノードを作る関数 (再帰)。ノードごとに、含む配置の境界球を包む箱を求める。配置が 32 個を超えるなら、2 つの子に分ける。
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
            // 配置を個数で半分に分ける。nth_element は、ちょうど真ん中の要素が正しい位置になるように、部分的に並べ替える関数で、完全な並べ替えより速い。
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
