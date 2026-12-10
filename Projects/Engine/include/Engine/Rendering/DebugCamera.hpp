/// @file    DebugCamera.hpp
/// @brief   Scene View 風のデバッグカメラ。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note Input を読んで Camera を動かす操作用ラッパー。
/// @note 本番カメラデータとは分け、エディタやデバッグ描画の視点制御に使う。
#pragma once
#include <Engine/Api.hpp>

#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::renderer {

/// @brief Scene View 風の操作 (右ドラッグ=回転 / 右クリック+WASD+QE=フライ移動 (Shift で高速) /
/// @note 中ドラッグ=パン / スクロール=ドリー・ズーム / Alt+左ドラッグ=オービット)。
class DebugCamera {
public:
    Camera camera;

    float moveSpeed      = 5.0f;
    float fastMultiplier = 3.0f;
    float mouseSens      = 0.15f; ///< 1 ピクセルあたりの回転角度
    float panSensitivity = 0.003f; ///< focusDistance を基準にした 1 ピクセルあたりの移動量
    float scrollSpeed    = 1.0f; ///< 速度加算量 (focus-distance 比)
    float scrollDamping  = 10.0f; ///< 速度減衰係数 (大きいほど素早く停止)

    /// @brief 指定ターゲットへの向きから yaw / pitch とピボットを初期化する。
    FBZZ_ENGINE_API void LookAt(const math::Vector3& target);

    /// @brief 位置と回転を瞬時に移動し、内部の yaw/pitch/pivot も同期する。
    FBZZ_ENGINE_API void Teleport(const math::Vector3& pos, const math::Quaternion& rot);

    /// @brief ゲームループ毎に呼ぶ。
    /// @note viewportHovered が false のときマウスホイールを無視する。
    FBZZ_ENGINE_API void Update(float dt, bool viewportHovered = true);

    /// @brief 射影を切り替える。向きとピボットは保ち、見かけの大きさも引き継ぐ。
    FBZZ_ENGINE_API void SetProjection(ProjectionMode mode);

    /// @brief ピボットからカメラを引く距離 (= 視点の前後位置)。
    /// @note 正投影は near 平面より手前が消えるため、見えている幅ぶん余分に引いて手前の壁が
    /// @note 突然欠けないようにする。ただし far の半分までは引かない: シャドウカスケードや
    /// @note 距離カリングは「カメラからの距離」で効くため、数百単位引くと影が丸ごと消える。
    [[nodiscard]] float ViewDistance() const noexcept {
        if (!IsOrthographicProjection(camera.m_projection)) {
            return m_focusDistance;
        }
        const float pullback = camera.m_orthoHeight * 2.0f;
        return pullback > m_focusDistance ? pullback : m_focusDistance;
    }

    /// @brief オービットの中心と注視距離。
    /// @note ナビゲーションギズモが「今のピボットを保ったまま視点だけ回す」ために外部から参照
    /// @note する。無いと Teleport のたびに寄り引きが変わってしまう。
    [[nodiscard]] const math::Vector3& Pivot()         const noexcept { return m_pivot; }
    [[nodiscard]] float                FocusDistance() const noexcept { return m_focusDistance; }

private:
    float         m_yaw           = 0.0f;
    float         m_pitch         = 0.0f;
    float         m_focusDistance = 10.0f;
    math::Vector3 m_pivot         = {};
    float         m_dollyVelocity = 0.0f; ///< 秒あたりの移動量

    /// @brief yaw / pitch からカメラの回転を作る。位置は変えない。
    FBZZ_ENGINE_API void ApplyRotation();
    /// @brief ドリー速度ぶん注視距離を縮めてカメラを前後させ、速度を scrollDamping で減衰させる。正投影では何もしない。
    /// @param[in] dt 前フレームからの経過時間 [秒]。
    FBZZ_ENGINE_API void ApplyDolly(float dt);
    /// @brief ピボットと向きからカメラ位置を組み直す (射影によって引く距離が変わる)。
    FBZZ_ENGINE_API void RepositionFromPivot();
    /// @brief ホイールの回転量をドリー速度 (透視) または正投影の拡縮へ変換する。
    void ApplyScrollZoom(float scroll, bool ortho);
    /// @brief マウス移動量でカメラを平行移動し、ピボットを追従させる。
    void PanByMouse(const math::Vector2& mouseDelta, float panRef);
    /// @brief マウス移動量を yaw / pitch へ足してカメラの回転を更新する。
    void LookByMouse(const math::Vector2& mouseDelta);
    /// @brief WASDQE の押下状態からフライ移動を適用する。
    void FlyByKeys(float dt, bool fast);
};

} // namespace fbzz::renderer
