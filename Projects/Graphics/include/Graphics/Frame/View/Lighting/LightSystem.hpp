/// @file    LightSystem.hpp
/// @brief   ライト情報の管理と定数バッファ転送。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Directional / Point / Spot を HLSL の LightConstants と一致する形に詰める。
/// @note 配列上限はシェーダー側レイアウトと同期して変更する。
#pragma once
#include <Graphics/Api.hpp>
#include "Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp"
#include <Math/LinearAlgebra/Vector3.hpp>
#include <vector>

namespace fbzz::renderer {

struct DirectionalLight {
    math::Vector3 direction = {  0.0f, -1.0f,  0.5f };  ///< 光の進む向き (ワールド空間)。
    float         _pad0     = 0.0f; ///< HLSL float3 は 16 バイト境界に整列するため必須
    math::Vector3 color     = {  1.0f,  1.0f,  1.0f };  ///< 光の色 (リニア RGB)。
    float         intensity = 1.0f;  ///< 光の強さ。
};

struct PointLight {
    math::Vector3 position  = {};  ///< 光源の位置 (ワールド空間 [m])。
    float         range     = 10.0f;  ///< 光が届く距離 [m]。
    math::Vector3 color     = { 1.0f, 1.0f, 1.0f };  ///< 光の色 (リニア RGB)。
    float         intensity = 1.0f;  ///< 光の強さ。
};

struct SpotLight {
    math::Vector3 position  = {};  ///< 光源の位置 (ワールド空間 [m])。
    float         range     = 10.0f;  ///< 光が届く距離 [m]。
    math::Vector3 direction = { 0.0f, -1.0f, 0.0f };  ///< 光の向き (ワールド空間)。
    /// @note 角度ではなくコサイン値で保存する。HLSL 側で毎フレーム cos() を呼ばなくて済む。
    float         innerCos  = 0.966f;   ///< ~15°
    math::Vector3 color     = { 1.0f, 1.0f, 1.0f };  ///< 光の色 (リニア RGB)。
    float         outerCos  = 0.866f;   ///< ~30°
    float         intensity = 1.0f;  ///< 光の強さ。
    float         _pad[3]   = {}; ///< 合計 64 バイトに揃えるためのパディング
};

/// @note Assets/Shaders/Common/LightConstants.hlsli の LightConstants cbuffer と完全一致 (576 bytes)
struct LightConstantsCB {
    math::Vector3 lightDir;  ///< ディレクショナルライトの向き。
    float         _lightPad0 = 0.0f;  ///< HLSL の cbuffer 配置に合わせる詰め物。
    math::Vector3 lightColor;  ///< ディレクショナルライトの色 (リニア RGB)。
    float         lightIntensity = 0.0f;  ///< ディレクショナルライトの強さ。
    PointLight    pointLights[8];  ///< ポイントライト配列 (先頭 pointLightCount 個が有効)。
    SpotLight     spotLights[4];  ///< スポットライト配列 (先頭 spotLightCount 個が有効)。
    int           pointLightCount = 0;  ///< 有効なポイントライトの数。
    int           spotLightCount  = 0;  ///< 有効なスポットライトの数。
    /// @note 空・雲・光芒の見た目を制御する昼夜減光係数。lightIntensity とは別軸。
    /// @note レイアウトを変えずに済むよう未使用だった _lightPad2 を充てている。既定 1.0 は昼夜
    /// @note       サイクル無効時の従来の空の明るさと一致し、有効時は RenderSystem が
    /// @note       SkyRenderer::skyNightBrightness〜skyDayBrightness を補間して上書きする。
    float         skyDimmer       = 1.0f;
    float         _lightPad2      = 0.0f;  ///< HLSL の cbuffer 配置に合わせる詰め物。
    math::Vector3 ambientColor    = { 0.08f, 0.08f, 0.08f };  ///< 環境光の色 (リニア RGB)。
    float         _ambientPad     = 0.0f;  ///< HLSL の cbuffer 配置に合わせる詰め物。
};

class LightSystem {
public:
    /// @brief ディレクショナルライトを設定する。
    /// @param[in] light 設定するライト。
    FBZZ_GRAPHICS_API void SetDirectional(const DirectionalLight& light);
    /// @brief 設定中のディレクショナルライトを返す。
    FBZZ_GRAPHICS_API const DirectionalLight& GetDirectional() const;

    /// @brief ポイントライトを追加する。
    /// @param[in] light 追加するライト。
    FBZZ_GRAPHICS_API void AddPoint(const PointLight& light);
    /// @brief スポットライトを追加する。
    /// @param[in] light 追加するライト。
    FBZZ_GRAPHICS_API void AddSpot(const SpotLight& light);
    /// @brief 追加済みのポイント・スポットライトをすべて消す。
    FBZZ_GRAPHICS_API void Clear();

    /// @brief 追加済みのポイントライトを返す (変更可)。
    std::vector<PointLight>&       GetPointLights()       { return m_pointLights; }
    /// @brief 追加済みのポイントライトを返す。
    const std::vector<PointLight>& GetPointLights() const { return m_pointLights; }
    /// @brief 追加済みのスポットライトを返す (変更可)。
    std::vector<SpotLight>&        GetSpotLights()        { return m_spotLights;  }
    /// @brief 追加済みのスポットライトを返す。
    const std::vector<SpotLight>&  GetSpotLights()  const { return m_spotLights;  }

    /// @brief 現在のライトを定数バッファへ書き込む。
    /// @param[in,out] cb 書き込み先のライト定数バッファ。
    FBZZ_GRAPHICS_API void Upload(IConstantBuffer& cb) const;

private:
    DirectionalLight    m_directional;  ///< ディレクショナルライト。
    std::vector<PointLight> m_pointLights;  ///< 追加済みのポイントライト。
    std::vector<SpotLight>  m_spotLights;  ///< 追加済みのスポットライト。
};

} // namespace fbzz::renderer
