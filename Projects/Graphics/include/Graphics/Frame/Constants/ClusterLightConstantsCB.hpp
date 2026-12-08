/// @file    ClusterLightConstantsCB.hpp
/// @brief   クラスタ化ライティングの定数 (ClusterConstantsCB・PunctualLightGPU・グリッド寸法)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>


namespace fbzz::renderer {


/// @note LAYOUT: Assets/Shaders/Common/ClusterConstants.hlsli と完全に一致させること。
/// @note 片方だけ変えるとライトが黙って別の位置・別の色で評価される。

/// @note グリッドは解像度非依存の固定分割。
/// @note 画面ピクセル数からタイル数を決めると、ビューポートをリサイズするたびに
/// @note クラスタバッファを作り直すことになる。固定分割なら確保は起動時 1 回で済む。
inline constexpr uint32_t kClusterGridX = 32;
inline constexpr uint32_t kClusterGridY = 18;
inline constexpr uint32_t kClusterGridZ = 24;
inline constexpr uint32_t kClusterCount = kClusterGridX * kClusterGridY * kClusterGridZ;

/// @note 1 クラスタが保持できるライト数。あふれた分はライト番号の昇順で切り捨てる (決定的)。
/// @note 屋内で range が部屋と同程度のライトを数十本置くと 32 では足りず、番号の大きい
/// @note ライトが黙って消え、境界では出入りが点滅して見える。詳細は HLSL 側の comment。
inline constexpr uint32_t kMaxLightsPerCluster = 64;
/// @note クラスタ 1 個分の uint 数。先頭がライト数、続けてライト番号が並ぶ。
inline constexpr uint32_t kClusterStride = kMaxLightsPerCluster + 1;
/// @note 点光源 + スポットを統合した配列の上限 (従来は点 8 / スポット 4 だった)。
inline constexpr uint32_t kMaxPunctualLights = 1024;
inline constexpr uint32_t MANY_LIGHT_POOL_SIZE = 32;

/// @note ライト供給モード。ClusterConstants.hlsli の FBZZ_LIGHT_MODE_* と一致させること。
/// @note cbuffer 未束縛のパスは中身が全ゼロで読まれるため 0 = Legacy にしておくと、
/// @note b9 と t29/t30 を渡していない既存パスは 1 ビットも変わらず動く。
enum class ClusterLightMode : uint32_t {
    Legacy    = 0, ///< b3 の固定長 cbuffer (点 8 / スポット 4)
    Linear    = 1, ///< StructuredBuffer を全数走査 (カリング無効・A/B 検証用)
    Clustered = 2, ///< クラスタが持つライトだけ走査
    SAMPLED   = 3, ///< 重要度に基づく固定プールから確率補正付きで評価する。
};

[[nodiscard]] constexpr bool UsesClusterLightIndices(ClusterLightMode mode)
{
    return mode == ClusterLightMode::Clustered || mode == ClusterLightMode::SAMPLED;
}

/// @note PunctualLightGPU::type。ClusterConstants.hlsli の FBZZ_LIGHT_TYPE_* と一致させること。
enum class PunctualLightType : uint32_t {
    Point = 0,
    Spot  = 1,
    /// @note 矩形の面光源。position が面の中心、direction が面の法線、tangent / bitangent が
    /// @note 面内の軸で、halfWidth / halfHeight がその半寸法。
    Area  = 2,
    /// @note 球の光源。position が中心、halfWidth が半径。
    Sphere = 3,
    /// @note カプセルの光源 (蛍光灯・ネオン管)。tangent が軸、halfWidth が半径、
    /// @note halfHeight が軸方向の半長。
    Tube   = 4,
};

/// @note 点光源 / スポット / 面光源を統合した 1 本ぶん (96 bytes)。
/// @note 統合するとインデックス空間が 1 本になり、カリング CS も PS も 1 重ループで済む。
/// @note shadowIndex / cookieIndex は punctualShadowVP / lightCookieVP の何番目か。-1 で無効。
/// @note 番号で参照するので、ライト 256 本に対し影は 16 本まで、という配分が CB を太らせない。
struct PunctualLightGPU {
    math::Vector3 position;    ///< 光源中心のワールド座標。
    float range;               ///< 光が届く範囲。クラスター選別と距離減衰に使う。
    math::Vector3 color;       ///< 照明計算に使う RGB 光源色。
    float intensity;           ///< 光源色に適用する強度。
    math::Vector3 direction;   ///< スポットや指向性を持つ面光源が向く方向。
    float innerCos;            ///< スポットが最大強度になる内側半角の余弦。
    float outerCos;            ///< スポットの寄与が消える外側半角の余弦。
    uint32_t type;             ///< シェーダーが光源形状を選ぶ PunctualLightType の値。
    int32_t shadowIndex = -1;  ///< 影の投影を引く添字。-1 は影を参照しない。
    int32_t cookieIndex = -1;  ///< クッキーの投影を引く添字。-1 はクッキーを参照しない。
    math::Vector3 tangent;     ///< 面の幅方向、またはチューブの長手方向のワールド軸。
    float halfWidth;           ///< 面の半幅、球・チューブでは半径。
    math::Vector3 bitangent;   ///< 面光源の高さ方向のワールド軸。
    float halfHeight;          ///< 面の半高、チューブでは軸方向の半長。
};
static_assert(sizeof(PunctualLightGPU) == 96,
    "PunctualLightGPU must match PunctualLight in Common/ClusterConstants.hlsli (96 bytes)");

struct ClusterConstantsCB {
    /// @note 1 クラスタが覆う画面上のピクセル数 = screenSize / (GridX, GridY)。
    /// @note CPU 側で割るのは、マテリアルパスが PostProcConstants (b5) を束縛せず
    /// @note シェーダー側で screenSize を参照できないため。
    float    clusterTilePx[2];
    float    clusterSliceScale;  ///< 視点深度からスライス番号を求める対数式の係数 (傾き)。
    float    clusterSliceBias;  ///< 視点深度からスライス番号を求める対数式の係数 (切片)。
    uint32_t clusterLightMode;   ///< ClusterLightMode
    uint32_t punctualLightCount;  ///< クラスタ割り当て対象の点光源系ライトの数。
    uint32_t clusterDebugMode;   ///< 0=通常, 1=クラスタあたりライト数のヒートマップ
    /// @note 下位 6 ビットは評価する光源数の上限 (1〜32)、上位ビットは時間方向サンプリングのシード。0 なら全数を評価する。
    uint32_t manyLightControl = 0;
};
static_assert(sizeof(ClusterConstantsCB) == 32,
    "ClusterConstantsCB must match ClusterConstants in Common/ClusterConstants.hlsli (32 bytes)");

}
