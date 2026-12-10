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
#include <optional>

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

/// @brief 投影に使うカメラの位置・向きとレンズの係数。
struct CameraFrame {
    math::Vector3 position;    ///< カメラのワールド位置。
    math::Vector3 rawForward;  ///< 回転だけから求めた前方向 (正規化前)。
    math::Vector3 rawRight;    ///< 回転だけから求めた右方向 (正規化前)。
    math::Vector3 rawUp;       ///< 回転だけから求めた上方向 (正規化前)。
    math::Vector3 forward;     ///< 正規化した前方向。
    math::Vector3 right;       ///< 正規化した右方向。
    math::Vector3 up;          ///< 正規化した上方向。
    float xScale = 0;          ///< 横方向の投影の係数。
    float yScale = 0;          ///< 縦方向の投影の係数。
    float q = 0;               ///< DirectX の depth の係数 far / (far - near)。
    float zBias = 0;           ///< DirectX の depth のバイアス -near * far / (far - near)。
};

/// @brief 投影に必要なレンズ設定 (視野角・縦横比・前後のクリップ面の順序) が有効か返す。
bool IsLensValid(const CameraComponent& component)
{
    if (!std::isfinite(component.fovY) || component.fovY <= 0 || component.fovY >= 180
        || !std::isfinite(component.aspectRatio) || component.aspectRatio <= math::EPSILON) {
        return false;
    }
    return std::isfinite(component.nearZ) && component.nearZ > 0 && std::isfinite(component.farZ) && component.farZ > component.nearZ;
}

/// @brief カメラの姿勢とレンズから、投影の座標軸と係数を作る。
/// @param[in] component 対象のカメラ。レンズ設定は有効であること。
/// @param[in] target カメラを持つオブジェクト。
/// @param[out] frame 成功時の座標軸と係数。
/// @return 姿勢が有限で、軸が正規化でき、係数が有限なら true。
bool BuildCameraFrame(const CameraComponent& component, const GameObject& target, CameraFrame& frame)
{
    const auto& pose = target.transform;
    frame.position = pose.worldPosition;
    frame.rawForward = pose.worldRotation * math::Vector3::FORWARD;
    frame.rawRight = pose.worldRotation * math::Vector3::RIGHT;
    frame.rawUp = pose.worldRotation * math::Vector3::UP;
    if (!math::IsFinite(pose.worldPosition) || !NormalizeVector((pose.worldPosition + frame.rawForward) - pose.worldPosition, frame.forward)
        || !NormalizeVector(math::Vector3::Cross(frame.rawUp, frame.forward), frame.right)) {
        return false;
    }
    frame.up = math::Vector3::Cross(frame.forward, frame.right);
    frame.yScale = 1.0f / std::tan(math::ToRad(component.fovY) * 0.5f);
    frame.xScale = frame.yScale / component.aspectRatio;
    frame.q = component.farZ / (component.farZ - component.nearZ);
    frame.zBias = -component.nearZ * component.farZ / (component.farZ - component.nearZ);
    return std::isfinite(frame.xScale) && std::isfinite(frame.yScale) && frame.xScale != 0 && frame.yScale != 0
        && std::isfinite(frame.q) && std::isfinite(frame.zBias);
}

/// @brief ビューポートの大きさを持ち、画面座標を逆投影する。
struct ScreenProjector {
    CameraFrame frame;   ///< 投影の座標軸と係数。
    float width = 1;     ///< ビューポートの幅 [px]。
    float height = 1;    ///< ビューポートの高さ [px]。

    /// @brief 画面座標 (x, y) と depth 比 z をワールド座標へ戻す。
    /// @param[out] result 成功時のワールド座標。
    /// @return 計算が有限なら true。
    bool Unproject(float x, float y, float z, math::Vector3& result) const
    {
        const float nx = (x / width) * 2.0f - 1.0f;
        const float ny = 1.0f - (y / height) * 2.0f;
        const float denominator = frame.q - std::clamp(z, 0.0f, 1.0f);
        if (!std::isfinite(nx) || !std::isfinite(ny) || denominator == 0 || !std::isfinite(denominator)) {
            return false;
        }
        const float depth = -frame.zBias / denominator;
        const math::Vector3 candidate = frame.position + frame.forward * depth + frame.right * (nx * depth / frame.xScale)
            + frame.up * (ny * depth / frame.yScale);
        if (!math::IsFinite(candidate)) {
            return false;
        }
        result = candidate;
        return true;
    }
};

/// @brief 近い面と遠い面の 2 点から、光線の始点と方向を作る。
void ScreenPointToRay(const ScreenProjector& projector, const std::vector<float>& values, ManagedServiceResult& output)
{
    math::Vector3 near = math::Vector3::ZERO, far = math::Vector3::ZERO, direction = math::Vector3::ZERO;
    if (projector.Unproject(values[0], values[1], 0, near) && projector.Unproject(values[0], values[1], 1, far)) {
        (void)NormalizeVector(far - near, direction);
    }
    output.values = {near.x, near.y, near.z, direction.x, direction.y, direction.z};
}

/// @brief ビューポート座標と距離から、ワールド座標を求める。
void ViewportToWorldPoint(const CameraFrame& frame, const CameraComponent& component, const std::vector<float>& values, ManagedServiceResult& output)
{
    if (values[2] <= 0) {
        return;
    }
    const float halfHeight = std::tan(math::ToRad(component.fovY) * 0.5f) * values[2];
    const math::Vector3 value = frame.position + frame.rawForward * values[2]
        + frame.rawRight * ((values[0] * 2.0f - 1.0f) * halfHeight * component.aspectRatio)
        + frame.rawUp * ((1.0f - values[1] * 2.0f) * halfHeight);
    if (math::IsFinite(value)) {
        output.integer = 1;
        output.values = {value.x, value.y, value.z};
    }
}

/// @brief ワールド座標をクリップ空間へ投影し、可視判定・ビューポート座標・画面座標のどれかを書き出す。
/// @param[in] projector ビューポートの大きさと座標軸。
/// @param[in] target カメラを持つオブジェクト。
/// @param[in] component 対象のカメラ。
/// @param[in] selector IS_VISIBLE / TRY_WORLD_TO_VIEWPORT_POINT / WORLD_TO_SCREEN_POINT のどれか。
/// @param[in] values ワールド座標。
/// @param[out] output 応答。投影できないときは変更しない。
void ProjectWorldPoint(const ScreenProjector& projector, const GameObject& target, const CameraComponent& component,
    CameraSelector selector, const std::vector<float>& values, ManagedServiceResult& output)
{
    // 元の world projection と同じ行列の演算順を維持する。LookAt の正規化前提は呼び出し側で検証済み。
    renderer::Camera camera;
    camera.m_position = target.transform.worldPosition;
    camera.m_rotation = target.transform.worldRotation;
    camera.m_fovY = component.fovY;
    camera.m_aspect = component.aspectRatio;
    camera.m_near = component.nearZ;
    camera.m_far = component.farZ;
    const math::Vector4 clip = camera.GetViewProjection() * math::Vector4(values[0], values[1], values[2], 1);
    if (!std::isfinite(clip.w) || clip.w <= 0.000001f) {
        return;
    }
    math::Vector3 value{0.5f + 0.5f * clip.x / clip.w, 0.5f - 0.5f * clip.y / clip.w, clip.z / clip.w};
    if (!math::IsFinite(value)) {
        return;
    }
    if (selector == CameraSelector::IS_VISIBLE) {
        output.integer = value.x >= 0 && value.x <= 1 && value.y >= 0 && value.y <= 1 && value.z >= 0 && value.z <= 1 ? 1 : 0;
        return;
    }
    if (selector == CameraSelector::TRY_WORLD_TO_VIEWPORT_POINT) {
        output.integer = 1;
        output.values = {value.x, value.y, value.z};
        return;
    }
    value.x *= projector.width;
    value.y *= projector.height;
    if (math::IsFinite(value)) {
        output.values = {value.x, value.y, value.z};
    }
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
    // 無効なカメラ・レンズ・姿勢は、先に設定したフォールバック出力を返す。
    ScreenProjector projector;
    if (!component->enabled || !target.activeInHierarchy() || !IsLensValid(*component) || !BuildCameraFrame(*component, target, projector.frame)) {
        return ManagedBridgeStatus::OK;
    }
    // ビューポートの大きさから、画面座標を逆投影する準備をする。
    const auto runtime = ScriptRuntime::GetCurrent();
    projector.width = static_cast<float>(std::max(runtime.viewportWidth, 1u));
    projector.height = static_cast<float>(std::max(runtime.viewportHeight, 1u));
    math::Vector3 value;
    switch (selector) {
    case CameraSelector::SCREEN_TO_WORLD_POINT:
        if (projector.Unproject(values[0], values[1], values[2], value)) {
            output.values = {value.x, value.y, value.z};
        }
        break;
    case CameraSelector::SCREEN_POINT_TO_RAY:
        ScreenPointToRay(projector, values, output);
        break;
    case CameraSelector::TRY_VIEWPORT_TO_WORLD_POINT:
        ViewportToWorldPoint(projector.frame, *component, values, output);
        break;
    default:
        ProjectWorldPoint(projector, target, *component, selector, values, output);
        break;
    }
    return ManagedBridgeStatus::OK;
}

/// @brief 引数の検証が通れば action を実行して OK を返す。通らなければ INVALID_ARGUMENT。
template<typename Action>
ManagedBridgeStatus RunIfValid(bool valid, Action&& action)
{
    if (!valid) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    action();
    return ManagedBridgeStatus::OK;
}

/// @brief 整数 1 つだけを受け取る書き込みの形 (数値・文字列・関連オブジェクトなし、整数は 0 以上 maximum 以下) を確かめる。
bool IsIntegerWrite(const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments, int64_t maximum)
{
    return request.flags == 0u && arguments.values.empty() && arguments.text.empty()
        && arguments.integer >= 0 && arguments.integer <= maximum && !arguments.relatedId;
}

/// @brief カメラのレンズ・描画設定の書き込み。担当外の selector は nullopt。
std::optional<ManagedBridgeStatus> WriteCamera(Script& view, const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments)
{
    const auto& values = arguments.values;
    const int64_t integer = arguments.integer;
    auto camera = ScriptProxyFor<ScriptCameraProxy>(view);
    switch (static_cast<CameraSelector>(request.index)) {
    case CameraSelector::SET_AS_MAIN:
        return RunWithArguments(request, arguments, 0u, 0, 0, [&] { camera.SetAsMain(); });
    case CameraSelector::SET_FOV:
        return RunIfValid(MatchesServiceArguments(request, arguments, 0u, 1, 0) && values[0] > 0 && values[0] < 180,
            [&] { camera.SetFOV(values[0]); });
    case CameraSelector::SET_ASPECT_RATIO:
        return RunIfValid(MatchesServiceArguments(request, arguments, 0u, 1, 0) && values[0] > math::EPSILON,
            [&] { camera.SetAspectRatio(values[0]); });
    case CameraSelector::SET_NEAR_FAR:
        return RunIfValid(MatchesServiceArguments(request, arguments, 0u, 2, 0) && values[0] > 0 && values[1] > values[0]
            && std::isfinite(values[0] * values[1] / (values[1] - values[0])), [&] { camera.SetNearFar(values[0], values[1]); });
    case CameraSelector::SET_CULLING_MASK:
        return RunIfValid(IsIntegerWrite(request, arguments, UINT32_MAX), [&] { camera.SetCullingMask(static_cast<uint32_t>(integer)); });
    case CameraSelector::SET_BACKGROUND_COLOR:
        return RunWithArguments(request, arguments, 0u, 4, 0,
            [&] { camera.SetBackgroundColor(math::Vector4{values[0], values[1], values[2], values[3]}); });
    case CameraSelector::SET_CLEAR_MODE:
        return RunIfValid(IsIntegerWrite(request, arguments, 1), [&] { camera.SetClearMode(static_cast<renderer::CameraClearMode>(integer)); });
    default:
        return std::nullopt;
    }
}

/// @brief カメラのレンズ・描画設定の読み取りと、メインカメラかどうか。担当外の selector は nullopt。
std::optional<ManagedBridgeStatus> ReadCamera(Script& view, const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    ManagedServiceResult& output)
{
    auto camera = ScriptProxyFor<ScriptCameraProxy>(view);
    switch (static_cast<CameraSelector>(request.index)) {
    case CameraSelector::GET_FOV:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.values = {camera.GetFOV()}; });
    case CameraSelector::GET_NEAR_Z:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.values = {camera.GetNearZ()}; });
    case CameraSelector::GET_FAR_Z:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.values = {camera.GetFarZ()}; });
    case CameraSelector::GET_ASPECT_RATIO:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.values = {camera.GetAspectRatio()}; });
    case CameraSelector::GET_CULLING_MASK:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(camera.GetCullingMask()); });
    case CameraSelector::GET_BACKGROUND_COLOR:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto color = camera.GetBackgroundColor();
            output.values = {color.x, color.y, color.z, color.w};
        });
    case CameraSelector::GET_CLEAR_MODE:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(camera.GetClearMode()); });
    case CameraSelector::IS_MAIN:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(camera.IsMain()); });
    default:
        return std::nullopt;
    }
}

}

ManagedBridgeStatus RunManagedCameraService(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    // 対象に CameraComponent が付いていることを確かめる。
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
    default:
        break;
    }
    // メインカメラの切り替えとレンズ・描画設定の書き込み、その読み取りの順に担当を探す。
    if (const auto status = WriteCamera(view, request, arguments)) {
        return *status;
    }
    return ReadCamera(view, request, arguments, output).value_or(ManagedBridgeStatus::UNSUPPORTED);
}

}
