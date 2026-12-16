/// @file    SpatialDebugVisualization.hpp
/// @brief   UI・Operator・収集要求で共有する、Scene View の物理ブロードフェーズ診断の制御。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <string>

namespace fbzz::editor {

/// @brief Composable display settings; disabled controls request no snapshots.
/// @note 描画コマンドの上限は、ペアをつなぐ線を含む値コマンドの数で数える。
struct SpatialDebugSettings {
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

/// @brief Editor だけが持つ診断の状態。プロジェクトの描画設定には保存しない。
/// @note 状態文字列は、スナップショットの検証後に所有側の橋渡しが置き換える。
struct SpatialDebugVisualization {
    SpatialDebugSettings settings; ///< 表示内容の設定。
    std::string status = "OFF"; ///< 収集状態の表示文字列。
    uint64_t captureSceneGeneration = 0; ///< 収集したときのシーン世代。
    uint64_t requestRevision = 0; ///< 物理側へ出した要求の版。
    bool captureRuntimeActive = false; ///< 収集がランタイム側で有効なら true。
    std::size_t drawCommands = 0; ///< 最後に出した描画コマンド数。
};

} // namespace fbzz::editor
