/// @file    TrailConstantsCB.hpp
/// @brief   トレイルの定数バッファ (TrailCB) と頂点。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>


namespace fbzz::renderer {


/// @note TrailVertex — Assets/Shaders/Material/Effects/Trail.hlsl の VS 入力と一致する CPU 頂点。
/// @note Trail ノード (TrailRenderPass) と per-particle Trail のリボン (ParticlePass) が共有する。
struct TrailVertex {
    math::Vector3 position;  ///< リボン頂点の位置 (ワールド空間 [m])。
    float         age;  ///< 頂点の経過時間 [s]。
    float         v;  ///< 帯の幅方向の UV 座標 V。
    float         u;  ///< 帯の長さ方向の UV 座標 U。
};
static_assert(sizeof(TrailVertex) == 24, "TrailVertex layout mismatch");

/// @note TrailCB — TrailConstants (cbuffer b2) の C++ ミラー。
/// @note colorStart / colorEnd はリニアで入れること。sRGB のまま渡すと HDR バッファへ
/// @note sRGB 値を書くことになり、ACES を通した後で色が淡く飛ぶ。
struct TrailCB {
    math::Vector4 colorStart;  ///< 尾の根元側の色 (リニア RGBA)。
    math::Vector4 colorEnd;  ///< 尾の先端側の色 (リニア RGBA)。
    float uvScrollSpeed = 0.0f;  ///< テクスチャ UV の流れる速さ。
    float uvTiling = 1.0f;  ///< テクスチャ UV のタイリング回数。
    float time = 0.0f;  ///< UV スクロールに使う時刻 [s]。
    /// @note bit0 = テクスチャが sRGB エンコード (シェーダー側でリニア化する)。
    std::uint32_t flags = 0;

    /// @note 多キー色 (TrailComponent::colorGradient)。gradientKeyCount = 0 で
    /// @note colorStart / colorEnd の 2 点へ落ちる。
    /// @note 頂点でなく CB に持つのは、TrailVertex が per-particle リボンと共有され
    /// @note 帯 1 本にしか要らない値を頂点数ぶん運ぶ理由が無いため。末尾に足すのは
    /// @note TrailCB を 0 初期化して sizeof で確保するパスが «キー無し» として素通りするため。
    math::Vector4 gradientColors[8]{}; ///< リニア化済み
    /// @note 8 個のキー時刻。float4 × 2 に詰めるのは、HLSL の cbuffer が float の配列を
    /// @note 1 要素 16 バイトへ膨らませるため (float times[8] は 128 バイトを食う)。
    math::Vector4 gradientTimes[8 / 4]{};
    std::uint32_t gradientKeyCount = 0;  ///< gradientColors の有効キー数。0 なら colorStart / colorEnd の 2 点で補間する。
    /// @note ParticleCurveInterpolation の値 (0=Linear / 1=Step / 2=Smooth)。
    std::uint32_t gradientInterpolation = 0;
    std::uint32_t _gradientPad[2]{}; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
/// @note Trail.hlsl の gTrailFlags と一致させること。
inline constexpr std::uint32_t kTrailFlagSrgbTexture = 1u;

static_assert(sizeof(TrailCB) == 224, "TrailCB layout mismatch");

}
