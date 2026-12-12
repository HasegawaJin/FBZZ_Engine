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
        , m_totalObjects(out.statsTotalObjects)
        , m_frustumCulled(out.statsFrustumCulled)
        , m_occlusionCulled(out.statsOcclusionCulled)
        , m_distanceCulled(out.statsDistanceCulled)
        , m_smallObjectCulled(out.statsSmallObjectCulled)
        , m_gpuVisibilityUnknownObjects(out.statsGpuVisibilityUnknownObjects)
        , m_gpuVisibilityEstimatedObjects(out.statsGpuVisibilityEstimatedObjects) {}
    ~CullStatsRollback()
    {
        m_out.statsTotalObjects      = m_totalObjects;
        m_out.statsFrustumCulled     = m_frustumCulled;
        m_out.statsOcclusionCulled   = m_occlusionCulled;
        m_out.statsDistanceCulled    = m_distanceCulled;
        m_out.statsSmallObjectCulled = m_smallObjectCulled;
        m_out.statsGpuVisibilityUnknownObjects = m_gpuVisibilityUnknownObjects;
        m_out.statsGpuVisibilityEstimatedObjects = m_gpuVisibilityEstimatedObjects;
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
