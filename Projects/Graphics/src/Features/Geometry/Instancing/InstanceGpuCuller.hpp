/// @file    InstanceGpuCuller.hpp
/// @brief   配置物の GPU カリング。ビューごとの可視 ID・間接描画引数のバッファを用意し、カリングの Dispatch を組み立てる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceResidentSet.hpp"
#include "InstanceShadowBatch.hpp"
#include "InstanceViewData.hpp"
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace fbzz::renderer {
struct RenderPassOutputs;
} // namespace fbzz::renderer

namespace fbzz::renderer::instancing {
/// @brief PrepareBuffers の任意の入出力。
struct CullExtras {
    VegetationCandidates* candidateCounts = nullptr; ///< 植生の区画で数えた候補数の受け取り先。nullptr なら受け取らない。
    const OcclusionCuller* occlusion = nullptr; ///< CPU 遮蔽の判定器。区画単位の除外に使う。nullptr なら使わない。
};

/// @brief カラービューの深度階層と、それを作ったシーン・ビューの情報。
struct HiZSource {
    const GpuHiZ* hierarchy = nullptr; ///< 現在のカラービューの深度階層。使えなければ nullptr。
    const RenderInputs* scene = nullptr; ///< 階層を作ったシーン。階層が同じシーンのものか確かめる。
    const math::Matrix4& viewProjection; ///< 階層を作ったビューのワールドからクリップ空間への変換。
};

/// @brief 1 つのビュー文脈で、配置セットの GPU カリング (InstanceLodCull.cs.hlsl) を用意する。
/// @note 部品の束と InstanceResources は呼び出しの間だけ借用する。バッファは資源フレームの間だけ貸し出される。
class InstanceGpuCuller {
public:
    /// @param[in] visibility 資源・設定・遮蔽データを読む部品の束。
    /// @param[in,out] out 遮蔽の行バッファ (occlusionGpuRows) を作って置く出力。
    /// @param[in,out] cache 可視 ID・引数・ビューのバッファの貸し出し元と、カリング用シェーダー。
    InstanceGpuCuller(const ViewVisibility& visibility, RenderPassOutputs& out, InstanceResources& cache)
        : m_visibility(visibility), m_resources(visibility.core.Resources()), m_out(out), m_cache(cache) {}

    /// @brief この配置元を GPU でカリングしてよいか調べる。
    /// @param[in] input 描画入力。全部品が G-buffer 対応であること。
    /// @param[in] source 常駐 GPU バッファを持つ配置元。
    /// @param[in] slotCount 判定する配置スロット数。小さい集合は CPU の可視 ID のほうが速いので除く。
    /// @return GPU で用意してよければ true。
    [[nodiscard]] bool CanPrepare(const RenderInstanceInput& input,const InstanceSource& source,uint32_t slotCount) const;

    /// @brief 視錐台の列に対する可視 ID・間接描画引数・ビュー入力のバッファを用意し、カリングの命令を返す。
    /// @param[in] input 描画入力。
    /// @param[in,out] source 配置元。植生の区画があれば GPU 側の区画表を作る。
    /// @param[in,out] view ビュー入力。植生の区画数や候補数で counts / vegetation を更新する。
    /// @param[in] frusta ビューごとの視錐台。
    /// @param[in] shader 実行するカリング用シェーダー。
    /// @param[in] extras 植生の候補数の受け取り先と、CPU 遮蔽の判定器 (どちらも省略可)。
    /// @return 実行する命令。バッファを確保できない、または候補が無ければ空。
    [[nodiscard]] std::optional<ComputeCall> PrepareBuffers(const RenderInstanceInput& input,InstanceSource& source,
        InstanceView& view,std::span<const math::Frustum> frusta,ResourceHandle<ShaderTag> shader,
        const CullExtras& extras={});

    /// @brief カメラまたは単一ライトのビューに対し、Hi-Z または遮蔽行を束ねたカリングの命令を用意する。
    /// @param[in] input 描画入力。
    /// @param[in,out] source 配置元。
    /// @param[in] view ビュー入力 (値渡し。Hi-Z や遮蔽の有効化はこのコピーに書く)。
    /// @param[in] frustum ビューの視錐台。
    /// @param[in] hiz 現在のカラービューの深度階層と、それを作ったシーン・ビューの変換。
    /// @param[out] candidateCounts 植生の区画で数えた候補数。
    /// @return 実行する命令。GPU で処理できなければ空。
    [[nodiscard]] std::optional<ComputeCall> Prepare(const RenderInstanceInput& input,InstanceSource& source,
        InstanceView view,const math::Frustum& frustum,const HiZSource& hiz,VegetationCandidates& candidateCounts);

    /// @brief 影ビューの深度階層をカリング命令とビュー入力へ束縛する。階層が無効なら何もしない。
    /// @param[in,out] view 階層の寸法・投影・影の領域を書き込むビュー入力。
    /// @param[in] light 影ビュー。
    /// @param[in,out] compute 階層の深度バッファを束縛する命令。
    static void BindShadowHiZ(InstanceView& view,const InstanceShadowView& light,ComputeCall& compute);

private:
    /// @brief 深度階層が、今のビュー (画面サイズ・シーン・遮蔽データ) でまだ使えるか。
    [[nodiscard]] bool IsHiZCurrent(const HiZSource& hiz) const;
    /// @brief 遮蔽の方法 (Hi-Z か CPU の遮蔽データ) をカリング命令とビュー入力へ束縛する。続行できなければ false。
    [[nodiscard]] bool BindOcclusion(ComputeCall& compute,InstanceView& view,const HiZSource& hiz,bool useHiZ);
    /// @brief 植生の区画を視錐台・距離・遮蔽で選別し、可視な区画の Dispatch 引数を parameters へ追加する。
    /// @param[in] source 区画を持つ配置元。
    /// @param[in] view ビュー入力。
    /// @param[in] frusta 判定に使う視錐台の列。
    /// @param[in,out] parameters 先頭に部品の LOD、続いて区画ごとの (先頭, 個数, 順位) を並べる配列。
    /// @param[in] occlusion CPU 遮蔽の判定器。nullptr なら使わない。
    /// @return 区画単位で数えた候補数の内訳。
    [[nodiscard]] static VegetationCandidates PrepareVegetationDispatch(const InstanceSource& source,const InstanceView& view,
        std::span<const math::Frustum> frusta,std::vector<uint32_t>& parameters,const OcclusionCuller* occlusion);

    ViewVisibility m_visibility; ///< 資源・設定・遮蔽データを読む部品の束。
    ResourceManager& m_resources; ///< m_visibility の資源の管理器 (毎回引かないための別名)。
    RenderPassOutputs& m_out; ///< 遮蔽の行バッファを置く出力。
    InstanceResources& m_cache; ///< バッファの貸し出し元とカリング用シェーダー。
};
} // namespace fbzz::renderer::instancing
