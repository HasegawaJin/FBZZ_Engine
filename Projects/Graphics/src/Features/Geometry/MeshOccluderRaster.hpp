/// @file    MeshOccluderRaster.hpp
/// @brief   静的メッシュの遮蔽物 (オクルーダー) を CPU の深度バッファへ描く処理のうち、ビューの遮蔽準備が使う部分の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "RenderScenePassHelpers.hpp"

#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>

namespace fbzz::renderer::occluder_detail {


/// @brief 1 つのビューで、通常メッシュから遮蔽物として検査する三角形数の上限。超えた分は読み取らず、処理時間が際限なく増えないようにする。
constexpr size_t MESH_OCCLUDER_TRIANGLE_BUDGET = 100000;

/// @brief 遮蔽物のメッシュを読み取るときの作業用配列をまとめた構造体。ビュー内で使い回し、物ごとにメモリを確保し直さないようにする。
struct OccluderMeshScratch {
    std::vector<Vertex> vertices; ///< 通常描画用の頂点バッファからコピーしたローカル頂点。
    std::vector<uint32_t> indices; ///< 通常描画用のインデックスバッファからコピーした三角形の添字。
    std::vector<math::Vector3> worldPositions; ///< この遮蔽物のワールド空間へ変換した頂点 [m]。
    float projectionScaleY = 0.0f; ///< 判定ビューの射影行列がビュー空間の Y に掛ける係数の絶対値。
    size_t remainingTriangles = MESH_OCCLUDER_TRIANGLE_BUDGET; ///< このビューで通常メッシュから検査できる残り三角形数。
};

/// @brief 遮蔽の準備をした時点の判定ビュー・カリング設定・描画設定を、照合用の語列へ写す。
/// @param[in] view このビューの可視性の部品の束。
/// @return 96 語の照合用の値。IsViewOcclusionCurrent が準備時の値と比べる。
std::array<uint32_t, 96> CaptureOcclusionView(const ViewVisibility& view);

/// @brief このメッシュ項目の材質が、遮蔽の深度を作る対象として使えるか。
/// @param[in] visibility このビューの可視性の部品の束。
/// @param[in] item 調べるメッシュ項目。
/// @return 使える材質なら材質への参照。使えなければ nullptr。
const RenderMaterial* MeshOcclusionMaterial(const ViewVisibility& visibility, const RenderMeshItem& item);

/// @brief このメッシュ項目が、クラスター LOD の GBuffer 経路 (深度は別の処理が作る) で描かれるか。
/// @param[in] visibility このビューの可視性の部品の束。
/// @param[in] object 項目を持つ物。
/// @param[in] item 調べるメッシュ項目。
bool UsesClusteredDepth(const ViewVisibility& visibility, const RenderObject& object, const RenderMeshItem& item);

/// @brief 内接球のない静的メッシュから、CPU の色パスが描く面の深度を登録する。
void RasterMeshOccluder(const ViewVisibility& visibility, const RenderObject& object, const RenderMeshItem& item,
    const WorldBounds& bounds, ResourceHandle<ShaderTag> shader, OccluderMeshScratch& scratch);

} // namespace fbzz::renderer::occluder_detail
