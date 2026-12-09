/// @file    SpringBoneSystem.hpp
/// @brief   確定済みの FK / IK ポーズへ揺れもの (二次モーション) を上乗せする
/// @author  Hasegawa Jin
/// @date    2026-08-25
#pragma once
#include <Engine/Api.hpp>

#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @note IKSystem の後段で走り、スキニング行列の最終書き込み者になる。
class SpringBoneSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "SpringBoneSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::LateUpdate; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints    GetOrder()   const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void             Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
