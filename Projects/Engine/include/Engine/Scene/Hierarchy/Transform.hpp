/// @file    Transform.hpp
/// @brief   全 GameObject が持つ位置・回転・スケール。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note local 値はユーザー操作用、world 値は TransformSystem が毎フレーム更新する。
/// @note 親子階層の所有は GameObject が持ち、Transform は姿勢計算に集中する。
#pragma once
#include <Engine/Api.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstring>

namespace fbzz::scene {

class GameObject;

/// @brief 全 GameObject が持つ位置・回転・スケールと、階層から計算したワールドの姿勢。
struct Transform {
    /// @name ローカル空間
    /// @note スクリプト・エディタから直接変更する。
    /// @{
    math::Vector3 position = math::Vector3::ZERO; ///< 親の原点を基準とした位置 [m]。ルートではワールド位置。
    math::Quaternion rotation = math::Quaternion::Identity(); ///< 親の向きを基準とした回転。ルートではワールド回転。
    math::Vector3 scale = math::Vector3::ONE; ///< 親の各ローカル軸を基準とした倍率。
    /// @}

    /// @name ワールド空間
    /// @note TransformSystem/PhysicsSystem が毎フレーム更新する。直接変更しない。
    /// @{
    __declspec(property(get=GetWorldPosition, put=SetWorldPosition)) math::Vector3 worldPosition; ///< 確定したワールド位置 [m]。
    __declspec(property(get=GetWorldRotation, put=SetWorldRotation)) math::Quaternion worldRotation; ///< 確定したワールド回転。
    __declspec(property(get=GetWorldScale, put=SetWorldScale)) math::Vector3 worldScale; ///< 確定したワールド軸ごとの倍率。
    /// @brief ワールド位置を返す。
    /// @return ワールド空間の位置 [m]。
    const math::Vector3& GetWorldPosition() const { return m_world.position; }
    /// @brief ワールド回転を返す。
    /// @return ワールド空間の回転。
    const math::Quaternion& GetWorldRotation() const { return m_world.rotation; }
    /// @brief ワールドスケールを返す。
    /// @return ワールド空間のスケール。
    const math::Vector3& GetWorldScale() const { return m_world.scale; }
    /// @brief ワールド位置を設定する。変化時は静的な影の入力を失効させる。
    /// @param[in] value 新しいワールド位置 [m]。
    /// @return 設定後の値。
    const math::Vector3& SetWorldPosition(const math::Vector3& value) { return m_world.Assign(m_world.position, value); }
    /// @brief ワールド回転を設定する。変化時は静的な影の入力を失効させる。
    /// @param[in] value 新しいワールド回転。
    /// @return 設定後の値。
    const math::Quaternion& SetWorldRotation(const math::Quaternion& value) { return m_world.Assign(m_world.rotation, value); }
    /// @brief ワールド倍率を設定する。変化時は静的な影の入力を失効させる。
    /// @param[in] value 新しいワールド倍率。
    /// @return 設定後の値。
    const math::Vector3& SetWorldScale(const math::Vector3& value) { return m_world.Assign(m_world.scale, value); }
    /// @}

    /// @name worldRotation から算出
    /// @note `__declspec(property)` により `go.transform.forward` のように直接アクセスできる。
    /// @{
    FBZZ_ENGINE_API math::Vector3 Forward() const;
    /// @brief ワールド上方向を返す。
    FBZZ_ENGINE_API math::Vector3 Up()      const;
    /// @brief ワールド右方向を返す。
    FBZZ_ENGINE_API math::Vector3 Right()   const;
    /// @}

    __declspec(property(get=Forward)) math::Vector3 forward; ///< ローカル前方をワールド回転で写した方向。
    __declspec(property(get=Up)) math::Vector3 up; ///< ローカル上方をワールド回転で写した方向。
    __declspec(property(get=Right)) math::Vector3 right; ///< ローカル右方をワールド回転で写した方向。

    /// @brief 位置を delta だけ動かす。
    /// @param[in] delta 移動量 [m]。
    /// @param[in] worldSpace true ならワールド軸、false なら自身の回転した軸で動かす。
    FBZZ_ENGINE_API void Translate(const math::Vector3& delta, bool worldSpace = false);
    /// @brief オイラー角の回転を加える。
    /// @param[in] eulerDegrees 回転量 [度]。
    /// @param[in] worldSpace true ならワールド軸、false なら自身の軸で回す。
    FBZZ_ENGINE_API void Rotate(const math::Vector3& eulerDegrees, bool worldSpace = false);
    /// @brief ワールド座標の対象へ前方を向ける。
    /// @param[in] worldTarget 向く先のワールド座標。自身と同位置なら何もしない。
    FBZZ_ENGINE_API void LookAt(const math::Vector3& worldTarget);

    /// @brief 確定したワールド位置・回転・スケールから TRS 行列を作る。
    FBZZ_ENGINE_API math::Matrix4 GetWorldMatrix() const;

    /// @note この姿勢を静的な影の境界に使った後は、変更を描画側へ通知する。
    void ObserveShadowBounds(const GameObject& owner) { m_world.owner = &owner; }

private:
    /// @brief ワールドの位置・回転・スケール。値が変わったときだけ変更の版を進める。
    struct WorldPose {
        /// @brief 既定の状態で作る。
        WorldPose() = default;
        /// @brief 値をコピーする。変更の版は引き継がない。
        /// @param[in] other コピー元。
        WorldPose(const WorldPose& other) : position(other.position), rotation(other.rotation), scale(other.scale) {}
        /// @brief 値をコピーし、変わった項目だけ版を進める。
        /// @param[in] other コピー元。
        /// @return 自身への参照。
        WorldPose& operator=(const WorldPose& other)
        {
            Assign(position, other.position);
            Assign(rotation, other.rotation);
            Assign(scale, other.scale);
            return *this;
        }

        /// @brief 値を代入し、バイト列が変わったら静的な影の入力を失効させる。
        /// @param[out] destination 代入先。
        /// @param[in] value 新しい値。
        /// @return 代入後の destination。
        template<typename T>
        const T& Assign(T& destination, const T& value)
        {
            if (owner && std::memcmp(&destination, &value, sizeof(T)) != 0) {
                NotifyShadowBoundsChanged(*owner);
            }
            destination = value;
            return destination;
        }

        math::Vector3 position = math::Vector3::ZERO; ///< ワールド空間の位置 [m]。
        math::Quaternion rotation = math::Quaternion::Identity(); ///< ワールド空間の回転。
        math::Vector3 scale = math::Vector3::ONE; ///< ワールド空間の軸ごとの倍率。
        const GameObject* owner = nullptr; ///< この姿勢を静的な影に使う場合の個体への非所有参照。
    };
    /// @brief 個体の Scene へ静的な影の入力変更を通知する。
    /// @param[in] owner 変更した姿勢を持つ個体。
    static FBZZ_ENGINE_API void NotifyShadowBoundsChanged(const GameObject& owner);
    WorldPose m_world; ///< 描画用の姿勢。コピーで元個体の監視状態は引き継がない。
};

} // namespace fbzz::scene
