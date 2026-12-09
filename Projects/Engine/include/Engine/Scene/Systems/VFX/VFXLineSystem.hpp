/// @file    VFXLineSystem.hpp
/// @brief   VFXLineComponent の端点を解決し、雷・ビームの形を帯のメッシュへ焼く
/// @author  Hasegawa Jin
/// @date    2026-09-12

/// @note メッシュは同じ GameObject の ProceduralMeshComponent (保存しない) へ書き、GPU への転送と
/// @note MeshRenderer への差し込みは RuntimeMeshSystem (Phase::LateUpdate) に任せる。
/// @note エディター停止中も動く (Inspector で値を触ると、その場で Scene ビューの形が変わる)。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>

namespace fbzz::scene {

/// @brief VFXLineComponent の端点を解決し、雷・ビームの形を帯のメッシュへ焼く。
class VFXLineSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "VFXLineSystem"; }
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
};

} // namespace fbzz::scene
