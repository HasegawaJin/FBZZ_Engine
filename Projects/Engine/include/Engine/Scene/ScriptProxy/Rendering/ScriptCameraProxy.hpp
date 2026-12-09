/// @file    ScriptCameraProxy.hpp
/// @brief   Script から CameraComponent を操作するショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-01

#pragma once
#include <Engine/Api.hpp>

#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>

namespace fbzz::scene {

class Script;
class GameObject;

/// @brief スクリーン座標から作ったレイ。
struct Ray {
    math::Vector3 origin; ///< カメラから作成したレイのワールド原点 [m]。
    math::Vector3 direction; ///< カメラから作成したレイのワールド方向。
};

/// @brief C# の Camera API が使う、カメラの操作口。
struct ScriptCameraProxy {
    Script* script = nullptr; ///< カメラ操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief このカメラをメインカメラにする。他のカメラは描画に使われなくなる。
    FBZZ_ENGINE_API void SetAsMain() const;
    /// @brief 垂直視野角を設定する。
    /// @param[in] fovY 垂直視野角 [度]。
    FBZZ_ENGINE_API void SetFOV(float fovY) const;
    /// @brief アスペクト比を設定する。
    /// @param[in] aspectRatio 幅 / 高さ。
    FBZZ_ENGINE_API void SetAspectRatio(float aspectRatio) const;
    /// @brief ニアクリップとファークリップの距離を設定する。
    /// @param[in] nearZ ニアクリップ距離 [m]。
    /// @param[in] farZ ファークリップ距離 [m]。
    FBZZ_ENGINE_API void SetNearFar(float nearZ, float farZ) const;
    /// @brief 描画するレイヤーを設定する。
    /// @param[in] mask 描画するレイヤーのマスク。
    FBZZ_ENGINE_API void SetCullingMask(fbzz::LayerMask mask) const;
    /// @note 何も描かれていない画素に残る色。空を描くシーンでは空が上書きするため見えない。
    /// @note RGB は 1 を超えてよい (HDR ターゲットへそのまま入り、ブルームへ乗る)。
    FBZZ_ENGINE_API void SetBackgroundColor(const math::Vector4& color) const;
    /// @note 描き始めのバッファ初期化。DepthOnly は «前に描かれた絵の上に重ねる» モードで、
    /// @note 重ねる相手が居ないカメラに指定すると前フレームの絵が残る。
    FBZZ_ENGINE_API void SetClearMode(renderer::CameraClearMode mode) const;
    /// @note 左上原点の pixel 座標と DirectX 深度。投影不能時は ZERO。
    /// @note カメラ選択は TryWorldToViewportPoint と共通。
    FBZZ_ENGINE_API math::Vector3 WorldToScreenPoint(const math::Vector3& worldPos) const;
    /// @brief スクリーン座標をワールド座標へ変換する。契約は WorldToScreenPoint の逆。
    /// @param[in] screenPos 左上原点の pixel 座標と DirectX 深度。
    /// @return ワールド座標 [m]。投影不能時は ZERO。
    FBZZ_ENGINE_API math::Vector3 ScreenToWorldPoint(const math::Vector3& screenPos) const;

    /// @note 左上原点の UV と DirectX 深度を返す。画面外も投影する。
    /// @note cameraObject 未指定時は自分のカメラ、無ければメインカメラを使う。
    /// @note カメラ不在・背後・不正値は false、outViewport は未変更。
    [[nodiscard]] FBZZ_ENGINE_API bool TryWorldToViewportPoint(const math::Vector3& worldPos,
        math::Vector3& outViewport, GameObject* cameraObject = nullptr) const;
    /// @note UV とカメラ前方への距離 [m、正数] からワールド座標を返す。
    /// @note カメラ選択は上記と同じ。失敗時は false、outWorld は未変更。
    [[nodiscard]] FBZZ_ENGINE_API bool TryViewportToWorldPoint(const math::Vector2& uv, float depth,
        math::Vector3& outWorld, GameObject* cameraObject = nullptr) const;

    /// @brief 垂直視野角 [度] を返す。
    FBZZ_ENGINE_API float GetFOV() const;
    /// @brief ニアクリップ距離 [m] を返す。
    FBZZ_ENGINE_API float GetNearZ() const;
    /// @brief ファークリップ距離 [m] を返す。
    FBZZ_ENGINE_API float GetFarZ() const;
    /// @brief アスペクト比 (幅 / 高さ) を返す。
    FBZZ_ENGINE_API float GetAspectRatio() const;
    /// @brief 描画するレイヤーのマスクを返す。
    FBZZ_ENGINE_API fbzz::LayerMask GetCullingMask() const;
    /// @brief 背景色 (RGBA) を返す。
    FBZZ_ENGINE_API math::Vector4 GetBackgroundColor() const;
    /// @brief 背景の消去方法を返す。
    FBZZ_ENGINE_API renderer::CameraClearMode GetClearMode() const;
    /// @return このカメラが描画に使われているか。SetAsMain() が他カメラを降ろすため、
    /// @note 切り替え側が「今どのカメラが有効か」を確認できる。
    FBZZ_ENGINE_API bool  IsMain() const;
    /// @brief ワールド座標がこのカメラに映るかを返す。
    /// @param[in] worldPos 調べるワールド座標 [m]。
    FBZZ_ENGINE_API bool  IsVisible(const math::Vector3& worldPos) const;
    /// @note 投影不能時は direction が ZERO のレイを返す。
    FBZZ_ENGINE_API Ray   ScreenPointToRay(float screenX, float screenY) const;
};

} // namespace fbzz::scene
