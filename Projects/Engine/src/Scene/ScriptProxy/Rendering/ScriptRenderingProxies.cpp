/// @file    ScriptRenderingProxies.cpp
/// @brief   Rendering 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMeshProxy.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptGraphicsProxy.hpp>
#include <Engine/Core/Platform/Application.hpp>
#include <Engine/Input/Input.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/ProceduralMeshComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <limits>
#include <type_traits>
#include <string_view>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <Core/Logger/Logger.hpp>
namespace fbzz::scene {
namespace {


ProceduralMeshComponent* EnsureProceduralMesh(GameObject& go)
{
    if (auto* existing = go.GetComponent<ProceduralMeshComponent>()) {
        return existing;
    }
    return &go.AddComponent<ProceduralMeshComponent>();
}


void ApplyProceduralMesh(GameObject& go, const MeshBuilder& builder)
{
    ProceduralMeshComponent* procedural = EnsureProceduralMesh(go);
    if (!procedural) {
        return;
    }
    // 三角形の数が変われば当然、同数でも繋がり方は変わりうる。値で受けた以上、
    // 何が変わったかは判別できないので常に全更新として扱う。
    procedural->builder = builder;
    procedural->dirty   = MeshDirty::All;
    procedural->enabled = true;
}




renderer::RenderSettings* ActiveRenderSettings()
{
    return core::Application::Get().GetActiveRenderSettings();
}

/// @brief getter 用。未登録でも既定値を返せるよう、読み取りは静的な既定インスタンスへ落とす。

const renderer::RenderSettings& RenderSettingsForRead()
{
    static const renderer::RenderSettings s_defaults{};
    const renderer::RenderSettings* active = ActiveRenderSettings();
    return active ? *active : s_defaults;
}

} // namespace
void ScriptMeshProxy::SetEnabled(bool enabled) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    if (auto* mr = script->m_gameObject->GetComponent<MeshRenderer>()) {
        mr->enabled = enabled;
    }
    if (auto* smr = script->m_gameObject->GetComponent<SkinnedMeshRenderer>()) {
        smr->enabled = enabled;
    }
}


bool ScriptMeshProxy::IsEnabled() const
{
    if (!script || !script->m_gameObject) {
        return false;
    }
    if (auto* mr = script->m_gameObject->GetComponent<MeshRenderer>())
        if (mr->enabled) {
            return true;
        }
    if (auto* smr = script->m_gameObject->GetComponent<SkinnedMeshRenderer>())
        if (smr->enabled) {
            return true;
        }
    return false;
}


void ScriptMeshProxy::SetCastShadows(bool castShadows) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    if (auto* mr = script->m_gameObject->GetComponent<MeshRenderer>()) {
        mr->castShadows = castShadows;
    }
    if (auto* smr = script->m_gameObject->GetComponent<SkinnedMeshRenderer>()) {
        smr->castShadows = castShadows;
    }
}


bool ScriptMeshProxy::GetCastShadows() const
{
    if (!script || !script->m_gameObject) {
        return false;
    }
    if (auto* mr = script->m_gameObject->GetComponent<MeshRenderer>())
        if (mr->castShadows) {
            return true;
        }
    if (auto* smr = script->m_gameObject->GetComponent<SkinnedMeshRenderer>())
        if (smr->castShadows) {
            return true;
        }
    return false;
}


void ScriptMeshProxy::SetMeshPath(std::string_view path) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    auto* mr = script->m_gameObject->GetComponent<MeshRenderer>();
    if (!mr || mr->meshPath == path) {
        return;
    }
    mr->meshPath      = std::string(path);
    // 引き直しには ResourceManager が要る。実際に差し替えるのは RuntimeMeshSystem。
    mr->meshPathDirty = true;
}


std::string ScriptMeshProxy::GetMeshPath() const
{
    if (!script || !script->m_gameObject) {
        return {};
    }
    const auto* mr = script->m_gameObject->GetComponent<MeshRenderer>();
    return mr ? mr->meshPath : std::string{};
}


void ScriptMeshProxy::SetModelPath(std::string_view path) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    if (auto* smr = script->m_gameObject->GetComponent<SkinnedMeshRenderer>()) {
        smr->modelPath = std::string(path);
    }
}


std::string ScriptMeshProxy::GetModelPath() const
{
    if (!script || !script->m_gameObject) {
        return {};
    }
    const auto* smr = script->m_gameObject->GetComponent<SkinnedMeshRenderer>();
    return smr ? smr->modelPath : std::string{};
}


void ScriptMeshProxy::Apply(const MeshBuilder& builder) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    ApplyProceduralMesh(*script->m_gameObject, builder);
}


void ScriptMeshProxy::Apply(GameObject& target, const MeshBuilder& builder) const
{
    ApplyProceduralMesh(target, builder);
}


std::span<MeshVertex> ScriptMeshProxy::Vertices() const
{
    if (!script || !script->m_gameObject) {
        return {};
    }
    auto* procedural = script->m_gameObject->GetComponent<ProceduralMeshComponent>();
    if (!procedural) {
        return {};
    }
    return { procedural->builder.Vertices().data(), procedural->builder.Vertices().size() };
}


void ScriptMeshProxy::Touch(MeshDirty dirty) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    auto* procedural = script->m_gameObject->GetComponent<ProceduralMeshComponent>();
    if (!procedural || dirty == MeshDirty::None) {
        return;
    }
    // 既に全更新が積まれているフレームで «頂点だけ» を要求されても、弱い方へは下げない。
    if (procedural->dirty != MeshDirty::All) {
        procedural->dirty = dirty;
    }
}


void ScriptMeshProxy::Clear() const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    auto* procedural = script->m_gameObject->GetComponent<ProceduralMeshComponent>();
    if (!procedural) {
        return;
    }
    procedural->builder.Clear();
    procedural->enabled = false;
    procedural->dirty   = MeshDirty::All;
    if (auto* mr = script->m_gameObject->GetComponent<MeshRenderer>()) {
        mr->enabled = false;
    }
}


void ScriptMeshProxy::SetProceduralMaterial(std::string_view path) const
{
    if (!script || !script->m_gameObject) {
        return;
    }
    ProceduralMeshComponent* procedural = EnsureProceduralMesh(*script->m_gameObject);
    if (!procedural) {
        return;
    }
    procedural->materialPath = std::string(path);
}

/// @brief スクリプトから IK を操作する。

void ScriptGraphicsProxy::SetBrightness(float value) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->userBrightness = std::clamp(value, 0.1f, 4.0f);
    }
}


float ScriptGraphicsProxy::GetBrightness() const
{
    return RenderSettingsForRead().userBrightness;
}


void ScriptGraphicsProxy::SetBloomScale(float value) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->userBloomScale = std::clamp(value, 0.0f, 2.0f);
    }
}


float ScriptGraphicsProxy::GetBloomScale() const
{
    return RenderSettingsForRead().userBloomScale;
}


void ScriptGraphicsProxy::SetRenderScale(float scale) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->renderScale =
            std::clamp(scale, renderer::kMinRenderScale, renderer::kMaxRenderScale);
    }
}


float ScriptGraphicsProxy::GetRenderScale() const
{
    return RenderSettingsForRead().renderScale;
}


uint32_t ScriptGraphicsProxy::GetRenderWidth() const
{
    uint32_t width = 0, height = 0;
    auto& app = core::Application::Get();
    renderer::ResolveRenderResolution(app.GetWindowWidth(), app.GetWindowHeight(),
                                      RenderSettingsForRead().renderScale, width, height);
    return width;
}


uint32_t ScriptGraphicsProxy::GetRenderHeight() const
{
    uint32_t width = 0, height = 0;
    auto& app = core::Application::Get();
    renderer::ResolveRenderResolution(app.GetWindowWidth(), app.GetWindowHeight(),
                                      RenderSettingsForRead().renderScale, width, height);
    return height;
}


void ScriptGraphicsProxy::SetQualityPreset(renderer::QualityPreset preset) const
{
    if (auto* settings = ActiveRenderSettings()) {
        renderer::ApplyQualityPreset(*settings, preset);
    }
}


renderer::QualityPreset ScriptGraphicsProxy::GetQualityPreset() const
{
    return renderer::DetectQualityPreset(RenderSettingsForRead());
}


void ScriptGraphicsProxy::SetShadowsEnabled(bool enabled) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->shadowEnabled = enabled;
    }
}


bool ScriptGraphicsProxy::GetShadowsEnabled() const
{
    return RenderSettingsForRead().shadowEnabled;
}


void ScriptGraphicsProxy::SetShadowResolution(uint32_t resolution) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->shadow.mapResolution = std::clamp(resolution, 512u, 8192u);
    }
}


uint32_t ScriptGraphicsProxy::GetShadowResolution() const
{
    return RenderSettingsForRead().shadow.mapResolution;
}


void ScriptGraphicsProxy::SetShadowCascades(int count) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->shadow.cascadeCount = std::clamp(count, 1, 4);
    }
}


int ScriptGraphicsProxy::GetShadowCascades() const
{
    return RenderSettingsForRead().shadow.cascadeCount;
}


void ScriptGraphicsProxy::SetSSR(bool enabled) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->ssr.enabled = enabled;
    }
}


bool ScriptGraphicsProxy::GetSSR() const { return RenderSettingsForRead().ssr.enabled; }


void ScriptGraphicsProxy::SetGTAO(bool enabled) const
{
    auto* settings = ActiveRenderSettings();
    if (!settings) {
        return;
    }
    settings->gtao.enabled = enabled;
    // GTAO と SSAO は同じスロット。立てた側を残すため、先に相手を落としてから正規化する。
    if (enabled) {
        settings->postProcess.ambientOcclusion.enabled = false;
    }
    (void)settings->NormalizeExclusivePipelineSlots();
}


bool ScriptGraphicsProxy::GetGTAO() const { return RenderSettingsForRead().gtao.enabled; }


void ScriptGraphicsProxy::SetSSAO(bool enabled) const
{
    auto* settings = ActiveRenderSettings();
    if (!settings) {
        return;
    }
    settings->postProcess.ambientOcclusion.enabled = enabled;
    if (enabled) {
        settings->gtao.enabled = false;
    }
    (void)settings->NormalizeExclusivePipelineSlots();
}


bool ScriptGraphicsProxy::GetSSAO() const
{
    return RenderSettingsForRead().postProcess.ambientOcclusion.enabled;
}


void ScriptGraphicsProxy::SetTAA(bool enabled) const
{
    auto* settings = ActiveRenderSettings();
    if (!settings) {
        return;
    }
    settings->taa.enabled = enabled;
    if (enabled) {
        settings->postProcess.fxaaEnabled = false;
    }
    (void)settings->NormalizeExclusivePipelineSlots();
}


bool ScriptGraphicsProxy::GetTAA() const { return RenderSettingsForRead().taa.enabled; }


void ScriptGraphicsProxy::SetFXAA(bool enabled) const
{
    auto* settings = ActiveRenderSettings();
    if (!settings) {
        return;
    }
    settings->postProcess.fxaaEnabled = enabled;
    if (enabled) {
        settings->taa.enabled = false;
    }
    (void)settings->NormalizeExclusivePipelineSlots();
}


bool ScriptGraphicsProxy::GetFXAA() const
{
    return RenderSettingsForRead().postProcess.fxaaEnabled;
}


void ScriptGraphicsProxy::SetBloom(bool enabled) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->postProcess.bloom.enabled = enabled;
    }
}


bool ScriptGraphicsProxy::GetBloom() const
{
    return RenderSettingsForRead().postProcess.bloom.enabled;
}


void ScriptGraphicsProxy::SetMotionBlur(bool enabled) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->motionBlur.enabled = enabled;
    }
}


bool ScriptGraphicsProxy::GetMotionBlur() const
{
    return RenderSettingsForRead().motionBlur.enabled;
}


void ScriptGraphicsProxy::SetVolumetricLight(bool enabled) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->volumetricLight.enabled = enabled;
    }
}


bool ScriptGraphicsProxy::GetVolumetricLight() const
{
    return RenderSettingsForRead().volumetricLight.enabled;
}


void ScriptGraphicsProxy::SetContactShadow(bool enabled) const
{
    if (auto* settings = ActiveRenderSettings()) {
        settings->contactShadow.enabled = enabled;
    }
}


bool ScriptGraphicsProxy::GetContactShadow() const
{
    return RenderSettingsForRead().contactShadow.enabled;
}

} // namespace fbzz::scene
