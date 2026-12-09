/// @file    SplineComponents.hpp
/// @brief   Catmull-Rom曲線と曲線追従のオーサリング／ランタイム状態。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once

#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <vector>

namespace fbzz::scene {

/// @brief 制御点で曲線を定めるコンポーネント。点は直接持つか、TargetPoint の参照から解決する。
struct SplineComponent {
    bool enabled = true; ///< このスプラインを使うか。
    std::vector<math::Vector3> points; ///< INLINE のときに使う制御点 (所有者ローカル [m])。
    ControlPointSourceMode pointSourceMode = ControlPointSourceMode::INLINE; ///< 点の入力元。INLINE は points、POINT_OBJECTS は pointBindings を使う。
    ControlPointRuntimeMode pointRuntimeMode = ControlPointRuntimeMode::LIVE; ///< LIVE は参照先を毎回追い、BAKED_STATIC は bakedPoints を使う。
    std::vector<SplineControlPointBinding> pointBindings; ///< POINT_OBJECTS のときの参照行。
    std::vector<SplineControlPointValue> bakedPoints; ///< 静的ベイクした数値の制御点 (所有者ローカル [m])。
    std::uint64_t bakedInputSignature = 0; ///< ベイク時の入力から求めた識別用ハッシュ。古さの判定に使う。
    ControlPointSourceMode bakedSourceMode = ControlPointSourceMode::INLINE; ///< ベイク時の入力元。
    std::uint32_t bakedAdapterVersion = 0; ///< ベイク時のアダプターの版。
    bool bakedClosed = false; ///< 保持した点列の末尾を先頭につないで閉じるか。
    bool bakeValid = false; ///< 保存済みのベイクが有効か。
    bool closed = false; ///< 点列の末尾を先頭につないで閉じるか。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Spline"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        ReflectControlPointSourceMode(r, "pointSourceMode", pointSourceMode);
        ReflectControlPointRuntimeMode(r, "pointRuntimeMode", pointRuntimeMode);
        if (pointSourceMode == ControlPointSourceMode::INLINE) {
            r.ListField("points", points);
        }
        ReflectSplineControlPointBindings(r, pointBindings);
        ReflectSplineControlPointValues(r, "bakedPoints", bakedPoints);
        ReflectControlPointSignature(r, "bakedInputSignature", bakedInputSignature);
        ReflectControlPointSourceMode(r, "bakedSourceMode", bakedSourceMode);
        ReflectControlPointVersion(r, "bakedAdapterVersion", bakedAdapterVersion);
        r.Field("bakedClosed", bakedClosed);
        r.Field("bakeValid", bakeValid);
        r.Field("closed", closed);
    }
};

enum class SplineWrapMode : int { Once = 0, Loop = 1, PingPong = 2 };

/// @brief スプライン上を進んで所有者を動かすコンポーネント。
struct SplineFollowerComponent {
    bool enabled = true; ///< この動きを使うか。
    EntityRef spline; ///< たどるスプラインを持つ個体への参照。
    float normalizedPosition = 0.0f; ///< スプライン上の位置 (0..1)。0 が始点、1 が終点。
    float speed = 1.0f; ///< 進む速さ [m/s]。
    SplineWrapMode wrapMode = SplineWrapMode::Loop; ///< 終端での挙動。
    bool playOnAwake = true; ///< 開始時に自動で再生するか。
    bool orientToPath = true; ///< スプラインの進行方向へ所有者の向きを合わせるか。
    bool playing = true; ///< 再生中か。
    bool reverse = false; ///< 逆向きに進むか。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Spline Follower"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("spline", spline);
        r.FloatRange("normalizedPosition", normalizedPosition, 0.0f, 1.0f);
        r.Field("speed", speed);
        int value = static_cast<int>(wrapMode);
        static constexpr const char* MODES[] = { "Once", "Loop", "Ping Pong" };
        r.Enum("wrapMode", value, MODES);
        wrapMode = static_cast<SplineWrapMode>(value < 0 || value > 2 ? 0 : value);
        r.Field("playOnAwake", playOnAwake);
        r.Field("orientToPath", orientToPath);
        r.Field("playing", playing);
    }
};

}
