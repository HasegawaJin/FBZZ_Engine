/// @file    FiberMotionHistory.hpp
/// @brief   ビューごとの繊維変形履歴。GPU 資源は所有しない。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#pragma once
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>

namespace fbzz::renderer {

struct FiberDeformationState {
    math::Matrix4 m_world = math::Matrix4::Identity();  ///< 繊維を持つオブジェクトのワールド行列。
    math::Vector3 m_wind{};  ///< 風の向きと強さ。
    float m_time = 0.0f;  ///< アニメーションの時刻 [s]。
    float m_turbulence = 0.0f;  ///< 乱流の強さ。
    float m_pulseFrequency = 0.0f;  ///< 脈動の周波数。
    float m_length = 0.0f;  ///< 繊維の長さ。
    float m_windResponse = 0.0f;  ///< 風への応答の強さ。
    float m_maxBend = 0.0f;  ///< 曲がりの最大量。
    float m_gravityBend = 0.0f;  ///< 重力による曲がりの量。
    int m_mode = 0;  ///< 変形のモード。
    int m_shellCount = 1;  ///< シェルの層数。
};

struct FiberMotionHistory {
    uint64_t m_viewKey = 0;  ///< 履歴を持つビューのキー。
    uint64_t m_surfaceKey = 0;  ///< 履歴を持つ表面のキー。
    uint64_t m_resourceVersion = 0;  ///< 表面の資源のバージョン。
    uint64_t m_frame = 0;  ///< 履歴を更新したフレーム番号。
    bool m_initialized = false;  ///< 初期化済みか。
    bool m_valid = false;  ///< m_previous が使えるか。
    FiberDeformationState m_current;  ///< 今フレームの変形状態。
    FiberDeformationState m_previous;  ///< 前フレームの変形状態。モーションベクターに使う。

    /// @note 同一フレームの再描画では履歴を進めない。欠落・時刻巻戻し・方式変更は速度をリセットする。
    /// @see https://developer.nvidia.com/gpugems/gpugems3/part-iv-image-effects/chapter-27-motion-blur-post-processing-effect
    void Advance(uint64_t frame, const FiberDeformationState& state)
    {
        if (m_initialized && m_frame == frame) {
            return;
        }
        m_valid = m_initialized && frame > m_frame && frame - m_frame == 1
            && state.m_time >= m_current.m_time
            && state.m_mode == m_current.m_mode && state.m_shellCount == m_current.m_shellCount;
        m_previous = m_valid ? m_current : state;
        m_current = state;
        m_frame = frame;
        m_initialized = true;
    }
};

} // namespace fbzz::renderer
