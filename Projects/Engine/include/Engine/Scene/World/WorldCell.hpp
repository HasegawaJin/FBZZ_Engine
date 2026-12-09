/// @file    WorldCell.hpp
/// @brief   ワールド空間で共有するセル座標と決定的な生成キー。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Engine/Api.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <string>

namespace fbzz::scene {

/// @note 制作時の配置セルが使うワールド XZ の寸法。ストリーミングセルとは独立する。
inline constexpr float VEGETATION_BUDGET_CELL_SIZE = 128.0f;

/// @brief ワールド XZ 平面のセル座標。
struct WorldCellId {
    int32_t x = 0; ///< セルの X 方向の添字。
    int32_t z = 0; ///< セルの Z 方向の添字。
    /// @brief x と z が同じなら等しい。
    bool operator==(const WorldCellId&) const = default;
    /// @brief Z、X の順に並べる。
    bool operator<(const WorldCellId& other) const { return z == other.z ? x < other.x : z < other.z; }
};

/// @brief セルを並べる格子。
struct WorldCellGrid {
    math::Vector3 origin{}; ///< 格子の原点 (ワールド空間 [m])。
    float cellSize = 256.0f; ///< セル 1 辺の長さ [m]。1 以上 65536 以下。
};

/// @brief セルの XZ 範囲 (ワールド空間 [m])。
struct WorldCellBounds {
    math::Vector3 min{}; ///< 最小の角。
    math::Vector3 max{}; ///< 最大の角。
};

/// @note セルの所有範囲は XZ の半開区間。Y は所属判定に使わない。
[[nodiscard]] FBZZ_ENGINE_API bool ValidateWorldCellGrid(const WorldCellGrid& grid, std::string& diagnostic);
/// @brief ワールド位置が属するセルを求める。
/// @param[in] grid セル格子。
/// @param[in] worldPosition ワールド空間の位置 [m]。
/// @param[out] out 属するセル。失敗時は未変更。
/// @return 位置とグリッドが有効なら true。
[[nodiscard]] FBZZ_ENGINE_API bool TryLocateWorldCell(const WorldCellGrid& grid, const math::Vector3& worldPosition, WorldCellId& out);
/// @brief セルの原点を返す。
/// @param[in] grid セル格子。
/// @param[in] id セル。
/// @return セルの最小の角 (ワールド空間 [m])。
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 WorldCellOrigin(const WorldCellGrid& grid, WorldCellId id);
/// @brief セルの XZ 範囲を返す。
/// @param[in] grid セル格子。
/// @param[in] id セル。
[[nodiscard]] FBZZ_ENGINE_API WorldCellBounds WorldCellFootprint(const WorldCellGrid& grid, WorldCellId id);
/// @brief セルの範囲から位置までの XZ 距離を返す。
/// @param[in] grid セル格子。
/// @param[in] id セル。
/// @param[in] source 測る位置 (ワールド空間 [m])。
/// @return 位置がセル内なら 0、外ならセル範囲までの距離 [m]。
[[nodiscard]] FBZZ_ENGINE_API float WorldCellDistanceXZ(const WorldCellGrid& grid, WorldCellId id, const math::Vector3& source);
/// @note 固定の整数ハッシュを用い、標準ライブラリの分布の実装差を避ける。
[[nodiscard]] FBZZ_ENGINE_API uint64_t WorldCellSeed(uint64_t seed, WorldCellId id, uint64_t stream = 0);
/// @brief セルの名前 (決定的な文字列) を返す。
/// @param[in] id セル。
[[nodiscard]] FBZZ_ENGINE_API std::string WorldCellName(WorldCellId id);

}
