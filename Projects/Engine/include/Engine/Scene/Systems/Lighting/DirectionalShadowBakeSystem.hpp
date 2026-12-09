/// @file    DirectionalShadowBakeSystem.hpp
/// @brief   Play 前の方向ライト静的影ベイクと状態照会。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Engine/Api.hpp>
#include <cstdint>
#include <filesystem>

namespace fbzz::renderer {
class IRenderer;
class ResourceManager;
struct RenderSettings;
}

namespace fbzz::scene {
class Scene;

enum class DirectionalShadowBakeStatus { NOT_REQUIRED, PENDING, READY, UNAVAILABLE };

/// @note 次の Game View 抽出を要求する。cacheDirectory はプロジェクトの Library 内。
/// @param[in] frameCount 要求時点のフレーム番号 (Time::frameCount)。スナップショット待ちの打ち切り判定の起点になる。
[[nodiscard]] FBZZ_ENGINE_API DirectionalShadowBakeStatus RequestDirectionalShadowBake(
    Scene& scene, const std::filesystem::path& cacheDirectory, uint64_t frameCount);
/// @brief ベイクの進行状態を返す。
/// @param[in] scene 対象の Scene。
[[nodiscard]] FBZZ_ENGINE_API DirectionalShadowBakeStatus GetDirectionalShadowBakeStatus(const Scene& scene);
/// @brief 要求済みのベイクを取り消す。
/// @param[in] scene 対象の Scene。
FBZZ_ENGINE_API void CancelDirectionalShadowBake(const Scene& scene);

/// @pre Application の CPU フレーム開始後、ネイティブの描画フレーム開始前。
/// @note 1 回に 1 プリセットを完成させ、次の通常描画が記録できる状態に戻す。
/// @param[in] frameCount 現在のフレーム番号 (Time::frameCount)。CPU フレームの再開と待ち時間の判定に使う。
FBZZ_ENGINE_API void ProcessDirectionalShadowBake(Scene& scene, renderer::IRenderer& renderer,
    renderer::ResourceManager& resources, const renderer::RenderSettings& settings, uint64_t frameCount);

} // namespace fbzz::scene
