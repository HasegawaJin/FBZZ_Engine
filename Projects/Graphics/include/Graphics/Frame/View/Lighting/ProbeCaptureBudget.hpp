/// @file    ProbeCaptureBudget.hpp
/// @brief   Shared frame limits and fair owner cursors for atomic probe capture attempts.
/// @author  Hasegawa Jin
/// @date    2026-10-02
#pragma once
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <cstdint>

namespace fbzz::renderer {

/// @note One attempt includes all six faces and convolution; failure also spends its slot. No partially updated cube is published.
/// @see Docs/design/RayTracing.md Probe updates share a frame budget across views.
class ProbeCaptureBudget {
public:
    /// @brief 試行回数の窓を更新する。フレームまたは資源世代が変わっていたら試行回数を 0 に戻す。
    /// @param[in] frameSerial   物理フレームの通し番号。
    /// @param[in] resourceEpoch 資源管理器の世代の印。
    /// @note CanAttempt の前に、フレームごと (同じ値なら何度呼んでもよい) に呼ぶ。
    void BeginFrame(uint64_t frameSerial, ResourceEpoch resourceEpoch)
    {
        if (!m_hasFrame || frameSerial != m_frameSerial || resourceEpoch != m_resourceEpoch) {
            m_hasFrame = true;
            m_frameSerial = frameSerial;
            m_resourceEpoch = resourceEpoch;
            m_attempts = 0;
        }
    }

    /// @brief 現在の窓でさらに試行できるか。状態は変えない。
    /// @param[in] limit 1 窓あたりの試行回数の上限。
    [[nodiscard]] bool CanAttempt(uint32_t limit) const
    {
        return m_attempts < limit;
    }

    /// @brief 試行を 1 回数え、カーソルを試行した対象へ進める。
    /// @param[in] sceneGeneration 対象を含むシーンの描画世代。
    /// @param[in] ownerIndex 対象の所有者番号。
    /// @param[in] ownerGeneration 対象の所有者の世代。
    void MarkAttempt(uint64_t sceneGeneration, uint32_t ownerIndex, uint32_t ownerGeneration)
    {
        ++m_attempts;
        m_sceneGeneration = sceneGeneration;
        m_ownerIndex = ownerIndex;
        m_ownerGeneration = ownerGeneration;
        m_hasCursor = true;
    }

    /// @brief 対象がカーソルより後ろ (まだ試行していない側) にあるか。
    /// @param[in] sceneGeneration 対象を含むシーンの描画世代。
    /// @param[in] ownerIndex 対象の所有者番号。
    /// @param[in] ownerGeneration 対象の所有者の世代。
    /// @return カーソルが無い、シーン世代が違う、または番号・世代が大きければ true。
    [[nodiscard]] bool IsAfterCursor(uint64_t sceneGeneration, uint32_t ownerIndex, uint32_t ownerGeneration) const
    {
        return !m_hasCursor || sceneGeneration != m_sceneGeneration || ownerIndex > m_ownerIndex
            || (ownerIndex == m_ownerIndex && ownerGeneration > m_ownerGeneration);
    }

private:
    ResourceEpoch m_resourceEpoch; ///< 窓を開いた時点の資源管理器の世代の印。
    uint64_t m_frameSerial = 0; ///< 窓を開いた物理フレームの通し番号。
    uint64_t m_sceneGeneration = 0; ///< カーソルを置いたシーンの描画世代。
    uint32_t m_attempts = 0, m_ownerIndex = 0, m_ownerGeneration = 0;  ///< 窓内の試行回数と、カーソル (最後に試行した対象) の所有者番号・世代。
    bool m_hasFrame = false, m_hasCursor = false;  ///< 窓を開いたか、カーソルを置いたか。
};

} // namespace fbzz::renderer
