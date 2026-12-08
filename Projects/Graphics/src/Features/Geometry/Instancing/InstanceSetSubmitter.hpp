/// @file    InstanceSetSubmitter.hpp
/// @brief   配置物 1 セットの描画の送信。CPU か GPU の可視結果を受け取り、部品ごとの DrawCall を組み立てて送る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceCpuSelector.hpp"
#include "InstancePassPlan.hpp"
#include "InstanceResidentSet.hpp"
#include "InstanceViewData.hpp"
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <array>
#include <cstdint>

namespace fbzz::renderer {
struct RenderPassContext;
} // namespace fbzz::renderer

namespace fbzz::renderer::instancing {
/// @brief GPU のカリング結果 (可視 ID と間接描画引数) と、その植生候補の内訳。
struct InstanceSetSelection {
    ResourceHandle<StructuredBufferTag> ids,arguments;  ///< 可視配置の ID と間接引数のバッファ。
    uint32_t firstArgument=0;  ///< 間接引数の先頭の番号。
    VegetationCandidates vegetation;  ///< 植生の候補数の内訳。
};

/// @brief 配置物 1 セットを、1 つの描画パス (G-buffer・Forward・影・選択・速度・撮影) へ送る。
/// @note 可視結果が GPU のカリングなら間接描画、CPU の判定なら可視 ID または個別描画で送る。
/// @note クラスターメッシュ (葉の揺れを持つ LOD 付きメッシュ) はメッシュシェーダー経路で送る。
class InstanceSetSubmitter {
public:
    /// @param[in,out] ctx このビューの描画先と設定。
    /// @param[in,out] cache 現在の資源世代のインスタンスキャッシュ。
    /// @param[in] plan この送信の間有効な描画方針。
    /// @param[in] frustum カメラまたはライトの視錐台。
    /// @param[in] countStatistics 主描画ビューの可視性統計を加算するか。
    InstanceSetSubmitter(RenderPassContext& ctx, InstanceResources& cache, const InstancePassPlan& plan,
        const math::Frustum& frustum, bool countStatistics)
        : m_ctx(ctx), m_cache(cache), m_plan(plan), m_frustum(frustum), m_countStatistics(countStatistics)
    {
    }

    /// @brief 配置セットを描く。
    /// @param[in] input 描画する配置セット。
    /// @param[in,out] source 常駐データ。CPU 判定のとき遮蔽用の境界階層を作ることがある。
    /// @param[in] view このセットのビュー入力。
    /// @param[in] selection GPU のカリング結果。nullptr なら CPU で可視判定する。
    /// @param[in,out] occlusion CPU 判定で使う遮蔽判定器。GPU のカリング結果があるときは使わない。
    void Submit(const RenderInstanceInput& input, InstanceSource& source, const InstanceView& view,
        const InstanceSetSelection* selection, OcclusionCuller* occlusion) const;

private:
    /// @brief 1 セットの送信中に部品間で共有する値。
    struct SetDraw {
        const RenderInstanceInput& input; ///< 描画する配置セット。
        InstanceSource& source; ///< 常駐データ。
        const InstanceView& view; ///< このセットのビュー入力。
        const InstanceSetSelection* selection; ///< GPU のカリング結果。CPU 判定なら nullptr。
        const InstanceCpuSelector::VisibleSlots& visible; ///< CPU 判定で見えた LOD 別のスロット。
        const std::array<ResourceHandle<StructuredBufferTag>, 4>& cpuIds; ///< LOD 別の可視 ID バッファ。
        uint32_t firstPossibleLod; ///< 影の投影サイズから決まる、描いてよい最も詳細な LOD 番号。
        float cardWireframe; ///< ワイヤーフレーム表示のとき、オブジェクト定数へ入れる表示種別。
    };

    /// @brief 部品 1 つぶんの DrawCall を組み立てて送る。
    /// @param[in] set このセットの共有値。
    /// @param[in] partIndex input.parts の添字。
    void DrawPart(const SetDraw& set, uint32_t partIndex) const;

    RenderPassContext& m_ctx; ///< このビューの描画先と設定。
    InstanceResources& m_cache; ///< 現在の資源世代のインスタンスキャッシュ。
    const InstancePassPlan& m_plan; ///< この送信の間有効な描画方針。
    const math::Frustum& m_frustum; ///< カメラまたはライトの視錐台。
    bool m_countStatistics; ///< 主描画ビューの可視性統計を加算するか。
};
} // namespace fbzz::renderer::instancing
