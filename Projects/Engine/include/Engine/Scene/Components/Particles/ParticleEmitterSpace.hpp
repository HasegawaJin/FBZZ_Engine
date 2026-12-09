/// @file    ParticleEmitterSpace.hpp
/// @brief   エミッターのローカル空間とワールド空間の往復。
/// @author  Hasegawa Jin
/// @date    2026-09-11
///
/// @note 粒子の «どの空間の値か» はシミュレーション・スポーン・力場・描画のすべてに現れ、
///       TU をまたいで同じ変換が必要なため実体を 1 つに保つ。scale の扱いは位置と速度で
///       違う (速度に平行移動を含めない) ため、書き下すたびの掛け忘れもここに閉じる。
#pragma once
#include "Engine/Scene/Hierarchy/Transform.hpp"
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <cmath>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene {

/// @brief エミッターのローカル位置をワールド位置へ変換する。
/// @param[in] transform エミッターの変換。
/// @param[in] localPoint エミッターローカルの位置 [m]。
inline math::Vector3 TransformEmitterPoint(const Transform& transform, const math::Vector3& localPoint)
{
    // Transform::position は親基準のローカル座標なので、子 GO に置くと親の移動が乗らない。
    //       Particle はワールド空間で保持するので world* から発生点を解決する。
    const math::Vector3 scaledLocal = {
        localPoint.x * transform.worldScale.x,
        localPoint.y * transform.worldScale.y,
        localPoint.z * transform.worldScale.z
    };
    return transform.worldPosition + transform.worldRotation * scaledLocal;
}

/// @brief エミッターのローカルのベクトルをワールドのベクトルへ変換する。
/// @param[in] transform エミッターの変換。
/// @param[in] localVector エミッターローカルのベクトル。
inline math::Vector3 TransformEmitterVector(const Transform& transform, const math::Vector3& localVector)
{
    // 速度は位置ではないため平行移動を含めず、Emitter のワールド回転だけを適用する。
    return transform.worldRotation * localVector;
}

/// @brief ワールド位置をエミッターのローカル位置へ変換する。
/// @param[in] transform エミッターの変換。
/// @param[in] worldPoint ワールド位置 [m]。
inline math::Vector3 InverseTransformEmitterPoint(const Transform& transform, const math::Vector3& worldPoint)
{
    const math::Vector3 rotated = transform.worldRotation.Inverse() * (worldPoint - transform.worldPosition);
    return {
        std::fabs(transform.worldScale.x) > 1.0e-6f ? rotated.x / transform.worldScale.x : 0.0f,
        std::fabs(transform.worldScale.y) > 1.0e-6f ? rotated.y / transform.worldScale.y : 0.0f,
        std::fabs(transform.worldScale.z) > 1.0e-6f ? rotated.z / transform.worldScale.z : 0.0f
    };
}

/// @brief ワールドのベクトルをエミッターのローカルのベクトルへ変換する。
/// @param[in] transform エミッターの変換。
/// @param[in] worldVector ワールドのベクトル。
inline math::Vector3 InverseTransformEmitterVector(const Transform& transform, const math::Vector3& worldVector)
{
    return transform.worldRotation.Inverse() * worldVector;
}

}
