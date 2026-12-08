/// @file    SpatialDebugVisualization.hpp
/// @brief   UI・Operator・収集要求で共有する、Scene View の空間診断の制御。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <string>

namespace fbzz::editor {

enum class SpatialDebugTarget { RENDER, PHYSICS };

/// @brief Composable display settings; disabled controls request no snapshots.
/// @note 描画コマンドの上限は、ペアをつなぐ線を含む値コマンドの数で数える。
struct SpatialDebugTargetSettings {
    bool enabled = false; ///< 可視化するなら true。
    bool hierarchy = true; ///< 階層 (ノードの境界) を描くなら true。
    bool proxyBounds = false; ///< プロキシの境界を描くなら true。
    bool candidatePairs = false; ///< 候補ペアを描くなら true。
    int minDepth = 0; ///< 描く階層の最小の深さ。
    int maxDepth = 32; ///< 描く階層の最大の深さ。
    int maxDrawCommands = 512; ///< 1 フレームに収集する描画コマンドの上限数。
    bool selectedOnly = false; ///< 選択中のものだけ描くなら true。
    bool depthTest = false; ///< 深度テストを有効にして描くなら true。

    /// @brief 各設定値を有効な範囲へ収める。
    void Clamp()
    {
        minDepth = std::clamp(minDepth, 0, 64);
        maxDepth = std::clamp(maxDepth, minDepth, 64);
        maxDrawCommands = std::clamp(maxDrawCommands, 1, 4096);
    }

    [[nodiscard]] bool CapturesHierarchy() const { return enabled && hierarchy; }
    [[nodiscard]] bool CapturesProxyBounds() const { return enabled && proxyBounds; }
    [[nodiscard]] bool CapturesCandidatePairs() const { return enabled && candidatePairs; }
    /// @brief 収集が必要な表示が 1 つでも有効かを返す。
    [[nodiscard]] bool AnyCapture() const
    {
        return CapturesHierarchy() || CapturesProxyBounds() || CapturesCandidatePairs();
    }
};

/// @brief Editor-only state; the target selector does not disable the other target.
/// @note 状態文字列と走査結果の有無は、スナップショットの検証後に所有側の橋渡しが置き換える。
struct SpatialDebugVisualization {
    SpatialDebugTarget target = SpatialDebugTarget::PHYSICS; ///< UI で選択中の対象。
    SpatialDebugTargetSettings render; ///< Render 側の設定。
    SpatialDebugTargetSettings physics; ///< Physics 側の設定。
    std::string renderStatus = "OFF"; ///< Render 側の収集状態の表示文字列。
    std::string physicsStatus = "OFF"; ///< Physics 側の収集状態の表示文字列。
    bool renderTraversalStatusAvailable = false; ///< renderStatus が走査結果を反映しているなら true。
    bool physicsTraversalStatusAvailable = false; ///< physicsStatus が走査結果を反映しているなら true。
    uint64_t captureSceneGeneration = 0; ///< 収集したときのシーン世代。
    uint64_t physicsRequestRevision = 0; ///< Physics 側へ出した要求の版。
    bool captureRuntimeActive = false; ///< 収集がランタイム側で有効なら true。
    std::size_t renderDrawCommands = 0; ///< Render 側で収集した描画コマンド数。
    std::size_t physicsDrawCommands = 0; ///< Physics 側で収集した描画コマンド数。

    [[nodiscard]] SpatialDebugTargetSettings& Selected()
    {
        return target == SpatialDebugTarget::RENDER ? render : physics;
    }
};

} // namespace fbzz::editor
