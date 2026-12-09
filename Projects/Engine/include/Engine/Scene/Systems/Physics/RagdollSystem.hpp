/// @file    RagdollSystem.hpp
/// @brief   XPBD 関節体を進め、最終ボーン階層・スキニング・描画境界を同期する。
/// @author  Hasegawa Jin
/// @date    2026-09-01
#pragma once
#include <Engine/Api.hpp>

#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @note SpringBoneSystem の後段で走り、スキニング行列の最終書き込み者になる。
class RagdollSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "RagdollSystem"; }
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
