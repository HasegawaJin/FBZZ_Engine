/// @file    InstanceSetSubmitter.hpp
/// @brief   配置物 1 セットの描画の送信。CPU か GPU の可視結果を受け取り、部品ごとの DrawCall を組み立てて送る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceCpuSelector.hpp"
#include "InstancePassPlan.hpp"
#include "InstanceResidentSet.hpp"
#include "InstanceViewData.hpp"
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <array>
#include <cstdint>

namespace fbzz::renderer {
struct DrawCall;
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
    /// @param[in] parts このビューの描画先・設定・環境・資源を読む部品の束。
    /// @param[in,out] cache 現在の資源世代のインスタンスキャッシュ。
    /// @param[in] plan この送信の間有効な描画方針。
    /// @param[in] frustum カメラまたはライトの視錐台。
    /// @param[in] countStatistics 主描画ビューの可視性統計を加算するか。
    InstanceSetSubmitter(const GeometryDrawParts& parts, RenderPassOutputs& out, InstanceResources& cache, const InstancePassPlan& plan,
        const math::Frustum& frustum, bool countStatistics)
        : m_parts(parts), m_resources(parts.visibility.core.Resources()), m_out(out), m_cache(cache), m_plan(plan), m_frustum(frustum), m_countStatistics(countStatistics)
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

    /// @brief このパスで部品を描くべきかを返す。不透明・標準材質・LOD・可視配置の有無で絞る。
    /// @param[in] set このセットの共有値。
    /// @param[in] part 判定する部品。
    /// @return 描くなら true。
    [[nodiscard]] bool ShouldDrawPart(const SetDraw& set, const RenderInstancePart& part) const;

    /// @brief 部品の基本の DrawCall (メッシュ・PSO・定数・材質のテクスチャ・常駐シェーダー) を組み立てる。
    /// @param[in] set このセットの共有値。ワイヤーフレーム表示の種別を使う。
    /// @param[in] part 描く部品。
    /// @return 組み立てた DrawCall。インスタンスの設定は含まない。
    [[nodiscard]] DrawCall MakeBaseDraw(const SetDraw& set, const RenderInstancePart& part) const;

    /// @brief Forward 系のパスで、材質専用のシェーダーと、ライト・影・IBL の束縛を足す。
    /// @param[in,out] draw 束縛を足す DrawCall。
    /// @param[in] part 描く部品。
    void BindForwardInputs(DrawCall& draw, const RenderInstancePart& part) const;

    /// @brief 撮影のパスで、撮影用の影と IBL の束縛へ差し替える。
    /// @param[in,out] draw 束縛を差し替える DrawCall。
    void BindCaptureInputs(DrawCall& draw) const;

    /// @brief GPU 側の配置のバッファーで描ける場合に、インスタンス描画の設定を draw へ書く。
    /// @param[in] set このセットの共有値。
    /// @param[in] part 描く部品。
    /// @param[in] partIndex input.parts の添字。
    /// @param[in,out] draw 設定を書く DrawCall。
    /// @return インスタンス描画にできたら true。
    [[nodiscard]] bool BindInstancing(const SetDraw& set, const RenderInstancePart& part, uint32_t partIndex, DrawCall& draw) const;

    /// @brief クラスター LOD のメッシュとして描ける部品を、メッシュシェーダー経路で送る。
    /// @param[in] set このセットの共有値。
    /// @param[in] part 描く部品。
    /// @param[in] partIndex input.parts の添字。
    /// @param[in] draw 組み立て済みの DrawCall。
    /// @param[in] instanced インスタンス描画にできたか。
    /// @return 送り終えたら true。false なら通常の経路で送る。
    [[nodiscard]] bool TrySubmitClusterPart(const SetDraw& set, const RenderInstancePart& part, uint32_t partIndex,
        const DrawCall& draw, bool instanced) const;

    /// @brief インスタンス描画が使えない部品を、見える配置ごとに個別の DrawCall で送る。
    /// @param[in] set このセットの共有値。
    /// @param[in] part 描く部品。
    /// @param[in,out] draw 組み立て済みの DrawCall。個別描画用のシェーダーへ差し替える。
    void SubmitIndividually(const SetDraw& set, const RenderInstancePart& part, DrawCall& draw) const;

    GeometryDrawParts m_parts; ///< このビューの描画先・設定・環境・資源を読む部品の束。
    ResourceManager& m_resources; ///< m_parts の資源の管理器 (毎回引かないための別名)。
    RenderPassOutputs& m_out; ///< 統計と提出数の書き込み先。
    InstanceResources& m_cache; ///< 現在の資源世代のインスタンスキャッシュ。
    const InstancePassPlan& m_plan; ///< この送信の間有効な描画方針。
    const math::Frustum& m_frustum; ///< カメラまたはライトの視錐台。
    bool m_countStatistics; ///< 主描画ビューの可視性統計を加算するか。
};
} // namespace fbzz::renderer::instancing
