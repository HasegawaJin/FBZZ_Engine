/// @file    CullStatsRollback.hpp
/// @brief   カリング統計を元の値へ戻すガード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
namespace fbzz::renderer {
class CullStatsRollback {
public:
    explicit CullStatsRollback(RenderPassContext& ctx)
        : m_ctx(ctx)
        , m_totalObjects(ctx.statsTotalObjects)
        , m_frustumCulled(ctx.statsFrustumCulled)
        , m_occlusionCulled(ctx.statsOcclusionCulled)
        , m_distanceCulled(ctx.statsDistanceCulled)
        , m_smallObjectCulled(ctx.statsSmallObjectCulled)
        , m_gpuVisibilityUnknownObjects(ctx.statsGpuVisibilityUnknownObjects) {}
    ~CullStatsRollback()
    {
        m_ctx.statsTotalObjects      = m_totalObjects;
        m_ctx.statsFrustumCulled     = m_frustumCulled;
        m_ctx.statsOcclusionCulled   = m_occlusionCulled;
        m_ctx.statsDistanceCulled    = m_distanceCulled;
        m_ctx.statsSmallObjectCulled = m_smallObjectCulled;
        m_ctx.statsGpuVisibilityUnknownObjects = m_gpuVisibilityUnknownObjects;
    }
    CullStatsRollback(const CullStatsRollback&) = delete;
    CullStatsRollback& operator=(const CullStatsRollback&) = delete;

private:
    RenderPassContext& m_ctx;  ///< 対象のパスコンテキスト
    int m_totalObjects;  ///< 開始時点の総オブジェクト数
    int m_frustumCulled;  ///< 開始時点の視錐台カリング数
    int m_occlusionCulled;  ///< 開始時点のオクルージョンカリング数
    int m_distanceCulled;  ///< 開始時点の距離カリング数
    int m_smallObjectCulled;  ///< 開始時点の小物カリング数
    int m_gpuVisibilityUnknownObjects;  ///< 開始時点の GPU 可視性未確定数
};
}
