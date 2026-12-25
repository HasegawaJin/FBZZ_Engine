/// @file    ClusterLightCulling.hpp
/// @brief   視錐台をクラスターに分ける定数と、ライトを振り分ける計算の記録。主ビューと、鏡などの面撮影が共有する。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#pragma once
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Frame/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>

namespace fbzz::renderer {

/// @brief ライトの振り分け 1 回が読む、視点ごとの資源。
struct ClusterLightCullView {
    ResourceHandle<ConstantBufferTag> cameraCB; ///< 振り分ける視点のカメラの行列 (PerFrameCB)。
    ResourceHandle<ConstantBufferTag> clusterCB; ///< 視錐台の分け方とライトの本数 (ClusterConstantsCB)。
    ResourceHandle<StructuredBufferTag> lights; ///< ライトの配列 (PunctualLightGPU)。
};

/// @brief 視錐台をクラスターに分ける定数を作る。ライトの供給方式と本数は、呼び出し側が書き足す。
/// @param[in] width 描画先の幅 [px]。
/// @param[in] height 描画先の高さ [px]。
/// @param[in] nearZ クラスターの範囲が始まる、カメラからの奥行き [m]。
/// @param[in] farZ クラスターの範囲が終わる、カメラからの奥行き [m]。nearZ より大きいこと。
/// @return 1 タイルの画素数と、奥行きをスライスの番号へ写す係数だけを埋めた定数。
[[nodiscard]] ClusterConstantsCB MakeClusterGridConstants(uint32_t width, uint32_t height, float nearZ, float farZ);

/// @brief 振り分けに要るシェーダーとバッファが、すべてそろっているか。
/// @param[in] cluster 振り分けのシェーダーと、結果を書くバッファ。
/// @param[in] view 振り分ける視点の資源。
[[nodiscard]] bool CanCullClusterLights(const ClusterLightResources& cluster, const ClusterLightCullView& view);

/// @brief 各クラスターへ届くライトの番号を clusterIndexBuffer へ書く計算を、1 回記録する。
/// @param[in] core 命令の記録先と、資源の管理器。
/// @param[in] cluster 振り分けのシェーダーと、結果を書くバッファ。
/// @param[in] view 振り分ける視点の資源。CanCullClusterLights が true であること。
/// @note 一覧のバッファは 1 枚だけで、次の振り分けが上書きする。一覧を読む描画は、次の振り分けより前に記録すること。
void RecordClusterLightCull(const ViewCore& core, const ClusterLightResources& cluster, const ClusterLightCullView& view);

} // namespace fbzz::renderer
