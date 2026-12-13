/// @file    SceneUtils.hpp
/// @brief   起動・実行時にシーン / 物理 / UI サブシステムへ ProjectSettings を適用するユーティリティ。
/// @author  Hasegawa Jin
/// @date    2026-06-03

/// @note Sandbox と EditorLauncher の両方が同じ「設定→サブシステム反映」処理を必要とするため、Engine に集約している。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Platform/Window.hpp>
#include <Engine/Project/ProjectSettings.hpp>
#include <Engine/Scene/Rendering/CameraCullingSettings.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Engine/Scene/Systems/UI/UIInteraction.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <Physics/World/World.hpp>

namespace fbzz::scene {
class Scene;
}

namespace fbzz::scene {

/// @brief ProjectSettings の物理設定を physics::World へ反映する。
FBZZ_ENGINE_API void ApplyPhysicsSettings(physics::World& world, const ProjectSettings& settings);

/// @brief ProjectSettings の UI 設定を UI システムへ反映する。
/// @param[out] ctx 渡すと defaultFontPath をそのコンテキストへ設定する。省略時 (nullptr) は設定しない。
FBZZ_ENGINE_API void ApplyUISettings(const ProjectSettings& settings, UIInteractionContext* ctx = nullptr);

/// @brief ProjectSettings.window から Window::Config を生成する。
/// @note Sandbox/EditorLauncher の両方が Application::Init() 前に同じ変換を行うため共通化した。
[[nodiscard]] FBZZ_ENGINE_API core::Window::Config MakeWindowConfig(const ProjectSettings& settings,
    const std::filesystem::path& projectRoot, bool editorPlay = false);

/// @brief シーン内のメイン CameraComponent を renderer::Camera として解決する。
/// @note Standalone/Editor の双方が「isMain フラグを持つ最初の Camera GO」を使う規約を共通化した。
/// @return Main Camera が存在しない場合はアスペクト比だけ設定した既定カメラ。
[[nodiscard]] FBZZ_ENGINE_API renderer::Camera ResolveGameCamera(Scene& scene, float aspectRatio);

/// @brief エディタ向け: シーン内のメイン CameraComponent を editorFallback ベースで上書きして返す。
/// @note EditorModule と EditorLauncher の両方がデバッグカメラをフォールバックとする同じ解決ロジックを共通化した。
[[nodiscard]] FBZZ_ENGINE_API renderer::Camera ResolveEditorGameCamera(Scene& scene,
                                                       const renderer::Camera& editorFallback,
                                                       float aspectRatio);

/// @param[out] cameraId 描画に選んだノードの GUID。Editor カメラへフォールバックした場合は空。
[[nodiscard]] FBZZ_ENGINE_API renderer::Camera ResolveEditorGameCamera(Scene& scene,
                                                       const renderer::Camera& editorFallback,
                                                       float aspectRatio, std::string* cameraId);

/// @brief シーン内のメイン CameraComponent の背景色を返す。見つからなければ既定色を返す。
/// @note Scene View はデバッグカメラの視点なのでカリング設定は持ち込まないが、背景色は «シーンがどう見えるか» そのものなので、この関数を通して本番と同じ色を出す。
[[nodiscard]] FBZZ_ENGINE_API math::Vector4 ResolveGameBackgroundColor(Scene& scene);

/// @brief シーン内のメイン CameraComponent の cullingMask を返す。見つからなければ Layer::Everything を返す。
[[nodiscard]] FBZZ_ENGINE_API fbzz::LayerMask ResolveGameCullingMask(Scene& scene);

/// @brief シーン内のメイン CameraComponent のカリング設定を返す。見つからなければ既定値を返す。
/// @note 実体は CameraCullingSettings.hpp で定義される POD。RenderSystem 側と共有する。
[[nodiscard]] FBZZ_ENGINE_API CameraCullingSettings ResolveGameCullingSettings(Scene& scene);

} // namespace fbzz::scene
