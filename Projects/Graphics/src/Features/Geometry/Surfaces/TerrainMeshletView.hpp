/// @file    TerrainMeshletView.hpp
/// @brief   地形のメッシュシェーダー描画 (メッシュレット) の視点ごとの定数と、描画呼び出しへの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <array>
#include <cstddef>
#include <cstdint>

namespace fbzz::renderer {

class ResourceManager;

constexpr uint32_t kTerrainMeshletVertexStride = 44;
constexpr uint32_t kTerrainMeshletMaximumGroups = 65535;

/// @brief メッシュシェーダーが視点ごとに読む定数。HLSL の cbuffer と同じ 128 バイト。
struct TerrainMeshletConstants {
    std::array<math::Vector4, math::Frustum::PLANE_COUNT> frustumPlanes{}; ///< ローカル空間の視錐台の面 (法線 xyz と距離 w)。
    /// @note Group count comes from the exact patch blob. The shader limit keeps these constants reusable within a view.
    uint32_t meshletCount = kTerrainMeshletMaximumGroups; ///< 描くメッシュレットグループ数の上限。
    uint32_t vertexStride = kTerrainMeshletVertexStride; ///< 頂点バッファの 1 頂点のバイト数。
    uint32_t positionOffset = 0; ///< 頂点内の位置の先頭バイト位置。
    uint32_t cullingEnabled = 1; ///< メッシュレット単位の視錐台・背面カリングを行うなら 1。
    math::Vector4 localEye{}; ///< ローカル空間の視点 (xyz) と投影の種類 (w: 1 透視、2 正射、0 背面カリングを使えない)。
};
static_assert(offsetof(TerrainMeshletConstants, localEye) == 112);
static_assert(sizeof(TerrainMeshletConstants) == 128);

/// @brief 地形 1 枚 (1 ビュー) 分のメッシュレット描画の状態。パッチごとに Bind を呼んで描画呼び出しを書き換える。
/// @note 既定構築した状態は無効で、Bind は常に false を返す (メッシュシェーダー経路を使わない)。
class TerrainMeshletView {
public:
    /// @brief 描画がメッシュシェーダー経路を使うか。
    /// @param[in] visibility 描画設定と GPU の能力を持つパスの文脈。
    [[nodiscard]] static bool IsSupported(const ViewVisibility& visibility);

    /// @brief 地形 1 枚・1 ビュー分の視点定数を組み立てる。
    /// @param[in] shader メッシュシェーダー。無効なら無効な状態を返す。
    /// @param[in] frustum 可視判定に使う視錐台 (ワールド空間)。
    /// @param[in] world 地形のワールド行列。平行移動だけのアフィン変換でなければ無効な状態を返す。
    /// @param[in] viewProjection 実際の描画に使うビュー射影行列。
    /// @return 視点定数。入力が使えない場合は無効な状態。
    [[nodiscard]] static TerrainMeshletView Make(ResourceHandle<ShaderTag> shader, const math::Frustum& frustum,
        const math::Matrix4& world, const math::Matrix4& viewProjection);

    /// @brief パッチの描画呼び出しをメッシュシェーダー描画へ書き換える。
    /// @param[in,out] resources メッシュレットと定数バッファの作成先。
    /// @param[in,out] call 通常の索引描画として組んだ描画呼び出し。成功したときだけ書き換える。
    /// @return 書き換えたなら true。メッシュレットを使えないパッチは false で、call は変わらない。
    [[nodiscard]] bool Bind(ResourceManager& resources, DrawCall& call);

private:
    TerrainMeshletConstants m_constants; ///< 視点ごとの定数の中身。
    ResourceHandle<ShaderTag> m_shader; ///< メッシュシェーダー。無効なら状態全体が無効。
    ResourceHandle<ConstantBufferTag> m_constantsHandle; ///< m_constants を転送した定数バッファ。最初の Bind で作って以後再利用する。
};

} // namespace fbzz::renderer
