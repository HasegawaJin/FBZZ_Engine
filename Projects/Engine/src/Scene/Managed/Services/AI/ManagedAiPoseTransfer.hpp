/// @file    ManagedAiPoseTransfer.hpp
/// @brief   AI のコールバック内で、ワールド位置と回転のバッチを原子的に確定する。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#pragma once
#include <Engine/Api.hpp>
#include "../../Objects/ManagedTransformBatch.hpp"
#include "../../../Systems/Transform/WorldTransformMath.hpp"
#include <cstdint>
#include <vector>

namespace fbzz::scene::managed_detail {

/// @note メインスレッドで同期実行する。作業領域が保持するのは容量で、シーンのオブジェクトは所有しない。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/overview-of-mass-gameplay-in-unreal-engine MassEntity data-oriented calculations; FBZZ retains its existing Scene hierarchy contract.
class ManagedAiPoseTransfer {
public:
    using ObjectResolver = ManagedTransformBatch::ObjectResolver;
    /// @note AI_CROWD_STEP は index=1、integer=count、flags=0。件数ヘッダーに続き、識別情報と姿勢の 44 バイト行が並ぶ。
    /// @note 欠けたスロットは飛ばす。同一対象では最後の姿勢を使い、祖先と子孫がともに対象ならパケット全体を拒否する。
    /// @return 失敗時は対象も出力も変更しない。BUFFER_TOO_SMALL は必要な outputBytes を返す。
    FBZZ_ENGINE_API ManagedBridgeStatus Run(Scene& scene, const ManagedBridgeRequest& request,
        ManagedBridgeReply& reply, ObjectResolver resolver, void* resolverState);

private:
    static constexpr uint32_t NO_NODE = UINT32_MAX; ///< m_nodes のどこにも並んでいない。

    /// @brief パケットの 1 行を検証した結果。
    struct Entry {
        GameObject* object = nullptr; ///< 動かす対象。空行と失効した行は null。
        ManagedObjectStatus status = ManagedObjectStatus::UNSET; ///< 行ごとに返す状態。
        math::Vector3 position = math::Vector3::ZERO; ///< 対象の新しいワールド位置。
        math::Quaternion rotation = math::Quaternion::Identity(); ///< 対象の新しいワールド回転。正規化済み。
    };
    /// @brief 姿勢を計算する個体。m_rows と同じ添字で、親は必ず子より前に並ぶ。
    struct Node {
        GameObject* object = nullptr; ///< 計算する個体。
        uint32_t parent = NO_NODE; ///< 親の m_nodes 上の位置。ルートは NO_NODE。
        uint32_t end = 0; ///< 対象なら、最後の子孫の次の位置。対象でなければ 0。
    };
    /// @brief 1 個体ぶんの作業用の姿勢。
    struct Row {
        world_pose_detail::PoseLanes local; ///< ローカル姿勢。
        world_pose_detail::PoseLanes world; ///< local と親から計算したワールド姿勢。
    };

    /// @brief 前のパケットで作った m_nodes を、そのまま使えるか。
    /// @param[in] scene 今のパケットの Scene。
    /// @return Scene・世代・階層の版・行ごとの対象がすべて同じなら true。
    [[nodiscard]] bool MatchesTopology(const Scene& scene) const;
    /// @brief 対象の祖先と子孫を、親から子の順に m_nodes へ並べる。
    /// @param[in] scene 対象が属する Scene。
    /// @return 対象同士が祖先と子孫の関係にあるか、階層が壊れていれば false。
    [[nodiscard]] bool BuildTopology(const Scene& scene);
    /// @brief 対象の祖先を、ルートに近い側から m_nodes へ並べる。
    /// @param[in] scene 対象が属する Scene。
    /// @param[in] target 祖先を並べる対象。
    /// @param[out] parent 対象の親の m_nodes 上の位置。ルートなら NO_NODE。
    /// @return 祖先が別の対象か、階層が循環していれば false。
    [[nodiscard]] bool AppendAncestors(const Scene& scene, const GameObject& target, uint32_t& parent);
    /// @brief 対象とその子孫を、階層の浅い側から m_nodes へ並べる。非アクティブな子孫も含める。
    /// @param[in] scene 対象が属する Scene。
    /// @param[in] target 並べる対象。
    /// @param[in] parent 対象の親の m_nodes 上の位置。
    /// @return 階層が壊れていれば false。
    [[nodiscard]] bool AppendSubtree(const Scene& scene, GameObject& target, uint32_t parent);
    /// @brief 全個体のローカル姿勢を m_rows へ写す。
    /// @param[in] reuse 前のパケットの計算結果を使えるか。使えるなら、値が変わった個体だけに計算し直す印を付ける。
    /// @return 使えない値 (NaN・無限大・長さ 0 の回転) があれば false。
    [[nodiscard]] bool LoadRows(bool reuse);
    /// @brief 印の付いた個体とその子孫だけを計算し直す。
    /// @param[in] begin 最初の位置。
    /// @param[in] end 最後の次の位置。
    /// @return 計算結果が有限でなければ false。
    [[nodiscard]] bool RefreshRows(uint32_t begin, uint32_t end);
    /// @brief 1 個体のワールド姿勢を、ローカル姿勢と親から計算する。
    /// @param[in] index m_nodes 上の位置。
    /// @return 計算結果が有限でなければ false。
    [[nodiscard]] bool UpdateRow(uint32_t index);
    /// @brief 対象を新しい姿勢へ動かし、子孫まで計算し直す。
    /// @param[in] entry 対象と新しい姿勢。
    /// @param[in] node 対象の m_nodes 上の位置。
    /// @return 移動の前後どちらかで、計算結果が有限でなければ false。
    [[nodiscard]] bool Stage(const Entry& entry, uint32_t node);
    /// @brief 新しいワールド姿勢になるように、対象のローカル姿勢を書き換える。
    /// @param[in] entry 対象と新しい姿勢。
    /// @param[in] node 対象の m_nodes 上の位置。
    /// @return 計算の途中か結果が有限でなければ false。
    [[nodiscard]] bool MoveTarget(const Entry& entry, uint32_t node);
    /// @brief パケットの 1 行を読み、対象の解決と姿勢の検証を済ませて entry へ書く。空行と失効した行は対象なしのまま OK を返す。
    /// @param[in] row 行の先頭。識別情報と寿命に続き、位置 3 値と回転 4 値が並ぶ。
    /// @param[in] lifetime 現在の Scene の世代。行の寿命と一致しなければ SCENE_MISMATCH。
    /// @return 失敗した検証の状態。成功時は OK。
    ManagedBridgeStatus LoadEntry(Scene& scene, Entry& entry, const char* row, uint64_t lifetime, ObjectResolver resolver, void* resolverState);
    /// @brief 行の位置と回転を検証して entry へ書き、対象として登録する。値が有限でなければ INVALID_ARGUMENT。
    ManagedBridgeStatus LoadPose(Entry& entry, const char* row);
    /// @brief 階層を検証し、祖先と対象の姿勢を作業領域で計算する。1 つでも失敗すれば false。
    bool StageAll(const Scene& scene);
    /// @brief 検証済みの作業領域を実体へ公開し、行ごとの状態を出力バッファへ書く。
    void PublishEntries(const ManagedBridgeRequest& request, uint32_t count);
    std::vector<Entry> m_entries; ///< 今のパケットの行。
    std::vector<Node> m_nodes; ///< 計算する個体。先頭が祖先、その後に対象ごとの子孫が続く。
    std::vector<Row> m_rows; ///< m_nodes と同じ並びの作業用の姿勢。
    std::vector<uint8_t> m_stale; ///< m_nodes と同じ並びで、移動の前に計算し直すなら 1。
    std::vector<uint32_t> m_entryNodes; ///< m_entries と同じ並びで、対象の m_nodes 上の位置。対象がなければ NO_NODE。
    std::vector<GameObject*> m_topologyTargets; ///< m_nodes を作ったときの、行ごとの対象。
    const Scene* m_topologyScene = nullptr; ///< m_nodes を作ったときの Scene。作っていなければ null。
    uint64_t m_topologyGeneration = 0; ///< m_nodes を作ったときの Scene の世代。
    uint64_t m_topologyRevision = 0; ///< m_nodes を作ったときの階層の版。
    uint32_t m_ancestorCount = 0; ///< m_nodes の先頭にある祖先の数。
    uint32_t m_floatControl = 0; ///< m_rows を計算したときの浮動小数点の設定 (丸めの向きなど)。
    bool m_rowsReady = false; ///< m_rows に、直前のパケットで最後まで計算できた姿勢が入っているか。
    std::vector<uint32_t> m_nodeBySlot; ///< 並べる途中の、Entity の添字から m_nodes 上の位置。
    std::vector<GameObject*> m_ancestors; ///< 並べる途中の、まだ並べていない祖先。
};

}
