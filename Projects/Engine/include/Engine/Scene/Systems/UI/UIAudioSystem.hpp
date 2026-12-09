/// @file    UIAudioSystem.hpp
/// @brief   UIButton の状態変化から効果音を鳴らす Scene System。
/// @author  Hasegawa Jin
/// @date    2026-08-27

/// @note UISystem の中で鳴らさない理由: UISystem はレンダーパスから呼ばれる自由関数で
/// @note AudioManager を知らない。全 Viewport へ引数を足すと Scene ビューを描いただけで
/// @note クリック音が鳴る経路が生まれるため、«ゲームの 1 フレームに 1 回» の System にする。
/// @note UI のフラグは描画パスで立つため鳴るのは 1 フレーム後 (ScriptProxy と同じ遅れで体感には出ない)。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @brief UIButton の状態変化から効果音を鳴らす Scene System。
class UIAudioSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "UIAudioSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::LateScript; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints    GetOrder()   const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
