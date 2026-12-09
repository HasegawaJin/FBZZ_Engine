/// @file    ScriptTrailProxy.hpp
/// @brief   Script から TrailComponent を操作するショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-06
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <string_view>

namespace fbzz::scene {

class Script;

/// @brief Script から TrailComponent を操作するショートハンド。
struct ScriptTrailProxy {
    Script* script = nullptr; ///< 軌跡操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief Trail の記録と描画を切り替える。攻撃中だけ剣閃を出す、ダッシュ中だけ残像を出す、
    /// @note といった用途を Script から簡潔に書ける。
    FBZZ_ENGINE_API void SetEnabled(bool enabled, bool clearWhenDisabled = true) const;

    /// @note Clear — 現在の制御点をすべて破棄し、次フレームから新しい軌跡として開始する。
    FBZZ_ENGINE_API void Clear() const;

    /// @note SetDuration — 軌跡が残る秒数を設定する。
    FBZZ_ENGINE_API void SetDuration(float seconds) const;

    /// @brief Trail が保持する制御点数を設定する。剣閃のように短時間で大きく動く用途では
    /// @note Script 側から密度を調整したい。
    FBZZ_ENGINE_API void SetMaxPoints(int maxPoints) const;

    /// @note SetSampling — 制御点の追加頻度と最小移動距離を設定する。
    FBZZ_ENGINE_API void SetSampling(float sampleInterval, float minVertexDist) const;

    /// @note SetWidth — 最新点と最古点の幅を設定する。
    FBZZ_ENGINE_API void SetWidth(float start, float end) const;

    /// @note SetColor — 最新点と最古点の色を設定する。
    FBZZ_ENGINE_API void SetColor(const math::Vector4& start, const math::Vector4& end) const;

    /// @note SetAttachBone — SkinnedMeshRenderer の指定ボーン位置を Trail のサンプル原点にする。
    FBZZ_ENGINE_API void SetAttachBone(std::string_view boneName, const math::Vector3& offset = math::Vector3::ZERO) const;

    /// @note ClearAttachBone — ボーン追従を解除し、GameObject 原点から Trail を発生させる。
    FBZZ_ENGINE_API void ClearAttachBone() const;

    /// @note SetEnabled(false, false) で記録だけ止めた場合、enabled は false のまま
    /// @note 制御点が duration 経過まで残る。剣閃が完全に消えたかは GetPointCount() で見る。
    [[nodiscard]] FBZZ_ENGINE_API bool  IsEnabled() const;
    /// @note 現在保持している制御点数。0 なら描画するものが残っていない。
    [[nodiscard]] FBZZ_ENGINE_API int   GetPointCount() const;
};

} // namespace fbzz::scene
