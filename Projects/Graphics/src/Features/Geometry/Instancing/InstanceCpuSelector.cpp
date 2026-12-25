/// @file    InstanceCpuSelector.cpp
/// @brief   配置物 1 セットの CPU 側の可視判定の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceCpuSelector.hpp"
#include "InstanceLodRules.hpp"
#include "InstanceVisibility.hpp"
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace fbzz::renderer::instancing {
namespace {
constexpr uint32_t FRUSTUM_BLOCK_SIZE=64; ///< 視錐台との判定を 1 回にまとめる配置の数。境界球の写し (1 KiB) が L1 キャッシュに収まる大きさ。

/// @brief 可視 ID の列を、スロットの昇順に直す。上位のビットは画素の残し方なので比べない。
/// @param[in,out] ids 1 つの LOD の可視 ID。
/// @param[in] slotCount 配置スロットの総数。
/// @pre 同じスロットは ids に 1 回だけ現れる。
/// @note 見える配置が少なければ普通に並べ替える。多ければ、スロット番号をビット列に立てて、立っているビットを小さい方から読み出す方が速い。
void RestoreSlotOrder(std::vector<uint32_t>& ids,size_t slotCount)
{
    constexpr uint32_t BITS_PER_WORD=std::numeric_limits<uint64_t>::digits;
    const size_t wordCount=(slotCount+BITS_PER_WORD-1)/BITS_PER_WORD;
    // 少数の可視個体に対して全スロットのビット列を走査するコストを避ける。
    if (ids.size()<BITS_PER_WORD || ids.size()<wordCount) {
        std::sort(ids.begin(),ids.end(),[](uint32_t a,uint32_t b) { return VisibleInstanceSlot(a)<VisibleInstanceSlot(b); });
        return;
    }

    // 可視 ID の上位のビットは、スロットの番号で引ける表に置き、立っているビットの順に取り出す。作業領域は呼び出しをまたいで再利用する。
    thread_local std::vector<uint64_t> words;
    thread_local std::vector<uint32_t> visibleBySlot;
    words.assign(wordCount,0);
    visibleBySlot.resize(std::max(visibleBySlot.size(),slotCount));
    for (uint32_t visible : ids) {
        const uint32_t slot=VisibleInstanceSlot(visible);
        words[slot/BITS_PER_WORD]|=uint64_t{1}<<(slot%BITS_PER_WORD);
        visibleBySlot[slot]=visible;
    }
    size_t output=0;
    for (size_t word=0;word<wordCount;++word) {
        for (uint64_t bits=words[word];bits!=0;bits&=bits-1) {
            ids[output++]=visibleBySlot[word*BITS_PER_WORD+static_cast<size_t>(std::countr_zero(bits))];
        }
    }
}
} // namespace

InstanceCpuSelector::VisibleInstances InstanceCpuSelector::Select()
{
    // 配置物 (木や草など、同じメッシュを大量に並べたもの) 1 セットのうち、このビューから見える配置を CPU で選び出す関数。
    // 結果は LOD (距離に応じた細かさの段階) ごとの、可視 ID (配置スロット番号と、LOD を混ぜる途中の画素の残し方) の一覧。
    FBZZ_PROFILE_SCOPE("InstanceVisibility::CpuSelection");
    Visit();
    return std::move(m_visible);
}

InstanceCpuSelector::VisibleCounts InstanceCpuSelector::Count()
{
    // GPU が可視判定したセットを、Stats のためだけに CPU で同じ規則で数え直す関数。描画には使わない。
    // GPU の結果 (見えた数) は CPU へ読み戻さない方針なので、棄却の理由と LOD ごとの数は、ここで見積もった値になる。
    // @see Docs/design/view-culling.md
    FBZZ_PROFILE_SCOPE("InstanceVisibility::CpuStatsEstimate");
    m_countOnly = true;
    Visit();
    return m_counts;
}

void InstanceCpuSelector::Visit()
{
    // 配置が多いときは、区画 (セル) や空間分割 (BVH) でまとめて判定して、配置 1 つずつの判定を減らす。
    // 植生の区画 (セル) 単位の判定を使うか。植生の予算が有効、または遮蔽判定があり区画が 2 つ以上あるとき。GPU の Dispatch の準備 (PrepareBuffers) と同じ条件にする。
    const bool useCells = m_input.vegetationBudget.enabled || (m_occlusion && m_source.vegetationCells.size() > 1);
    // 空間分割を使うか。描画では遮蔽判定があるときだけ使う (視錐台だけなら配置ごとの判定で足りる)。数えるだけのときは、全走査を減らすために遮蔽判定が無くても使う。
    const bool spatialWorthwhile = m_placementOcclusion || m_countOnly;
    // 判定の方法を 3 つから選ぶ。区画ごとにまとめて判定する方法、512 個以上で境界が有限なときの空間分割を使う方法、それ以外は配置を 1 つずつ判定する方法。
    if (useCells && !m_source.vegetationCells.empty()) {
        SelectFromVegetationCells();
    } else if (spatialWorthwhile && m_source.activeCount >= 512 && m_source.hasBounds && m_source.finiteBounds) {
        SelectFromSpatialBounds();
    } else {
        AcceptPlacements(static_cast<uint32_t>(m_source.spheres.size()),false,[](uint32_t index) { return index; });
    }
}

template <typename SlotAt>
void InstanceCpuSelector::AcceptPlacements(uint32_t count, bool ranked, const SlotAt& slotAt)
{
    // 多数の配置を、少しずつの組に分けて判定する関数。大半の配置は視錐台の外で終わるので、その判定だけを先に 4 球ずつまとめて行う。
    std::array<math::Vector4,FRUSTUM_BLOCK_SIZE> padded;
    std::array<uint8_t,FRUSTUM_BLOCK_SIZE> inside;
    // 視錐台で判定しないビューでは、全部を「中にある」のまま渡す。
    inside.fill(1);
    const bool testsFrustum=m_view.counts[3]!=0;
    for (uint32_t first=0;first<count;first+=FRUSTUM_BLOCK_SIZE) {
        const uint32_t size=std::min(FRUSTUM_BLOCK_SIZE,count-first);
        // カリング用の余白 (culling.x) を足した球を続けて並べ、まとめて判定する。結果は 1 球ずつ判定したときと同じ。
        if (testsFrustum) {
            for (uint32_t i=0;i<size;++i) {
                padded[i]=m_source.spheres[slotAt(first+i)];
                padded[i].w+=m_view.culling.x;
            }
            m_frustum.IntersectsSpheres({padded.data(),size},{inside.data(),size});
        }
        for (uint32_t i=0;i<size;++i) {
            AcceptPlacement(slotAt(first+i),inside[i]!=0,ranked ? first+i : 0u);
        }
    }
}

void InstanceCpuSelector::AcceptPlacement(uint32_t slot, bool insideFrustum, uint32_t rank)
{
    // 配置 1 つが見えるかを調べ、見えるなら LOD を決めて、LOD ごとの一覧へ追加する関数。
    // 判定は、影の最小 LOD → 視錐台 → 距離 → 小さすぎるか → 遮蔽の順に、軽いものから行い、どれかで外れたら統計へ数えて戻る。
    // 統計を数えないパスでは、外れた理由を分ける必要がないので、視錐台の外にある配置を最初に除く。
    if (!insideFrustum && !m_countStatistics) {
        return;
    }
    // 配置の境界球 (xyz は中心、w は半径)。半径が負のスロットは有効な配置ではないので飛ばす。
    const auto& sphere=m_source.spheres[slot];
    if (sphere.w<0) {
        return;
    }
    // 影のときの、投影サイズから決まる最小の LOD。小さすぎて影を落とさない配置は、ここで除く。
    const uint32_t minimumLod=ShadowCasterMinimumLod(m_view.forward.w,sphere);
    if (minimumLod==SHADOW_CASTER_CULLED) {
        return;
    }
    // 視錐台 (カメラに映る範囲) の外にある配置を除く。ここへ来るのは、統計を数えるパスだけ。
    if (!insideFrustum) {
        CountRejected(m_out,VisibilityResult::FRUSTUM_CULLED,1);
        return;
    }
    // カリング用の余白 (culling.x) を足した半径。
    const float radius=sphere.w+m_view.culling.x;
    // 距離による除外と、小さすぎるものの除外。描画距離の端で徐々に消すために、球の手前の面までの距離を残しておく。
    float edgeDistance=0;
    if (m_view.metrics.z>0 || m_view.culling.y>0) {
        const auto delta=math::Vector3{sphere.x-m_view.cameraProjection.x,sphere.y-m_view.cameraProjection.y,sphere.z-m_view.cameraProjection.z};
        // カメラからの距離。前方向への距離で測る設定ならカメラの前方向への射影、そうでなければ球状 (直線距離) で測る。
        const float distance=m_view.culling.z>0.5f ? math::Vector3::Dot(delta,{m_view.forward.x,m_view.forward.y,m_view.forward.z}) : delta.Length();
        edgeDistance=distance-radius;
        // 描画距離の上限を超えた配置を除く。境界球の半径ぶん手前から判定する。
        if (m_view.metrics.z>0 && edgeDistance>m_view.metrics.z) {
            if (m_countStatistics) {
                CountRejected(m_out,VisibilityResult::DISTANCE_CULLED,1);
            }
            return;
        }
        // 画面での高さの割合 (ビューの高さに対する割合) を計算する。大きさを、カメラからの距離で割り、平行投影のときは距離で割らない。
        const float screenHeight=2*radius*m_view.cameraProjection.w/m_view.metrics.x/(m_view.metrics.w>0.5f ? 1.0f : std::max(distance,m_view.metrics.y));
        // 画面での高さが閾値より小さい配置は、見えても貢献が小さいので描かない (小物カリング)。
        if (m_view.culling.y>0 && distance>0 && screenHeight<m_view.culling.y) {
            if (m_countStatistics) {
                CountRejected(m_out,VisibilityResult::SMALL_OBJECT_CULLED,1);
            }
            return;
        }
    }
    // 遮蔽 (手前の物体に隠れていないか) を CPU の遮蔽深度で調べる。内接球を渡さないので検査だけで、深度へは描き込まない。
    // GPU の Hi-Z に遮蔽を任せたセットを数えるときは、ここで判定しない (Hi-Z の結果は CPU で見積もれない)。
    if (m_placementOcclusion && !m_placementOcclusion->TestAndRaster({sphere.x,sphere.y,sphere.z}, radius)) {
        if (m_countStatistics) {
            ++m_out.stats.occlusionCulled;
        }
        return;
    }
    // LOD を決める。LOD は、画面での高さと、植生の区画内の順位と、影の最小 LOD から決める。
    const float height=LodScreenHeight(m_view,sphere);
    const uint32_t lod=VegetationLod(m_view,CpuLod(m_view,height),rank,minimumLod);
    // 境目の近くと描画距離の端では、選んだ LOD を一部の画素だけに描く。それ以外は全画素に描く。
    const InstanceLodTransition transition=SelectLodTransition(m_view,lod,height,edgeDistance);
    if (transition.coverage==0 && !transition.blendsNext) {
        if (m_countStatistics) {
            CountRejected(m_out,VisibilityResult::DISTANCE_CULLED,1);
        }
        return;
    }
    ++m_counts.placements;
    if (transition.coverage==INSTANCE_FULL_COVERAGE) {
        DrawAt(lod,slot);
        return;
    }
    if (transition.coverage>0) {
        DrawAt(lod,PackVisibleInstance(slot,transition.coverage,false));
    }
    // 残りの画素を、1 段粗い LOD で埋める。詳細な側が 1 画素も残さないなら、粗い側を全画素に描く。
    if (transition.blendsNext) {
        DrawAt(lod+1u,PackVisibleInstance(slot,transition.coverage,transition.coverage>0));
    }
}

void InstanceCpuSelector::DrawAt(uint32_t lod, uint32_t visible)
{
    // 数えるだけのときは、その LOD の数を増やす。描くときは、その LOD の一覧に追加する。
    if (m_countOnly) {
        ++m_counts.drawn[lod];
        return;
    }
    m_visible[lod].push_back(visible);
}

void InstanceCpuSelector::SelectFromVegetationCells()
{
    // 植生の区画 (セル) ごとに、まとめて判定する方法。区画全体が視錐台・距離・遮蔽で外れれば、区画の配置を 1 つずつ見ずにまとめて除く。
    FBZZ_PROFILE_SCOPE("InstanceVisibility::VegetationCells");
    for (const auto& cell : m_source.vegetationCells) {
        const auto result=BoundsVisibility(cell.low,cell.high,m_view,m_frustum);
        if (result!=VisibilityResult::VISIBLE) {
            if (m_countStatistics) {
                CountRejected(m_out,result,static_cast<int>(cell.count));
            }
            continue;
        }
        if (IsVegetationCellOccluded(cell, m_view.culling.x, m_occlusion)) {
            if (m_countStatistics) {
                m_out.stats.occlusionCulled += static_cast<int>(cell.count);
            }
            continue;
        }
        // 見える区画の配置を 1 つずつ判定する。区画内の順位 (rank) は、LOD の詳細度の上限に使う。
        const auto* slots=m_source.vegetationSlots.data()+cell.first;
        AcceptPlacements(cell.count,true,[slots](uint32_t rank) { return slots[rank]; });
    }
    // 一覧を昇順にそろえる。描画順や処理が毎回同じになるようにするため。
    for (auto& ids : m_visible) {
        RestoreSlotOrder(ids,m_source.rows.size());
    }
}

void InstanceCpuSelector::SelectFromSpatialBounds()
{
    // 空間分割 (BVH: 境界の箱を木構造にしたもの) をたどって判定する方法。木の枝ごとに箱が見えるかを調べ、外れた枝は中身を調べない。
    m_source.PrepareSpatialBounds();
    const math::Vector3 padding{m_view.culling.x,m_view.culling.x,m_view.culling.x};
    // 枝 (ノード) を 1 つ調べる関数 (自分自身を呼ぶ再帰)。視錐台・距離で外れれば戻り、遮蔽されていても戻る。子があれば子を調べ、葉なら、含まれる配置を 1 つずつ判定する。
    const auto visit = [&](auto&& self,uint32_t index) -> void {
        const auto& node = m_source.spatialNodes[index];
        const auto result = BoundsVisibility(node.low,node.high,m_view,m_frustum);
        if (result != VisibilityResult::VISIBLE) {
            if (m_countStatistics) {
                CountRejected(m_out,result,int(node.count));
            }
            return;
        }
        if (m_placementOcclusion && !m_placementOcclusion->TestAabb(node.low - padding,node.high + padding)) {
            if (m_countStatistics) {
                m_out.stats.occlusionCulled += int(node.count);
            }
            return;
        }
        if (node.left) {
            self(self,node.left);
            self(self,node.right);
        }
        else {
            const auto* slots = m_source.spatialSlots.data() + node.first;
            AcceptPlacements(node.count,false,[slots](uint32_t index) { return slots[index]; });
        }
    };
    visit(visit,0);
    // 葉をたどった順は昇順ではないので、LOD ごとの一覧を昇順に直す。葉は各スロットを、1 つの LOD につき一度だけ列挙する。
    for (auto& ids : m_visible) {
        RestoreSlotOrder(ids,m_source.rows.size());
    }
}
} // namespace fbzz::renderer::instancing
