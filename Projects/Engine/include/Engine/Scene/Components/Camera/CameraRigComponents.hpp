/// @file    CameraRigComponents.hpp
/// @brief   Virtual Cameraの優先度選択、追従、ブレンド、揺れを構成するComponent。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once

#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>

namespace fbzz::scene {

/// @brief 優先度で選ばれた 1 台だけをメインカメラにする仮想カメラ。
struct VirtualCameraComponent {
    bool enabled = true; ///< false なら選択の対象から外す。
    int priority = 0; ///< 大きいほど優先して選ばれる。
    float fovY = 60.0f; ///< 選ばれたときにカメラへ反映する縦画角 [度]。
    float blendInTime = 0.35f; ///< 選択時のブレンド時間 [s]。CameraRigSystem は参照せず、保持と Managed からの読み書きだけを行う。
    bool active = false; ///< 現在選ばれているか。システムが毎フレーム書き込む。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Virtual Camera"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("priority", priority);
        r.FloatRange("fovY", fovY, 1.0f, 179.0f);
        r.Field("blendInTime", blendInTime);
        r.Readonly("active", active);
    }
};

/// @brief 対象へ指数平滑で追従し、必要なら対象を向くカメラ。
struct CameraFollowComponent {
    bool enabled = true; ///< false なら追従しない。
    EntityRef target; ///< 追従する対象。解決できなければ追従しない。
    math::Vector3 offset = { 0.0f, 2.0f, -5.0f }; ///< 対象からのずれ [m]。useTargetRotation が true なら対象の回転で回してから足す。
    float positionDamping = 0.15f; ///< 位置の時定数 [s]。小さいほど速く追いつく。0 以下で即座に一致する。
    float rotationDamping = 0.1f; ///< 向きの時定数 [s]。小さいほど速く向く。0 以下で即座に一致する。
    bool lookAtTarget = true; ///< true なら目標位置から対象を向く。
    bool useTargetRotation = false; ///< true なら offset を対象のワールド回転で回す。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Camera Follow"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("target", target);
        r.Field("offset", offset);
        r.Field("positionDamping", positionDamping);
        r.Field("rotationDamping", rotationDamping);
        r.Field("lookAtTarget", lookAtTarget);
        r.Field("useTargetRotation", useTargetRotation);
    }
};

/// @brief カメラブレンドの補間曲線。
enum class CameraBlendCurve : int { Linear = 0, EaseInOut = 1, Cut = 2 };

/// @brief from から to のカメラ姿勢と画角を補間する。
struct CameraBlendComponent {
    bool enabled = true; ///< false なら補間しない。
    EntityRef fromCamera; ///< 補間の始点にするカメラ。
    EntityRef toCamera; ///< 補間の終点にするカメラ。
    float duration = 0.35f; ///< 補間に掛ける時間 [s]。
    float elapsed = 0.0f; ///< 再生開始からの経過時間 [s]。システムが更新する。
    CameraBlendCurve curve = CameraBlendCurve::EaseInOut; ///< 補間の曲線。Cut は経過に関わらず終点へ即座に切り替える。
    bool playing = false; ///< 補間中か。duration に達すると false に戻る。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Camera Blend"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("fromCamera", fromCamera);
        r.Field("toCamera", toCamera);
        r.Field("duration", duration);
        int value = static_cast<int>(curve);
        static constexpr const char* CURVES[] = { "Linear", "Ease In Out", "Cut" };
        r.Enum("curve", value, CURVES);
        curve = static_cast<CameraBlendCurve>(value < 0 || value > 2 ? 1 : value);
        r.Field("playing", playing);
        r.Readonly("elapsed", elapsed);
    }
};

/// @brief ノイズで位置と回転をずらし、時間とともに弱める揺れ。
struct CameraShakeComponent {
    bool enabled = true; ///< false なら揺れず、適用済みのずれも戻す。
    float amplitude = 0.15f; ///< 位置の最大振れ幅 [m]。
    float rotationAmplitudeDegrees = 1.0f; ///< 回転の最大振れ幅 [度]。
    float frequency = 20.0f; ///< ノイズの変化速度 [Hz 相当]。
    float duration = 0.3f; ///< 揺れが 0 まで弱まる時間 [s]。
    float elapsed = 0.0f; ///< 再生開始からの経過時間 [s]。
    float falloffPower = 2.0f; ///< 減衰の指数。(1 - 進行度) をこの値で累乗して強さにする。大きいほど早く弱まる。
    int seed = 1; ///< ノイズの種。軸ごとに seed + 0..5 を使う。
    bool playOnAwake = false; ///< 初回の更新で自動的に再生を始めるか。
    bool playing = false; ///< 再生中か。duration に達すると false に戻る。
    math::Vector3 appliedPositionOffset = math::Vector3::ZERO; ///< ランタイムで前フレームの揺れを除去してから次の揺れを加えるための非永続状態。
    math::Quaternion appliedRotationOffset = math::Quaternion::Identity(); ///< 前フレームに足した回転のずれ。次の揺れの前に取り除く。非永続。
    bool runtimeInitialized = false; ///< playOnAwake を処理済みか。非永続。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Camera Shake"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("amplitude", amplitude);
        r.Field("rotationAmplitudeDegrees", rotationAmplitudeDegrees);
        r.Field("frequency", frequency);
        r.Field("duration", duration);
        r.Field("falloffPower", falloffPower);
        r.Field("seed", seed);
        r.Field("playOnAwake", playOnAwake);
        r.Field("playing", playing);
        r.Readonly("elapsed", elapsed);
    }
};

}
