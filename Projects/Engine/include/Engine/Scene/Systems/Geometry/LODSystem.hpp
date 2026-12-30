/// @file    LODSystem.hpp
/// @brief   メインカメラ上の投影サイズから LODGroupComponent の表示レベルを決定する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>
#include <cstdint>
#include <optional>

namespace fbzz::scene {

/// @brief メインカメラ上の投影サイズから LODGroupComponent の表示レベルを決定する。
class LODSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "LODSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase GetPhase() const override { return Phase::LateUpdate; }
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
    /// @brief 全 Renderer を表示へ戻したときの、対象の顔ぶれ。
    struct RestoredRenderers {
        uint64_t scene = 0; ///< Scene の世代 (Scene::GetRenderSceneGeneration)。
        uint64_t groups = 0; ///< LODGroupComponent の所属集合の変更番号。
        uint64_t meshes = 0; ///< MeshRenderer の所属集合の変更番号。
        uint64_t skins = 0; ///< SkinnedMeshRenderer の所属集合の変更番号。
        bool operator==(const RestoredRenderers&) const = default;
    };
    std::optional<RestoredRenderers> m_restored; ///< LODGroup の無い Scene で、最後に全件を表示へ戻したときの顔ぶれ。LODGroup がある間は空。
};

} // namespace fbzz::scene
