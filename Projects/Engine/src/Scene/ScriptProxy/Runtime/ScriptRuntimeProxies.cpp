/// @file    ScriptRuntimeProxies.cpp
/// @brief   Runtime 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptDisplayProxy.hpp>
#include <Engine/Scene/ScriptProxy/Runtime/ScriptTimeProxy.hpp>
#include <Engine/Scene/ScriptProxy/Scene/ScriptTransformProxy.hpp>
#include <Engine/Core/Platform/Application.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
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
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Core/Logger/Logger.hpp>
namespace fbzz::scene {
using namespace script_proxy_detail;
namespace {


/// @brief Editor ホスト中に game 側が要求したフルスクリーン状態。窓へは反映せず、
/// @note IsFullscreen() の答えだけ一致させる。
/// @note 覚えておく理由: 握り潰すだけだと Option 画面のチェックが押した直後に跳ね返り、
/// @note «Editor では設定 UI が壊れている» ように見える。ゲーム側コードは Standalone と
/// @note 1 行も変えずに済むのが望ましい。
/// @note 解像度側に同じ受け皿が無い理由: 読み戻す API の GetWidth()/GetHeight() は «実際に
/// @note 描いている面の寸法» であり、要求値を返すと嘘になるため。
bool s_editorRequestedFullscreen = false;


bool IsEditorHostedWindow()
{
    return core::Application::Get().IsEditorHosted();
}


} // namespace
Transform* ScriptTransformProxy::Get() const
{
    return script && script->m_gameObject ? &script->m_gameObject->transform : nullptr;
}

/// @name ローカル空間 property getter / setter

math::Vector3 ScriptTransformProxy::_GetPos() const
{
    auto* t = Get(); return t ? t->position : math::Vector3::ZERO;
}

void ScriptTransformProxy::_SetPos(const math::Vector3& v)
{
    if (auto* t = Get()) {
        t->position = v;
        FlushWorldTransforms(*script->m_gameObject);
    }
}

math::Quaternion ScriptTransformProxy::_GetRot() const
{
    auto* t = Get(); return t ? t->rotation : math::Quaternion::Identity();
}

void ScriptTransformProxy::_SetRot(const math::Quaternion& v)
{
    if (auto* t = Get()) {
        t->rotation = v;
        FlushWorldTransforms(*script->m_gameObject);
    }
}

math::Vector3 ScriptTransformProxy::_GetScl() const
{
    auto* t = Get(); return t ? t->scale : math::Vector3::ONE;
}

void ScriptTransformProxy::_SetScl(const math::Vector3& v)
{
    if (auto* t = Get()) {
        t->scale = v;
        FlushWorldTransforms(*script->m_gameObject);
    }
}

/// @name ワールド空間 property getter / setter

math::Vector3 ScriptTransformProxy::_GetWPos() const
{
    auto* t = Get(); return t ? t->worldPosition : math::Vector3::ZERO;
}

void ScriptTransformProxy::_SetWPos(const math::Vector3& v)
{
    if (auto* t = Get()) {
        GameObject& go = *script->m_gameObject;
        const math::Vector3 worldPosition = v;
        FlushWorldTransforms(go);
        const math::Quaternion localRotation = t->rotation;
        const math::Vector3 localScale = t->scale;
        SetWorldPose(go, worldPosition, t->worldRotation, t->worldScale);
        // 位置だけの編集で、非可逆な親の軸にあるローカルスケールを失わない。
        t->rotation = localRotation;
        t->scale = localScale;
        FlushWorldTransforms(go);
    }
}

math::Quaternion ScriptTransformProxy::_GetWRot() const
{
    auto* t = Get(); return t ? t->worldRotation : math::Quaternion::Identity();
}

/// @name 算出値

math::Vector3 ScriptTransformProxy::_GetFwd()   const { auto* t = Get(); return t ? t->Forward() : math::Vector3::FORWARD; }

math::Vector3 ScriptTransformProxy::_GetUp()    const { auto* t = Get(); return t ? t->Up()      : math::Vector3::UP; }

math::Vector3 ScriptTransformProxy::_GetRight() const { auto* t = Get(); return t ? t->Right()   : math::Vector3::RIGHT; }

/// @name メソッド

void ScriptTransformProxy::Translate(const math::Vector3& v) const
{
    if (auto* t = Get()) {
        t->Translate(v);
        FlushWorldTransforms(*script->m_gameObject);
    }
}


void ScriptTransformProxy::Rotate(const math::Vector3& axis, float deg) const
{
    if (auto* t = Get()) {
        // 長さゼロの軸は正規化の契約を満たさないため無視する。
        if (axis.LengthSq() < math::EPSILON * math::EPSILON) {
            return;
        }
        const auto delta = math::Quaternion::FromAxisAngle(axis.Normalized(), deg * DEG_TO_RAD);
        t->rotation = (delta * t->rotation).Normalized();
        FlushWorldTransforms(*script->m_gameObject);
    }
}


void ScriptTransformProxy::LookAt(const math::Vector3& target) const
{
    if (auto* t = Get()) {
        const math::Vector3 worldTarget = target;
        FlushWorldTransforms(*script->m_gameObject);
        t->LookAt(worldTarget);
        FlushWorldTransforms(*script->m_gameObject);
    }
}


float ScriptTransformProxy::DistanceTo(const GameObject& other) const
{
    const auto* t = Get();
    return t ? (other.transform.worldPosition - t->worldPosition).Length() : 0.0f;
}


math::Vector3 ScriptTransformProxy::DirectionTo(const GameObject& other) const
{
    const auto* t = Get();
    // 相手と重なっている間は向きが無い。距離 0 は追跡や射撃で普通に通る状態なので、
    // 「方向なし」を表す ZERO をそのまま返す (呼び出し側は既に 0 判定を持っている)。
    return t ? (other.transform.worldPosition - t->worldPosition).NormalizedOr(math::Vector3::ZERO)
             : math::Vector3::ZERO;
}


float ScriptTimeProxy::DeltaTime() const { return fbzz::Time::deltaTime; }

float ScriptTimeProxy::UnscaledDeltaTime() const { return fbzz::Time::unscaledDeltaTime; }

float ScriptTimeProxy::FixedDeltaTime() const { return fbzz::Time::fixedDeltaTime; }

float ScriptTimeProxy::Time() const { return fbzz::Time::time; }

float ScriptTimeProxy::UnscaledTime() const { return fbzz::Time::unscaledTime; }

uint64_t ScriptTimeProxy::FrameCount() const { return fbzz::Time::frameCount; }


void ScriptTimeProxy::SetTimeScale(float scale) const { fbzz::Time::SetTimeScale(scale); }

float ScriptTimeProxy::GetTimeScale() const { return fbzz::Time::GetTimeScale(); }

void ScriptTimeProxy::SetTargetFps(int fps) const { fbzz::Time::SetTargetFps(fps); }

int ScriptTimeProxy::GetTargetFps() const { return fbzz::Time::GetTargetFps(); }


void ScriptDisplayProxy::SetFullscreen(bool enabled) const
{
    if (IsEditorHostedWindow()) {
        s_editorRequestedFullscreen = enabled;
        return;
    }
    core::Application::Get().GetWindow().SetWindowMode(
        enabled ? core::WindowMode::BorderlessFullscreen : core::WindowMode::Windowed);
}


bool ScriptDisplayProxy::IsFullscreen() const
{
    if (IsEditorHostedWindow()) {
        return s_editorRequestedFullscreen;
    }
    return core::Application::Get().GetWindow().GetWindowMode()
        == core::WindowMode::BorderlessFullscreen;
}


void ScriptDisplayProxy::SetResolution(uint32_t width, uint32_t height) const
{
    if (IsEditorHostedWindow()) {
        return;
    }
    core::Application::Get().GetWindow().SetClientSize(width, height);
}


uint32_t ScriptDisplayProxy::GetWidth() const
{
    return core::Application::Get().GetWindowWidth();
}


uint32_t ScriptDisplayProxy::GetHeight() const
{
    return core::Application::Get().GetWindowHeight();
}


DisplayResolution ScriptDisplayProxy::GetMonitorSize() const
{
    DisplayResolution size;
    core::Application::Get().GetWindow().GetMonitorSize(size.width, size.height);
    return size;
}


std::vector<DisplayResolution> ScriptDisplayProxy::EnumResolutions() const
{
    const auto modes = core::Application::Get().GetWindow().EnumerateResolutions();
    std::vector<DisplayResolution> out;
    out.reserve(modes.size());
    for (const auto& [width, height] : modes) {
        out.push_back(DisplayResolution{ width, height });
    }
    return out;
}


void ScriptDisplayProxy::SetVSync(bool enabled) const
{
    core::Application::Get().GetRenderer().SetVSync(enabled);
}


bool ScriptDisplayProxy::GetVSync() const
{
    return core::Application::Get().GetRenderer().GetVSync();
}

/// @name スクリプトの描画操作
/// @brief 触る先は「実行中の RenderSettings」。Editor では Play 中しか登録されないので、
/// @brief 編集中に呼ばれた場合は静かに何もしない (ProjectSettings.toml を汚さないため)。

} // namespace fbzz::scene
