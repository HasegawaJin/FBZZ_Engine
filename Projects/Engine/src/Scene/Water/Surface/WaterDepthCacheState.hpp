/// @file    WaterDepthCacheState.hpp
/// @brief   シーン世代ごとの地形水深キャッシュと LRU 管理を 1 つのオブジェクトにまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note TryBuildWaterDepthField は「現在の WaterDepthCacheState」のキャッシュを使う。状態そのものはここに置く。
/// @note 既定ではプロセスに 1 つの既定インスタンスが現在になる。テストは ScopedWaterDepthCacheState で独立した状態に切り替えられる。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Water/Surface/WaterTerrainInfo.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace fbzz::scene::water_depth_detail {

/// @brief 1 つのシーン世代が持つ地形水深キャッシュ。
struct WaterDepthSceneCache {
    WaterTerrainInfoCache terrain;                                  ///< 地形情報のキャッシュ
    std::unordered_map<uint64_t, WaterTerrainInfoAtlasCache> atlases; ///< 水コンポーネントごとのアトラスのキャッシュ
};

/// @brief 直近に使った数シーン世代分のキャッシュを保持する。
struct WaterDepthCacheState final {
    static constexpr size_t SCENE_CACHE_CAPACITY = 4; ///< 保持するシーン世代の数

    std::array<WaterDepthSceneCache, SCENE_CACHE_CAPACITY> caches;     ///< 世代ごとのキャッシュ
    std::array<uint64_t, SCENE_CACHE_CAPACITY> cacheGenerations{};     ///< 各枠が対応するシーン世代
    std::array<uint64_t, SCENE_CACHE_CAPACITY> cacheUse{};             ///< 各枠の最終使用時刻
    uint64_t cacheClock = 0;                                           ///< 使用時刻を払い出す時計

    /// @brief シーン世代に対応するキャッシュを返す。無ければ最も古い枠を空にして割り当てる。
    /// @param[in] generation シーンの描画世代
    /// @return 世代に対応するキャッシュ。次に別の世代で呼ぶまで有効。
    FBZZ_ENGINE_API WaterDepthSceneCache& CacheFor(uint64_t generation);
};

/// @brief 現在の WaterDepthCacheState を返す。
/// @return SetCurrentWaterDepthCacheState で差し替えていなければプロセス既定のインスタンス。
FBZZ_ENGINE_API WaterDepthCacheState& CurrentWaterDepthCacheState();

/// @brief 現在の WaterDepthCacheState を差し替える。
/// @param[in] state 新しく現在にする状態。nullptr ならプロセス既定のインスタンスへ戻す。
/// @return 差し替え前の状態。
FBZZ_ENGINE_API WaterDepthCacheState* SetCurrentWaterDepthCacheState(WaterDepthCacheState* state);

/// @brief スコープの間だけ現在の WaterDepthCacheState を差し替える。テストで状態を独立させる用途。
class ScopedWaterDepthCacheState final {
public:
    explicit ScopedWaterDepthCacheState(WaterDepthCacheState& state) : m_previous(SetCurrentWaterDepthCacheState(&state)) {}
    ~ScopedWaterDepthCacheState() { SetCurrentWaterDepthCacheState(m_previous); }
    ScopedWaterDepthCacheState(const ScopedWaterDepthCacheState&) = delete;
    ScopedWaterDepthCacheState& operator=(const ScopedWaterDepthCacheState&) = delete;

private:
    WaterDepthCacheState* m_previous = nullptr; ///< 差し替え前の現在状態
};

} // namespace fbzz::scene::water_depth_detail
