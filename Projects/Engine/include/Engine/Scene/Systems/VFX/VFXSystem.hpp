/// @file    VFXSystem.hpp
/// @brief   VFXComponent の時刻を進め、配下の VFXElement とエンベロープへ配る Scheduler System。
/// @author  Hasegawa Jin
/// @date    2026-08-26
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>

namespace fbzz::scene {

/// @brief VFXComponent の時刻を進め、配下の VFXElement とエンベロープへ配る Scheduler System。
class VFXSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "VFXSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase GetPhase() const override { return Phase::LateScript; }
    /// @brief 実行モードを返す。
    RunMode GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess GetAccess() const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints GetOrder() const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;

private:
    /// @note VFXTimeScale の要求で Time::timeScale を書いた状態か。
    /// @note 関数ローカルの static にしない理由: Play を止めても値が残り、次の Play の 1 フレーム目に
    /// @note «誰も要求していないのに等速へ書き戻す» が起きる。System はシーンと寿命を共にするので、
    /// @note ここに置けば Play ごとに初期化される。
    bool m_ownsTimeScale = false; ///< VFXTimeScale の要求が Time::timeScale を書いた状態か。
};

} // namespace fbzz::scene
