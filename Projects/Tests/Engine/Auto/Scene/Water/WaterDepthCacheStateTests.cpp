/// @file    WaterDepthCacheStateTests.cpp
/// @brief   独立した WaterDepthCacheState がキャッシュ枠と LRU の時計を共有しないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "../../../../../Engine/src/Scene/Water/Surface/WaterDepthCacheState.hpp"

namespace fbzz::tests {

class WaterDepthCacheStateTest : public testkit::Fixture {};

/// @brief 同じ世代を引くと同じキャッシュが返り、別の状態は同じ世代でも別のキャッシュを持つ。
TEST_F(WaterDepthCacheStateTest, SameGenerationReusesCacheOnlyInsideOneState)
{
    scene::water_depth_detail::WaterDepthCacheState first;
    scene::water_depth_detail::WaterDepthCacheState second;
    auto& firstCache = first.CacheFor(7);
    firstCache.atlases[1];
    EXPECT_EQ(&first.CacheFor(7), &firstCache);
    EXPECT_EQ(first.CacheFor(7).atlases.size(), 1U);
    EXPECT_TRUE(second.CacheFor(7).atlases.empty());
    EXPECT_EQ(second.cacheClock, 1U);
    EXPECT_EQ(first.cacheClock, 3U);
}

/// @brief 容量を超える世代を引いて最も古い枠が追い出されても、別の状態のキャッシュは残る。
TEST_F(WaterDepthCacheStateTest, EvictionInOneStateLeavesAnotherStateIntact)
{
    using State = scene::water_depth_detail::WaterDepthCacheState;
    State first;
    State second;
    second.CacheFor(1).atlases[1];
    for (uint64_t generation = 1; generation <= State::SCENE_CACHE_CAPACITY + 1; ++generation) {
        first.CacheFor(generation).atlases[1];
    }
    // 世代 1 は first では追い出されて空になるが、second では残っている。
    EXPECT_TRUE(first.CacheFor(1).atlases.empty());
    EXPECT_EQ(second.CacheFor(1).atlases.size(), 1U);
}

/// @brief 現在の状態を差し替えると、現在の状態の参照が差し替え先になり、スコープを抜けると戻る。
TEST_F(WaterDepthCacheStateTest, ScopedStateReplacesCurrentState)
{
    scene::water_depth_detail::WaterDepthCacheState replacement;
    auto* const before = &scene::water_depth_detail::CurrentWaterDepthCacheState();
    {
        scene::water_depth_detail::ScopedWaterDepthCacheState scope(replacement);
        EXPECT_EQ(&scene::water_depth_detail::CurrentWaterDepthCacheState(), &replacement);
    }
    EXPECT_EQ(&scene::water_depth_detail::CurrentWaterDepthCacheState(), before);
}

} // namespace fbzz::tests
