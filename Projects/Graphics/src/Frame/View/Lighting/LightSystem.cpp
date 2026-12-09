/// @file    LightSystem.cpp
/// @brief   ライト配列の管理と定数バッファ転送。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Directional / Point / Spot を HLSL の cbuffer レイアウトへ詰める。
/// @note 個数上限はシェーダー側の配列サイズと一致させる。
/// @note ライトの管理クラス。シーンから集めたライトを配列に保持し、フレームごとに GPU の定数バッファへ転送する。
/// @note 定数バッファとは、シェーダーが読む小さなパラメーター置き場のこと。
#include "Graphics/Frame/View/Lighting/LightSystem.hpp"
#include <algorithm>
#include <cassert>

namespace fbzz::renderer {


void LightSystem::SetDirectional(const DirectionalLight& light)
{
    // 太陽のような平行光源 (全体を同じ向きから照らす光) を 1 つ設定する。
    m_directional = light;
}

const DirectionalLight& LightSystem::GetDirectional() const
{
    return m_directional;
}

void LightSystem::AddPoint(const PointLight& light)
{
    // 点光源 (電球のように周囲へ広がる光) を追加する。
    // 上限 8 個はシェーダー側の配列サイズと同じにしてあり、超えるとシェーダーの配列からあふれるため assert で検知する。
    assert(m_pointLights.size() < 8 && "MAX_POINT_LIGHTS exceeded");
    m_pointLights.push_back(light);
}

void LightSystem::AddSpot(const SpotLight& light)
{
    // スポットライト (円錐状に照らす光) を追加する。上限 4 個の理由は AddPoint と同じ (シェーダー側の配列サイズ)。
    assert(m_spotLights.size() < 4 && "MAX_SPOT_LIGHTS exceeded");
    m_spotLights.push_back(light);
}

void LightSystem::Clear()
{
    // 点光源とスポットライトを空にする。ライトは毎フレーム集め直すので、集め始める前に呼ぶ。
    // (平行光源は SetDirectional で毎回上書きされるので消さない。)
    m_pointLights.clear();
    m_spotLights.clear();
}

void LightSystem::Upload(IConstantBuffer& cb) const
{
    // 描画の直前に呼ばれ、保持しているライトを HLSL の cbuffer と同じ並びの構造体に詰めて GPU へ送る。

    // CPU 側の作業用コピー。0 で初期化しておき、使わない枠にゴミが入らないようにする。
    LightConstantsCB data{};

    // 平行光源の向き・色・強さ。
    data.lightDir       = m_directional.direction;
    data.lightColor     = m_directional.color;
    data.lightIntensity = m_directional.intensity;

    // 点光源を、シェーダー側の配列サイズ (8) を超えない範囲で詰める。個数もシェーダーに教える (ループの回数に使う)。
    int pCount = static_cast<int>(
        std::min(m_pointLights.size(), static_cast<size_t>(8)));
    for (int i = 0; i < pCount; ++i) {
        data.pointLights[i] = m_pointLights[i];
    }
    data.pointLightCount = pCount;

    // スポットライトも同様に、上限 4 個まで詰めて個数を渡す。
    int sCount = static_cast<int>(
        std::min(m_spotLights.size(), static_cast<size_t>(4)));
    for (int i = 0; i < sCount; ++i) {
        data.spotLights[i] = m_spotLights[i];
    }
    data.spotLightCount = sCount;

    // 詰め終えた構造体を、GPU 上の定数バッファへコピーする。
    cb.Update(&data, sizeof(LightConstantsCB));
}

} // namespace fbzz::renderer
