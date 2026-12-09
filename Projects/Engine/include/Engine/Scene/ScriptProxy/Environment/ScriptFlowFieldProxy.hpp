/// @file    ScriptFlowFieldProxy.hpp
/// @brief   Script から FlowField (流れの場) を操作するプロキシ。
/// @author  Hasegawa Jin
/// @date    2026-07-15

#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>

namespace fbzz::scene {

class Script;

/// @note 値は FlowFieldType と一致させること。
enum class ScriptFlowFieldType : uint8_t {
    UNIFORM = 0,
    SINK,
    SOURCE,
    VORTEX,
    CURL,
};

/// @brief Script から FlowField (流れの場) を操作するプロキシ。
struct ScriptFlowFieldProxy {
    Script* script = nullptr; ///< 流れ場操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief 流れ場の有効・無効を設定する。
    /// @param[in] enabled true なら有効にする。
    FBZZ_ENGINE_API void SetEnabled(bool enabled) const;
    /// @brief 流れ場の種類を設定する。
    /// @param[in] type 種類。
    FBZZ_ENGINE_API void SetType(ScriptFlowFieldType type) const;
    /// @note 流速の大きさ [m/s]。
    FBZZ_ENGINE_API void SetSpeed(float speed) const;
    /// @brief 影響の半径と減衰の指数を設定する。
    /// @param[in] radius 半径 [m]。
    /// @param[in] falloffPower 減衰の指数。
    FBZZ_ENGINE_API void SetRadius(float radius, float falloffPower = 2.0f) const;
    /// @brief 流れの方向を設定する。
    /// @param[in] direction 方向。
    FBZZ_ENGINE_API void SetDirection(const math::Vector3& direction) const;
    /// @brief 乱流の周波数と速さを設定する。
    /// @param[in] frequency 空間周波数。
    /// @param[in] speed 変化の速さ。
    FBZZ_ENGINE_API void SetTurbulence(float frequency, float speed) const;

    /// @note この場を受け取るエミッターを絞る。ParticleEmitter 側の
    /// @note ScriptParticleProxy::SetFlowFieldChannels と 1 ビットでも重なった相手にだけ作用する。
    /// @note 既定は全ビット ON (シーン内の全エミッターへ一律に効く)。
    FBZZ_ENGINE_API void SetChannels(uint32_t channels) const;

};

} // namespace fbzz::scene
