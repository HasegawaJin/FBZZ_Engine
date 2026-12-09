/// @file    ManagedServiceCamera.cpp
/// @brief   カメラの設定と座標投影のサービス経路。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "../ManagedServiceRoutes.hpp"
#include "../ManagedServiceSelectors.hpp"

#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptCameraProxy.hpp>
#include <Engine/Scene/Scripting/ScriptRuntime.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>

namespace fbzz::scene::managed_detail {

namespace {

/// @brief ベクトルを正規化する。
/// @param[in] value 正規化するベクトル。
/// @param[out] output 成功時は単位ベクトル。
/// @return 有限で長さが 0 でなければ true。
bool NormalizeVector(const math::Vector3& value, math::Vector3& output)
{
    const float length = value.Length();
    if (!math::IsFinite(value) || !std::isfinite(length) || math::NearlyZero(length)) {
        return false;
    }
    output = value / length;
    return math::IsFinite(output);
}

/// @note Perspective の DirectX depth を解析的に戻し、極端な行列で Inverse の MathContract を発火させない。
/// @param[in] target 対象のオブジェクト。
/// @param[in] selector 座標変換か可視判定の selector。
/// @param[in] request 呼び出しの要求。読み取りの flags だけを受け付ける。
/// @param[in] arguments 検証前の引数。
/// @param[out] output 応答。無効なカメラや投影できない入力では、selector ごとの既定値を返す。
/// @return 引数の形が不正なら INVALID_ARGUMENT、対象に CameraComponent が無ければ NOT_FOUND。
ManagedBridgeStatus CameraProjection(GameObject& target, CameraSelector selector, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    const auto& values = arguments.values;
    const size_t expected = selector == CameraSelector::SCREEN_POINT_TO_RAY ? 2 : 3;
    if (request.flags != 1 || arguments.integer || arguments.relatedId || !arguments.text.empty() || values.size() != expected) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto* component = target.GetComponent<CameraComponent>();
    if (!component) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const bool tryResult = selector == CameraSelector::IS_VISIBLE || selector == CameraSelector::TRY_WORLD_TO_VIEWPORT_POINT
        || selector == CameraSelector::TRY_VIEWPORT_TO_WORLD_POINT;
    output.integer = 0;
    if (!tryResult) {
        output.values.assign(selector == CameraSelector::SCREEN_POINT_TO_RAY ? 6 : 3, 0.0f);
    }
    // 無効なカメラは先に設定したフォールバック出力を返す。
    if (!component->enabled || !target.activeInHierarchy()) {
        return ManagedBridgeStatus::OK;
    }

    // 投影に必要なレンズ設定と、前後のクリップ面の順序を確認する。
    if (!std::isfinite(component->fovY) || component->fovY <= 0 || component->fovY >= 180
        || !std::isfinite(component->aspectRatio) || component->aspectRatio <= math::EPSILON) {
        return ManagedBridgeStatus::OK;
    }
    if (!std::isfinite(component->nearZ) || component->nearZ <= 0
        || !std::isfinite(component->farZ) || component->farZ <= component->nearZ) {
        return ManagedBridgeStatus::OK;
    }

    const auto& pose = target.transform;
    const math::Vector3 rawForward = pose.worldRotation * math::Vector3::FORWARD;
    const math::Vector3 rawRight = pose.worldRotation * math::Vector3::RIGHT;
    const math::Vector3 rawUp = pose.worldRotation * math::Vector3::UP;
    math::Vector3 forward, right;
    if (!math::IsFinite(pose.worldPosition) || !NormalizeVector((pose.worldPosition + rawForward) - pose.worldPosition, forward)
        || !NormalizeVector(math::Vector3::Cross(rawUp, forward), right)) {
        return ManagedBridgeStatus::OK;
    }
    const math::Vector3 up = math::Vector3::Cross(forward, right);
    const float yScale = 1.0f / std::tan(math::ToRad(component->fovY) * 0.5f);
    const float xScale = yScale / component->aspectRatio;
    const float q = component->farZ / (component->farZ - component->nearZ);
    const float zBias = -component->nearZ * component->farZ / (component->farZ - component->nearZ);
    if (!std::isfinite(xScale) || !std::isfinite(yScale) || xScale == 0 || yScale == 0 || !std::isfinite(q) || !std::isfinite(zBias)) {
        return ManagedBridgeStatus::OK;
    }
    // ビューポートの大きさから、画面座標を逆投影する関数を用意する。
    const auto runtime = ScriptRuntime::GetCurrent();
    const float width = static_cast<float>(std::max(runtime.viewportWidth, 1u));
    const float height = static_cast<float>(std::max(runtime.viewportHeight, 1u));
    const auto unproject = [&](float x, float y, float z, math::Vector3& result) {
        const float nx = (x / width) * 2.0f - 1.0f;
        const float ny = 1.0f - (y / height) * 2.0f;
        const float denominator = q - std::clamp(z, 0.0f, 1.0f);
        if (!std::isfinite(nx) || !std::isfinite(ny) || denominator == 0 || !std::isfinite(denominator)) {
            return false;
        }
        const float depth = -zBias / denominator;
        const math::Vector3 candidate = pose.worldPosition + forward * depth + right * (nx * depth / xScale) + up * (ny * depth / yScale);
        if (!math::IsFinite(candidate)) {
            return false;
        }
        result = candidate;
        return true;
    };
    math::Vector3 value;
    // 画面座標からワールド座標への変換。
    if (selector == CameraSelector::SCREEN_TO_WORLD_POINT) {
        if (unproject(values[0], values[1], values[2], value)) {
            output.values = {value.x, value.y, value.z};
        }
    // 近い面と遠い面の 2 点から、光線の始点と方向を作る。
    } else if (selector == CameraSelector::SCREEN_POINT_TO_RAY) {
        math::Vector3 near = math::Vector3::ZERO, far = math::Vector3::ZERO, direction = math::Vector3::ZERO;
        if (unproject(values[0], values[1], 0, near) && unproject(values[0], values[1], 1, far)) {
            (void)NormalizeVector(far - near, direction);
        }
        output.values = {near.x, near.y, near.z, direction.x, direction.y, direction.z};
    // ビューポート座標と距離から、ワールド座標を求める。
    } else if (selector == CameraSelector::TRY_VIEWPORT_TO_WORLD_POINT) {
        if (values[2] <= 0) {
            return ManagedBridgeStatus::OK;
        }
        const float halfHeight = std::tan(math::ToRad(component->fovY) * 0.5f) * values[2];
        value = pose.worldPosition + rawForward * values[2]
            + rawRight * ((values[0] * 2.0f - 1.0f) * halfHeight * component->aspectRatio)
            + rawUp * ((1.0f - values[1] * 2.0f) * halfHeight);
        if (math::IsFinite(value)) {
            output.integer = 1;
            output.values = {value.x, value.y, value.z};
        }
    } else {
        // 元の world projection と同じ行列の演算順を維持する。LookAt の正規化前提は上で検証済み。
        renderer::Camera camera;
        camera.m_position = pose.worldPosition;
        camera.m_rotation = pose.worldRotation;
        camera.m_fovY = component->fovY;
        camera.m_aspect = component->aspectRatio;
        camera.m_near = component->nearZ;
        camera.m_far = component->farZ;
        // ワールド座標をクリップ空間へ投影し、画面・ビューポート座標へ直す。
        const math::Vector4 clip = camera.GetViewProjection() * math::Vector4(values[0], values[1], values[2], 1);
        if (!std::isfinite(clip.w) || clip.w <= 0.000001f) {
            return ManagedBridgeStatus::OK;
        }
        value = {0.5f + 0.5f * clip.x / clip.w, 0.5f - 0.5f * clip.y / clip.w, clip.z / clip.w};
        if (!math::IsFinite(value)) {
            return ManagedBridgeStatus::OK;
        }
        // セレクターごとに、可視判定・ビューポート座標・画面座標のどれかを書き出す。
        if (selector == CameraSelector::IS_VISIBLE) {
            output.integer = value.x >= 0 && value.x <= 1 && value.y >= 0 && value.y <= 1 && value.z >= 0 && value.z <= 1 ? 1 : 0;
        }
        else if (selector == CameraSelector::TRY_WORLD_TO_VIEWPORT_POINT) {
            output.integer = 1;
            output.values = {value.x, value.y, value.z};
        }
        else {
            value.x *= width;
            value.y *= height;
            if (math::IsFinite(value)) {
                output.values = {value.x, value.y, value.z};
            }
        }
    }
    return ManagedBridgeStatus::OK;
}

}

ManagedBridgeStatus RunManagedCameraService(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    // 引数を取り出し、対象に CameraComponent が付いていることを確かめる。
    const auto& values = arguments.values;
    const auto& text = arguments.text;
    const int64_t integer = arguments.integer;
    if (!target.GetComponent<CameraComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto selector = static_cast<CameraSelector>(request.index);
    switch (selector) {
    // 座標変換と可視判定は、行列を使う専用の関数が引数の検証も行う。
    case CameraSelector::WORLD_TO_SCREEN_POINT:
    case CameraSelector::SCREEN_TO_WORLD_POINT:
    case CameraSelector::IS_VISIBLE:
    case CameraSelector::SCREEN_POINT_TO_RAY:
    case CameraSelector::TRY_WORLD_TO_VIEWPORT_POINT:
    case CameraSelector::TRY_VIEWPORT_TO_WORLD_POINT:
        return CameraProjection(target, selector, request, arguments, output);
    // メインカメラの切り替えと、レンズ・描画設定の書き込み。
    case CameraSelector::SET_AS_MAIN: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptCameraProxy>(view).SetAsMain();
        break;
    }
    case CameraSelector::SET_FOV: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (values[0] <= 0 || values[0] >= 180) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptCameraProxy>(view).SetFOV(values[0]);
        break;
    }
    case CameraSelector::SET_ASPECT_RATIO: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (values[0] <= math::EPSILON) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptCameraProxy>(view).SetAspectRatio(values[0]);
        break;
    }
    case CameraSelector::SET_NEAR_FAR: {
        if (!MatchesServiceArguments(request, arguments, 0u, 2, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (values[0] <= 0 || values[1] <= values[0] || !std::isfinite(values[0] * values[1] / (values[1] - values[0]))) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptCameraProxy>(view).SetNearFar(values[0], values[1]);
        break;
    }
    case CameraSelector::SET_CULLING_MASK: {
        if (request.flags != 0u || !values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer < 0 || integer > UINT32_MAX) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptCameraProxy>(view).SetCullingMask(static_cast<uint32_t>(integer));
        break;
    }
    case CameraSelector::SET_BACKGROUND_COLOR: {
        if (!MatchesServiceArguments(request, arguments, 0u, 4, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptCameraProxy>(view).SetBackgroundColor(math::Vector4{values[0], values[1], values[2], values[3]});
        break;
    }
    case CameraSelector::SET_CLEAR_MODE: {
        if (request.flags != 0u || !values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer < 0 || integer > 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptCameraProxy>(view).SetClearMode(static_cast<renderer::CameraClearMode>(integer));
        break;
    }
    // レンズ・描画設定の読み取りと、メインカメラかどうか。
    case CameraSelector::GET_FOV: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptCameraProxy>(view).GetFOV()};
        break;
    }
    case CameraSelector::GET_NEAR_Z: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptCameraProxy>(view).GetNearZ()};
        break;
    }
    case CameraSelector::GET_FAR_Z: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptCameraProxy>(view).GetFarZ()};
        break;
    }
    case CameraSelector::GET_ASPECT_RATIO: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptCameraProxy>(view).GetAspectRatio()};
        break;
    }
    case CameraSelector::GET_CULLING_MASK: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptCameraProxy>(view).GetCullingMask());
        break;
    }
    case CameraSelector::GET_BACKGROUND_COLOR: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto color = ScriptProxyFor<ScriptCameraProxy>(view).GetBackgroundColor();
        output.values = {color.x, color.y, color.z, color.w};
        break;
    }
    case CameraSelector::GET_CLEAR_MODE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptCameraProxy>(view).GetClearMode());
        break;
    }
    case CameraSelector::IS_MAIN: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptCameraProxy>(view).IsMain());
        break;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}

}
