/// @file    NavigationSystem.hpp
/// @brief   NavMeshAgentComponent を NavMesh 上で A* + Funnel Algorithm によりパス追従させる毎フレームシステム。
/// @author  Hasegawa Jin
/// @date    2026-06-17
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"
#include <Engine/Reflection/References/Entity.hpp>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace fbzz::scene {
struct NavMeshSurfaceComponent;

/// @brief NavMeshAgent の経路追従・障害物回避を更新するシステム。Agent は agentTypeId が一致する NavMeshSurface を使う。
class NavigationSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "NavigationSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::Navigation; }
    /// @brief 実行モードを返す。シミュレーション中だけ動く。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints    GetOrder()   const override;
    /// @brief Agent を更新する。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;

private:
    class Frame;
    /// @brief エージェント種別ごとの NavMeshSurface を引く表の 1 要素。
    struct SurfaceEntry {
        int agentTypeId = 0; ///< エージェント種別の ID。
        NavMeshSurfaceComponent* surface = nullptr; ///< その種別に使う NavMeshSurface。所有は Scene。
    };
    /// @brief エージェント種別に対応する表の要素を探す。
    /// @param[in] agentTypeId エージェント種別の ID。
    /// @return 見つかった要素。無ければ空きの要素。
    [[nodiscard]] FBZZ_ENGINE_API SurfaceEntry& FindSurfaceSlot(int agentTypeId);
    /// @brief 回避の近傍探索用に格子へ並べた Agent 1 つ。
    struct AvoidanceEntry {
        EntityID entity; ///< Agent の個体。
        size_t next = SIZE_MAX; ///< 同じ格子セル内の次の要素の添字。末尾は SIZE_MAX。
    };
    /// @brief 回避の近傍探索で使う格子セル 1 つ。
    struct AvoidanceBucket {
        int x = 0; ///< 格子セルの X 添字。
        int z = 0; ///< 格子セルの Z 添字。
        size_t first = SIZE_MAX; ///< セル内の先頭要素の添字。空なら SIZE_MAX。
        size_t last = SIZE_MAX; ///< セル内の末尾要素の添字。空なら SIZE_MAX。
    };
    /// @brief 格子セルに対応する表の要素を探す。
    /// @param[in] x 格子セルの X 添字。
    /// @param[in] z 格子セルの Z 添字。
    /// @return 見つかった要素。無ければ空きの要素。
    [[nodiscard]] FBZZ_ENGINE_API AvoidanceBucket& FindAvoidanceBucket(int x, int z);
    std::vector<EntityID> m_agentEntities; ///< Scheduler の非再入 Update ごとに値を作り直し、callback を跨ぐ Entity 一覧の容量だけを保持する。
    std::vector<SurfaceEntry> m_surfaces; ///< エージェント種別ごとの NavMeshSurface の表。2 のべき乗の大きさで、開番地法で引く。
    std::vector<AvoidanceEntry> m_avoidanceEntries; ///< 回避の近傍探索で並べた Agent。
    std::vector<AvoidanceBucket> m_avoidanceBuckets; ///< 回避の近傍探索の格子セルの表。2 のべき乗の大きさで、開番地法で引く。
};

} // namespace fbzz::scene
