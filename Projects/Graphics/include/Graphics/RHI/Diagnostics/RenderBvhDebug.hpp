/// @file    RenderBvhDebug.hpp
/// @brief   本番の影候補 BVH を対象にした、容量上限つきの値による診断。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once
#include <Graphics/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace fbzz::renderer {

inline constexpr uint32_t RENDER_BVH_DEBUG_MAX_NODES = 4096;
inline constexpr uint32_t RENDER_BVH_DEBUG_MAX_SELECTION_SOURCES = 4096;
/// @brief 親が無いノードを表す番号。
inline constexpr uint32_t RENDER_BVH_DEBUG_NO_NODE = std::numeric_limits<uint32_t>::max();

enum class RenderBvhDebugAvailability : uint8_t {
    WAITING, READY, LINEAR_MODE, NO_CURRENT_TREE, NO_SHADOW_VOLUMES, NUMERIC_FALLBACK, VALIDATION_FAILED
};
enum class RenderBvhDebugPartition : uint8_t { STATIC, DYNAMIC };
enum class RenderBvhDebugState : uint8_t { UNOBSERVED, VISITED, REJECTED, CANDIDATE };

struct RenderBvhDebugRequest {
    bool enabled = false;  ///< BVH デバッグの取得を要求するか。
    uint64_t sceneGeneration = 0;  ///< 対象にするシーンの描画世代。
    /// @note 出力 ID が 0 でなければ、そのレンダーターゲットの世代だけを取得する。0 ならどのビューでも受け付ける。
    uint32_t viewOutputId = 0, viewOutputGeneration = 0;
    /// @note maxNodes はコピーする数だけでなく調べる階層ノード数も制限する。深さの絞り込みにより、出力が埋まる前に作業量が尽きることがある。
    uint32_t minDepth = 0, maxDepth = 32, maxNodes = 512;
    bool selectedOnly = false;  ///< 選択中のオブジェクトの経路だけを対象にするか。
    /// @note UINT32_MAX は選択エンティティなし。世代 0 は有効なエンティティ世代。
    uint32_t sourceIndex = std::numeric_limits<uint32_t>::max(), sourceGeneration = 0;
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const RenderBvhDebugRequest&) const = default;
};

/// @note 境界は実際の木から取ったワールド空間の値。parentIndex は絞り込みで除外されていても、その分割の元の木を指す。
/// @note VISITED は残った内部ノード、REJECTED は境界・球の棄却を観測したノード、CANDIDATE は観測した葉が和集合クエリを通過したことを表す。
/// @note UNOBSERVED には、祖先が棄却されて飛ばした子孫を含む。それらの子孫には状態を推測しない。
struct RenderBvhDebugNode {
    math::Vector3 low{}, high{};  ///< ノード AABB の最小点と最大点 (ワールド空間 [m])。
    uint32_t nodeIndex = 0, parentIndex = RENDER_BVH_DEBUG_NO_NODE, depth = 0;  ///< ノード番号・親ノード番号・深さ。
    uint32_t sourceIndex = 0, sourceGeneration = 0;  ///< 元オブジェクトの番号と世代。
    RenderBvhDebugPartition partition = RenderBvhDebugPartition::STATIC;  ///< ノードが属する分割 (静的・動的など)。
    RenderBvhDebugState state = RenderBvhDebugState::UNOBSERVED;  ///< ノードの探索状態。
    bool leaf = false, skinned = false, selectedPath = false;  ///< 葉か・スキンメッシュか・選択経路上にあるか。
};

/// @note 値だけを持つ。描画/UI の境界をまたいで Scene・コンポーネント・RenderInputs・資源・木の所有者を保持しない。
/// @note 観測は 1 つの本番の影ライトボリュームの和集合に属し、カメラの可視性や個別ライトのクエリとは別。
struct RenderBvhDebugSnapshot {
    RenderBvhDebugAvailability availability = RenderBvhDebugAvailability::WAITING;  ///< スナップショットの取得状況。
    uint64_t requestRevision = 0, sceneGeneration = 0, snapshotSerial = 0;  ///< 要求の版・シーン世代・スナップショットの通し番号。
    uint64_t frameStamp = 0, contextFrameStamp = 0;  ///< 取得したフレームの印。
    uint32_t viewOutputId = 0, viewOutputGeneration = 0;  ///< 表示先ビューの出力番号と世代。
    uint32_t shadowVolumeCount = 0;  ///< 影ボリュームの数。
    uint64_t totalNodes = 0, unboundedSources = 0, visitedNodes = 0, testedLeaves = 0, candidates = 0;  ///< ノード総数・境界なしの元・走査したノード数・テストした葉の数・候補数。
    uint32_t examinedNodes = 0, selectionSourcesExamined = 0;  ///< 記録したノード数・選択のために調べた元の数。
    /// @note 選択の検索は最大 MAX_SELECTION_SOURCES 個の添字を調べる。selectedLookupTruncated=true のとき selectedFound=false は結論ではない。
    bool truncated = false, selectedFound = false, selectedLookupTruncated = false;
    std::vector<RenderBvhDebugNode> nodes;  ///< 記録したノード。
};

/// @note すべてのメソッドはスレッドセーフ。GetSnapshot は不変で容量上限つきの公開物を共有し、要求が変わると前の公開物を破棄する。
/// @note ホストはシーンの削除・切り替えと停止のときに無効化すること。実行中の生産側は、無効化された版を再公開できない。
/// @note 未設定または線形の本番モードは変わらない。availability は、プロセス起動時に FBZZ_MESH_SPATIAL_MODE=bvh/validate/auto が必要なことを示す。
class RenderBvhDebug {
public:
    FBZZ_GRAPHICS_API static void SetRequest(const RenderBvhDebugRequest& request);
    [[nodiscard]] FBZZ_GRAPHICS_API static std::shared_ptr<const RenderBvhDebugSnapshot> GetSnapshot();
    /// @note 取得を無効にして公開物を破棄する。新しい取得期間を始めるには SetRequest が要る。
    FBZZ_GRAPHICS_API static void Invalidate();
};

} // namespace fbzz::renderer
