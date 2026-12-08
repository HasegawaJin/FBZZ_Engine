/// @file    PunctualShadowConstantsCB.hpp
/// @brief   点光源・スポットの影と Cookie の定数バッファ (b12) と、そのタイル 1 枚ぶんの描画情報。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <string>


namespace fbzz::renderer {


/// @note シャドウを持てる Spot / Point の合計タイル数。Spot は 1 枚、Point はキューブ 6 面。
/// @note LAYOUT: PunctualShadowConstants.hlsli の FBZZ_MAX_PUNCTUAL_SHADOWS と一致させること。
inline constexpr int kMaxPunctualShadows = 16;
/// @note Cookie アトラスのタイル数。FBZZ_MAX_LIGHT_COOKIES と一致させること。
inline constexpr int kMaxLightCookies = 8;
/// @note Cookie アトラスの寸法。4 列 x 2 行 = kMaxLightCookies タイル。
/// @note 8 タイルをちょうど埋める比が 4:2 なので、正方形にすると半分が未使用のまま常駐する。
inline constexpr uint32_t kLightCookieTileSize    = 512u;
inline constexpr uint32_t kLightCookieAtlasCols   = 4u;
inline constexpr uint32_t kLightCookieAtlasRows   = 2u;
inline constexpr uint32_t kLightCookieAtlasWidth  = kLightCookieTileSize * kLightCookieAtlasCols;
inline constexpr uint32_t kLightCookieAtlasHeight = kLightCookieTileSize * kLightCookieAtlasRows;
static_assert(kLightCookieAtlasCols * kLightCookieAtlasRows
                  == static_cast<uint32_t>(kMaxLightCookies),
              "cookie atlas tiling must cover exactly kMaxLightCookies tiles");
/// @note レガシー経路 (b3) が運べるライト数 = 点 8 + スポット 4。
/// @note LAYOUT: Common/LightConstants.hlsli の MAX_POINT_LIGHTS + MAX_SPOT_LIGHTS と一致させること。
inline constexpr int kMaxLegacyPunctualLights = 12;
/// @note legacyPunctualSlots 内でスポットが始まる位置。
inline constexpr int kLegacySpotSlotBase = 8;
/// @note レガシー経路 (b3) が型を運べない「大きさを持つ光源」(Area / Sphere / Tube) を
/// @note b12 側へ載せる本数。
/// @note LAYOUT: PunctualShadowConstants.hlsli の FBZZ_MAX_LEGACY_SHAPED_LIGHTS と一致させること。
inline constexpr int kMaxLegacyShapedLights = 4;
/// @note 1 本が占める float4 の数。レイアウトは PunctualShadowConstants.hlsli が正本。
/// @note [0] position/range [1] color/intensity [2] direction/予備
/// @note [3] tangent/halfWidth [4] bitangent/halfHeight [5] type/両面/予備
inline constexpr int kLegacyShapedLightStride = 6;

/// @note PunctualShadowConstantsCB — HLSL の PunctualShadowConstants (b12) と 1 対 1 で対応する。
/// @note LAYOUT: Assets/Shaders/Common/PunctualShadowConstants.hlsli と完全に一致させること。
struct PunctualShadowConstantsCB {
    math::Matrix4 punctualShadowVP[kMaxPunctualShadows];  ///< 各影スロットのライトビュー射影行列。
    math::Vector4 punctualShadowRect[kMaxPunctualShadows];  ///< 各影スロットのアトラス矩形 (xy=UV オフセット、zw=UV スケール)。
    /// @note x = NDC 深度バイアス, y = 影の濃さ [0,1], zw = 予備。
    math::Vector4 punctualShadowParams[kMaxPunctualShadows];

    math::Matrix4 lightCookieVP[kMaxLightCookies];  ///< 各 Cookie スロットのライトビュー射影行列。
    math::Vector4 lightCookieRect[kMaxLightCookies];  ///< 各 Cookie スロットのアトラス矩形 (xy=UV オフセット、zw=UV スケール)。

    /// @note レガシー経路 (b3 の固定長配列) 用のスロット番号。x = shadowIndex, y = cookieIndex。
    /// @note [0..7]  → LightConstantsCB::pointLights[0..7]
    /// @note [8..11] → LightConstantsCB::spotLights[0..3]
    /// @note b3 の HLSL 定義は Common/LightConstants.hlsli の 1 か所だが、レイアウトを変えると
    /// @note 全シェーダーの全ライトが別オフセットを読む。番号だけ逃がして b3 は不変にする。
    math::Vector4 legacyPunctualSlots[kMaxLegacyPunctualLights];

    /// @note レガシー経路用の「大きさを持つ光源」の実体。1 本あたり kLegacyShapedLightStride レジスタ。
    /// @note b3 には Area / Sphere / Tube の型そのものが無いので、番号ではなく実体を載せる。
    math::Vector4 legacyShapedLight[kMaxLegacyShapedLights * kLegacyShapedLightStride];

    float         punctualShadowTexel[2];  ///< 影アトラスの 1 テクセルの UV 幅 (xy)。
    int32_t       punctualShadowCount = 0;  ///< 有効な影スロットの数。
    int32_t       punctualShadowPcf   = 1;  ///< PCF カーネル半径 (0=ハード、1=3x3、2=5x5)。

    float         lightCookieTexel[2];  ///< Cookie アトラスの 1 テクセルの UV 幅 (xy)。
    int32_t       lightCookieCount       = 0;  ///< 有効な Cookie スロットの数。
    int32_t       legacyShapedLightCount = 0;  ///< legacyShapedLight に載せた大きさを持つ光源の数。

    math::Vector4 _punctualShadowPad0{}; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(PunctualShadowConstantsCB) == 2800,
    "PunctualShadowConstantsCB must match PunctualShadowConstants in "
    "Common/PunctualShadowConstants.hlsli (2800 bytes)");

/// @note PunctualShadowView — Spot / Point シャドウアトラスのタイル 1 枚ぶんの描画情報。
/// @note RenderSystem が毎フレーム組み立て、ShadowPass がタイルへ描き、
/// @note GeometryPassHelpers が PunctualShadowConstantsCB へ転送する。
/// @note ShadowCascade と別の型なのは、あちらが正射影でワールド距離が一意に決まるのに対し
/// @note こちらは透視投影で深度によって変わるため。同じ型だと使ってよい欄が分からなくなる。
struct PunctualShadowView {
    math::Matrix4 viewProjection; ///< ワールド座標をこのビューのクリップ座標に変換する行列。
    /// @note ライトビュー単体。caster を光源に近い順へ並べるための深度キー算出に使う。
    math::Matrix4 view;
    /// @note ライト視点のワールド位置 (= ライトの位置)。
    math::Vector3 eyePos; ///< 光源ビューの原点のワールド座標。
    /// @note caster カリング用錐台 (viewProjection から抽出済み)。
    math::Frustum frustum;
    /// @note アトラス上の位置。xy = UV オフセット, zw = UV スケール。
    math::Vector4 atlasRect; ///< アトラス上の描画矩形。xy が UV オフセット、zw が UV スケール。
    /// @note アトラス上のピクセル矩形。ShadowPass が IRenderer::SetViewport へ渡す。
    uint32_t      viewportX    = 0; ///< アトラス上の描画領域の左端（画素）。
    uint32_t      viewportY    = 0; ///< アトラス上の描画領域の上端（画素）。
    uint32_t      viewportSize = 0; ///< アトラス上の正方形の描画領域の一辺（画素）。
    /// @note 透視投影の深度レンジで正規化した NDC バイアスと影の濃さ。
    float         biasNDC        = 0.0f; ///< 投影後の深度に加えるバイアス（NDC 単位）。
    float         shadowStrength = 1.0f;  ///< 影の濃さ [0,1]。
    /// @note 光源半径ぶんの半影の広がり [テクセル]。0 で従来どおり硬い縁。
    float         penumbraTexels = 0.0f;
    /// @note 1 テクセルが張る角度 [rad] = 2*tan(halfFov) / タイル一辺。
    /// @note 透視投影ではテクセルの覆うワールド距離が深度に比例するので固定値を持てない。
    /// @note 角度なら深度に依存せず、caster の「半径 / 距離」と直接比べられる。
    float         texelAngularSize = 0.0f;
    bool          cacheStaticDepth = false; ///< 固定 Spot が静的キャスターの深度再利用を要求しているか。
};

/// @note LightCookieView — Cookie アトラスのタイル 1 枚。
/// @note シャドウのスロットとは独立に割り当てる。影を落とさないライトにも Cookie は付けられる。
struct LightCookieView {
    math::Matrix4 viewProjection; ///< ワールド座標をこのビューのクリップ座標に変換する行列。
    /// @note アトラス上の位置。xy = UV オフセット, zw = UV スケール。
    math::Vector4 atlasRect; ///< アトラス上の描画矩形。xy が UV オフセット、zw が UV スケール。
    /// @note アトラス上のピクセル矩形の左上。サイズは kLightCookieTileSize 固定。
    uint32_t      viewportX = 0; ///< アトラス上の描画領域の左端（画素）。
    uint32_t      viewportY = 0; ///< アトラス上の描画領域の上端（画素）。
    /// @note 焼き直しの要否を判定するキー。前フレームと同じならタイルをそのまま使う。
    std::string   sourcePath;
    renderer::ResourceHandle<renderer::TextureTag> sourceTexture;  ///< Cookie の元テクスチャ。
    bool srgb = false;  ///< 元テクスチャが sRGB エンコードされているか。
    float         rotationRad = 0.0f;  ///< Cookie の回転角 [rad]。
};

}
