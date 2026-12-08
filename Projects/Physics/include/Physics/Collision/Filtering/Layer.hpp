/// @file    Layer.hpp
/// @brief   GameObject レイヤーマスクと衝突行列。
/// @author  Hasegawa Jin
/// @date    2026-05-23
#pragma once

#include <cstdint>

namespace fbzz {

using LayerMask = uint32_t;

/// @brief 0 から 31 の番号で表す衝突レイヤー。1 ビットが 1 レイヤーの LayerMask と対応し、BroadPhase のフィルタに使う。
struct Layer {
    static constexpr int Default       = 0; ///< 既定の衝突レイヤー番号。
    static constexpr int TransparentFX = 1; ///< 透明エフェクト用のレイヤー番号。
    static constexpr int IgnoreRaycast = 2; ///< レイへの応答を除外する用途のレイヤー番号。
    static constexpr int Water         = 4; ///< 水面に割り当てるレイヤー番号。
    static constexpr int UI            = 5; ///< UI に割り当てるレイヤー番号。
    static constexpr int Static        = 9; ///< 静的物体に割り当てるレイヤー番号。

    static constexpr LayerMask Everything = ~0u; ///< すべてのレイヤービットが立ったマスク。
    static constexpr LayerMask Nothing    = 0u; ///< どのレイヤーも含まないマスク。

    /// @brief レイヤー番号を 1 ビットのマスクへ変換する。
    /// @param[in] layer レイヤー番号。下位 5 ビットだけを使う（0〜31）。
    static LayerMask Mask(int layer) { return 1u << (layer & 31); }
    /// @brief マスクにレイヤーが含まれるかを返す。
    /// @param[in] mask 判定するマスク。
    /// @param[in] layer レイヤー番号。
    static bool Contains(LayerMask mask, int layer) { return (mask & Mask(layer)) != 0; }
};

/// @brief 衝突可否は対称行列として保持し、片側の変更で逆方向も同時に更新する。
struct LayerCollisionMatrix {
        bool data[32][32]; ///< レイヤー番号の組ごとに衝突を許すかを格納する表。

    /// @brief すべての組を衝突可能として初期化する。
    LayerCollisionMatrix()
    {
        for (int i = 0; i < 32; ++i) {
            for (int j = 0; j < 32; ++j) {
                data[i][j] = true;
            }
        }
    }

    /// @brief 2 つのレイヤーが衝突するかを返す。
    /// @param[in] a 一方のレイヤー番号。
    /// @param[in] b もう一方のレイヤー番号。
    bool CanCollide(int a, int b) const { return data[a & 31][b & 31]; }
    /// @brief 2 つのレイヤーの衝突可否を対称に設定する。
    /// @param[in] a 一方のレイヤー番号。
    /// @param[in] b もう一方のレイヤー番号。
    /// @param[in] value 衝突を許すなら true。
    void Set(int a, int b, bool value)
    {
        data[a & 31][b & 31] = value;
        data[b & 31][a & 31] = value;
    }
};

} // namespace fbzz
