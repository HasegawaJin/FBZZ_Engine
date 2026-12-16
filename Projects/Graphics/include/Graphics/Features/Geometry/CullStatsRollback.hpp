/// @file    CullStatsRollback.hpp
/// @brief   カリング統計を元の値へ戻すガード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
namespace fbzz::renderer {
class CullStatsRollback {
public:
    explicit CullStatsRollback(RenderPassOutputs& out)
        : m_out(out)
        , m_totalObjects(out.stats.totalObjects)
        , m_frustumCulled(out.stats.frustumCulled)
        , m_occlusionCulled(out.stats.occlusionCulled)
        , m_distanceCulled(out.stats.distanceCulled)
        , m_smallObjectCulled(out.stats.smallObjectCulled)
        , m_gpuVisibilityUnknownObjects(out.stats.gpuVisibilityUnknownObjects)
        , m_gpuVisibilityEstimatedObjects(out.stats.gpuVisibilityEstimatedObjects) {}
    ~CullStatsRollback()
    {
        m_out.stats.totalObjects      = m_totalObjects;
        m_out.stats.frustumCulled     = m_frustumCulled;
        m_out.stats.occlusionCulled   = m_occlusionCulled;
        m_out.stats.distanceCulled    = m_distanceCulled;
        m_out.stats.smallObjectCulled = m_smallObjectCulled;
        m_out.stats.gpuVisibilityUnknownObjects = m_gpuVisibilityUnknownObjects;
        m_out.stats.gpuVisibilityEstimatedObjects = m_gpuVisibilityEstimatedObjects;
    }
    CullStatsRollback(const CullStatsRollback&) = delete;
    CullStatsRollback& operator=(const CullStatsRollback&) = delete;

private:
    RenderPassOutputs& m_out;  ///< 統計を元へ戻す対象の出力
    int m_totalObjects;  ///< 開始時点の総オブジェクト数
    int m_frustumCulled;  ///< 開始時点の視錐台カリング数
    int m_occlusionCulled;  ///< 開始時点のオクルージョンカリング数
    int m_distanceCulled;  ///< 開始時点の距離カリング数
    int m_smallObjectCulled;  ///< 開始時点の小物カリング数
    int m_gpuVisibilityUnknownObjects;  ///< 開始時点の GPU 可視性未確定数
    int m_gpuVisibilityEstimatedObjects;  ///< 開始時点の、GPU が判定し CPU で見積もった候補数
};
}
