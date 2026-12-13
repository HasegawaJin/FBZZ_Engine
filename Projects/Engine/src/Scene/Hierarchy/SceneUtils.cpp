/// @file    SceneUtils.cpp
/// @brief   起動・実行時にシーン / 物理 / UI サブシステムへ ProjectSettings を適用するユーティリティ。
/// @author  Hasegawa Jin
/// @date    2026-06-03
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>

#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/UI/UIInteraction.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <algorithm>
#include <vector>

namespace fbzz::scene {

namespace {
/// @note コールバックを呼ばず、シーンの所有順で現在の Camera の値を調べる。作業領域は容量だけを保持する。
GameObject* FindMainCameraOwner(Scene& scene)
{
    const auto cameras = scene.GetEntities<CameraComponent>();
    if (cameras.empty()) {
        return nullptr;
    }
    thread_local std::vector<EntityID> candidates;
    candidates.assign(cameras.begin(), cameras.end());
    scene.SortEntitiesBySceneOrder(candidates);
    GameObject* selected = nullptr;
    for (EntityID id : candidates) {
        auto* owner = scene.GetGameObject(id);
        const auto* camera = scene.GetComponent<CameraComponent>(id);
        if (owner && owner->activeInHierarchy() && camera && camera->enabled && camera->isMain) {
            selected = owner;
            break;
        }
    }
    candidates.clear();
    return selected;
}
}



void ApplyPhysicsSettings(physics::World& world, const ProjectSettings& settings)
{
    world.SetGravity(settings.physics.gravity);
    world.SetSubsteps(settings.physics.substeps);
    world.SetCollisionMatrix(settings.physics.collisionMatrix);
}

void ApplyUISettings(const ProjectSettings& settings, UIInteractionContext* ctx)
{
    if (ctx && !settings.ui.defaultFontPath.empty()) {
        ctx->defaultFontPath = settings.ui.defaultFontPath;
    }
}

core::Window::Config MakeWindowConfig(const ProjectSettings& settings,
    const std::filesystem::path& projectRoot, bool editorPlay)
{
    core::Window::Config cfg;
    cfg.title      = util::StringUtils::ToWide(settings.window.title);
    cfg.width      = static_cast<uint32_t>(settings.window.width);
    cfg.height     = static_cast<uint32_t>(settings.window.height);
    cfg.fullscreen = settings.window.fullscreen;
    cfg.startup = core::StartupSplash::Game(settings.splash, projectRoot, cfg.title, editorPlay);
    return cfg;
}

renderer::Camera ResolveGameCamera(Scene& scene, float aspectRatio)
{
    if (auto* owner = FindMainCameraOwner(scene)) {
        auto& go = *owner;
        auto* cam = go.GetComponent<CameraComponent>();

        renderer::Camera result;
        result.m_position = go.transform.worldPosition;
        result.m_rotation = go.transform.worldRotation;
        result.m_fovY     = cam->fovY;
        result.m_near     = cam->nearZ;
        result.m_far      = cam->farZ;
        result.m_backgroundColor = cam->backgroundColor;
        result.m_clearMode       = cam->clearMode;
        // viewport から決まる実効 aspect を Component に戻し、Script の座標変換と描画カメラを一致させる。
        cam->aspectRatio  = aspectRatio;
        result.m_aspect   = cam->aspectRatio;
        return result;
    }

    // Main Camera がないシーンでも Standalone を落とさず、既定カメラで描画を継続する。
    renderer::Camera fallback;
    fallback.m_aspect = aspectRatio;
    return fallback;
}

renderer::Camera ResolveEditorGameCamera(Scene& scene,
                                         const renderer::Camera& editorFallback,
                                         float aspectRatio)
{
    return ResolveEditorGameCamera(scene, editorFallback, aspectRatio, nullptr);
}

renderer::Camera ResolveEditorGameCamera(Scene& scene,
                                         const renderer::Camera& editorFallback,
                                         float aspectRatio, std::string* cameraId)
{
    renderer::Camera camera = editorFallback;
    camera.m_aspect = aspectRatio;
    if (cameraId) {
        cameraId->clear();
    }

    if (auto* owner = FindMainCameraOwner(scene)) {
        auto& go = *owner;
        auto* cam = go.GetComponent<CameraComponent>();
        if (cameraId) {
            *cameraId = go.instanceId;
        }

        camera.m_position = go.transform.worldPosition;
        camera.m_rotation = go.transform.worldRotation;
        camera.m_fovY     = cam->fovY;
        camera.m_near     = cam->nearZ;
        camera.m_far      = cam->farZ;
        camera.m_backgroundColor = cam->backgroundColor;
        camera.m_clearMode       = cam->clearMode;
        cam->aspectRatio  = aspectRatio;
        camera.m_aspect   = cam->aspectRatio;
    }

    return camera;
}

math::Vector4 ResolveGameBackgroundColor(Scene& scene)
{
    if (auto* owner = FindMainCameraOwner(scene)) {
        auto& go = *owner;
        auto* cam = go.GetComponent<CameraComponent>();
        return cam->backgroundColor;
    }
    return renderer::kDefaultBackgroundColor;
}

fbzz::LayerMask ResolveGameCullingMask(Scene& scene)
{
    if (auto* owner = FindMainCameraOwner(scene)) {
        auto& go = *owner;
        auto* cam = go.GetComponent<CameraComponent>();
        return cam->cullingMask;
    }
    return fbzz::Layer::Everything;
}

/// @note レイヤー数が Physics 側とずれると層ごとの距離が 1 つずつずれる。
/// @note CameraCullingSettings.hpp は Layer.hpp を引かない方針なので、突き合わせはここで行う。
static_assert(kCullLayerCount == 32, "CameraCullingSettings must cover fbzz::Layer 0-31");

CameraCullingSettings ResolveGameCullingSettings(Scene& scene)
{
    if (auto* owner = FindMainCameraOwner(scene)) {
        auto& go = *owner;
        auto* cam = go.GetComponent<CameraComponent>();
        CameraCullingSettings settings;
        settings.frustumCulling       = cam->frustumCulling;
        settings.occlusionCulling     = cam->occlusionCulling;
        // 負値は球を縮める / 距離を反転させるだけで意味を持たないので入口で 0 に潰し、
        // 各パスが毎オブジェクト符号を気にする必要をなくす。
        settings.cullingBoundsPadding = (std::max)(cam->cullingBoundsPadding, 0.0f);
        settings.maxDrawDistance      = (std::max)(cam->maxDrawDistance, 0.0f);
        settings.cullDistanceSpherical = cam->cullDistanceSpherical;
        settings.smallObjectScreenHeight = (std::max)(cam->smallObjectScreenHeight, 0.0f);
        for (int i = 0; i < kCullLayerCount; ++i) {
            settings.layerCullDistances[i] = (std::max)(cam->layerCullDistances[i], 0.0f);
        }
        return settings;
    }
    return CameraCullingSettings{};
}

}
