/// @file    OcclusionCuller.hpp
/// @brief   CPU ソフトウェアオクルージョンカリング。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/View/Camera.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <array>
#include <cstdint>
#include <span>

namespace fbzz::renderer {

/// @note 同じビュー内の CPU 深度を使い、過去フレームの可視性には依存しない。
class OcclusionCuller {
public:
    static constexpr int kWidth = 256; ///< CPU 遮蔽判定用の深度画像の幅（画素）。
    static constexpr int kHeight = 144; ///< CPU 遮蔽判定用の深度画像の高さ（画素）。
    static constexpr size_t kGpuRows = 9 + kWidth * kHeight / 4; ///< ビュー情報と 4 画素ずつ詰めた深度を GPU に送る行数。

    FBZZ_GRAPHICS_API OcclusionCuller();
    /// @note jitter は描画と同じ NDC オフセット。Reset ごとに過去の深度を破棄する。
    FBZZ_GRAPHICS_API void Reset(const Camera& cam, float jitterX = 0, float jitterY = 0);
    /// @note 同じインスタンスが別ビューで初期化された場合、準備済み CPU/GPU 遮蔽を失効させる。
    [[nodiscard]] uint64_t GetDepthResetCount() const { return m_depthResetCount; }
    /// @param[in] opaqueInteriorRadius 同じ中心の実形状内部に収まる球 [m]。不透明被覆が確定した呼び出しだけ正値を渡す。
    /// @note 外接球は検査だけに使い、遮蔽者は内接球の投影でセル全体を覆う領域だけ登録する。
    /// @return 不明・near 交差・数値不正は true。false は外接球全体が既存の不透明面に隠れる場合だけ。
    FBZZ_GRAPHICS_API bool TestAndRaster(const math::Vector3& worldCenter, float worldRadius,
        float opaqueInteriorRadius = 0);
    /// @note 頂点はワールド空間。near をまたぐ面・裏面は登録せず、セル全体の被覆と最遠深度だけを使う。
    FBZZ_GRAPHICS_API void RasterTriangle(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c);
    /// @note 共有対角線を持つ 2 面の凸投影だけを結合する。凹・折り返しは三角形単位へ戻す。
    FBZZ_GRAPHICS_API void RasterQuad(const math::Vector3& a, const math::Vector3& b,
        const math::Vector3& c, const math::Vector3& d);
    /// @brief 実際に描く静的メッシュの三角形で、セル全体が覆われる深度を登録する。
    /// @param[in] vertices インデックスが参照するワールド空間の頂点 [m]。
    /// @param[in] indices 描画順と同じ三角形の頂点番号。範囲外の添字を含む入力は登録しない。
    /// @param[in] doubleSided true のとき、両面描画と同じく両方の頂点順を扱う。
    FBZZ_GRAPHICS_API void RasterIndexedTriangles(std::span<const math::Vector3> vertices,
        std::span<const uint32_t> indices, bool doubleSided);
    /// @note 既存深度に隠れる箱を省き、選んだ面の頂点投影を共有する。mask は Z-/Z+/X-/X+/Y-/Y+ の順。
    FBZZ_GRAPHICS_API void RasterBox(const math::Vector3& low, const math::Vector3& high, uint8_t faceMask = 0x3f);
    /// @note ワールド AABB の全頂点で検査し、薄い水面を外接球へ膨らませない。near 交差・不正境界は可視。
    [[nodiscard]] FBZZ_GRAPHICS_API bool TestAabb(const math::Vector3& low, const math::Vector3& high) const;
    /// @note 同一ビューの GPU 検査用。先頭 8 行は view/projection、9 行目は near/far/寸法、以降は線形深度。
    FBZZ_GRAPHICS_API void CopyGpuRows(std::span<math::Vector4> rows) const;

private:
    bool RasterPolygon(std::span<const math::Vector3> vertices, bool doubleSided = false);
    float m_depth[kWidth * kHeight]; ///< 遮蔽側の形状をラスタライズした低解像度の深度画像。
    math::Matrix4 m_view; ///< 遮蔽物と描画候補を同じ視点へ変換するビュー行列。
    math::Matrix4 m_proj; ///< 遮蔽判定用の画面座標を求める射影行列。
    float m_nearZ = 0.1f; ///< この判定に使うビューの近クリップ距離。
    float m_farZ = 1000.0f; ///< この判定に使うビューの遠クリップ距離。
    bool m_orthographic = false; ///< 正射影の深度として判定するか。
    bool m_valid = false; ///< 現在のビューで遮蔽判定を行えるか。
    bool m_hasDepth = false; ///< 深度画像に遮蔽側の形状が既に書き込まれているか。
    uint64_t m_depthResetCount = 0; ///< 深度のリセットを GPU 側のコピーに伝える世代番号。
};

} // namespace fbzz::renderer
