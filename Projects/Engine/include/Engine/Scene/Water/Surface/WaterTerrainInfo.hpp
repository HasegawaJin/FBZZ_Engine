/// @file    WaterTerrainInfo.hpp
/// @brief   水域の地形底・岸泡と更新署名をワールド座標で共有する。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Water/Surface/WaterSpline.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {
class Scene;
struct TerrainComponent;
struct WaterComponent;

inline constexpr uint32_t MAX_FINITE_WATER_TERRAIN_RESOLUTION = 257u;
inline constexpr uint32_t MAX_HORIZON_WATER_TERRAIN_RESOLUTION = 513u;

/// @brief 水面の下を調べる対象の地形 1 つ。
struct WaterTerrainSource {
    const TerrainComponent* terrain = nullptr; ///< 地形コンポーネント。Scene が所有し、ここでは借用する。
    Transform transform; ///< 地形の変換。
    math::Vector3 boundsMin; ///< 地形の境界の最小角 (ワールド空間 [m])。
    math::Vector3 boundsMax; ///< 地形の境界の最大角 (ワールド空間 [m])。
    uint64_t lifetime = 0; ///< 地形コンポーネントの寿命識別値。ID の再利用と区別する。
};
/// @brief 水面の底の算出に使う地形の一覧と、その識別用ハッシュ。
struct WaterTerrainInfoInputs {
    std::vector<WaterTerrainSource> terrains; ///< 有効な地形。
    uint64_t signature = 0; ///< terrains の内容から求めた識別用のハッシュ。
};

/// @note Scene 抽出側が物理描画 frame に一度 Collect し、全 view と水域へ渡す。
/// @note 内容検証は新しい surfaceRevision/geometry に一度だけ走査。毎 query/view/frame で height 配列を hash しない。
class WaterTerrainInfoCache {
public:
    /// @return 不正な有効 Terrain 入力では false、out 未変更。未初期化/無効 Terrain は除く。
    /// @note inputs は Scene の Terrain を借用する。Collect〜query/bake の間は Scene と Terrain を編集・破棄しない。
    FBZZ_ENGINE_API bool TryCollect(const Scene& scene, WaterTerrainInfoInputs& out);
private:
    /// @brief 地形 1 つの検証結果のキャッシュ。
    struct Validation {
        uint64_t signature = 0; ///< 検証した入力の識別用ハッシュ。
        uint64_t revision = 0; ///< 検証した地形の更新版。
        uint64_t layout = 0; ///< 検証した地形の配置の版。
        bool valid = false; ///< 検証を通ったか。
        bool conservative = false; ///< 高さの範囲を保守的に見積もったか。true なら実測ではなく粗い上下限。
        float minHeight = 0.0f; ///< 地形の高さの最小値 [m]。
        float maxHeight = 0.0f; ///< 地形の高さの最大値 [m]。
    };
    /// @brief 地形 1 つを検証し、高さの範囲を求める。
    /// @param[in] previous 前回の検証結果。無ければ nullptr。連続した高さの編集では、変更領域だけの検証に使う。
    /// @param[in] upright 地形が傾いていないか。
    static Validation ValidateTerrain(const TerrainComponent& terrain, uint64_t content, const Validation* previous,
        bool upright);
    uint64_t m_sceneGeneration = 0; ///< 検証結果を作った Scene の世代番号。Scene が作り直されたら捨てる。
    std::unordered_map<uint64_t, Validation> m_validations; ///< 地形の識別用ハッシュごとの検証結果。
};

/// @brief 水面の位置での底の観測値。
struct WaterTerrainSample {
    bool hasBottom = false; ///< 水面の下に地形の底があるか。
    float bottomY = 0.0f; ///< hasBottom のときだけ有効な最上 Terrain 交点の world Y [m]。
    double signedDepth = 0.0; ///< 基準水位−bottomY [m]。底が水位以上なら 0 以下。noBottom は depthLimit。
    float depth = 0.0f; ///< signedDepth を [0,depthLimit] へ制限した鉛直水深 [m]。
    bool dry = false; ///< 底が水位以上にあり水が無いか。
    float shoreFoam = 0.0f; ///< 岸の泡の強さ (0..1)。
};
/// @brief 地形情報アトラスの焼き込み設定。
struct WaterTerrainBakeSettings {
    uint32_t width = MAX_FINITE_WATER_TERRAIN_RESOLUTION; ///< アトラスの幅 [texel]。
    uint32_t height = MAX_FINITE_WATER_TERRAIN_RESOLUTION; ///< アトラスの高さ [texel]。
    float foamThreshold = 0.3f; ///< 岸の泡を出し始める水深 [m]。
    float foamFade = 0.5f; ///< 泡が消えるまでの水深の幅 [m]。
    float depthRange = 0.0f; ///< 0 なら buoyancyDepth を符号化範囲に使い、正値ならワールド空間のメートルで上書きする。
};
/// @brief 水面の底と岸の泡をテクスチャへ焼き込んだ結果。
struct WaterTerrainInfoAtlas {
    uint32_t width = 0; ///< アトラスの幅 [texel]。
    uint32_t height = 0; ///< アトラスの高さ [texel]。
    float depthRange = 0.0f; ///< 水深を符号化した範囲 [m]。
    uint64_t signature = 0; ///< 焼き込み入力から求めた識別用ハッシュ。
    std::vector<uint8_t> rgba; ///< RGBA8: R=岸泡、GB=符号付き水深16bit（G上位/B下位）、A bit0=底あり/bit1=dry/bit2=水深範囲外。
    math::Vector4 domain{}; ///< xy=中心、zw=寸法。水域原点から符号付き Water 軸に沿った world m。0 寸法は保存済み矩形。
};

/// @note 水面インスタンスごとにキャッシュを所有する。地形の更新版を取りこぼした場合やアトラス配置が変わった場合は全体を焼き直す。
class WaterTerrainInfoAtlasCache {
public:
    /// @return 全体ベイクと同じアトラス。失敗時はキャッシュと out を変更しない。
    FBZZ_ENGINE_API bool TryBake(const WaterTerrainInfoInputs& inputs, const WaterComponent& water,
        const Transform& transform, const WaterTerrainBakeSettings& settings, WaterTerrainInfoAtlas& out,
        WaterSurfaceReadView view = WaterSurfaceReadView::LIVE_QUERY);
    /// @return 不変のキャッシュ済みアトラス。失敗時はキャッシュと out を変更しない。
    FBZZ_ENGINE_API bool TryBakeSnapshot(const WaterTerrainInfoInputs& inputs, const WaterComponent& water,
        const Transform& transform, const WaterTerrainBakeSettings& settings,
        std::shared_ptr<const WaterTerrainInfoAtlas>& out, WaterSurfaceReadView view);
private:
    /// @brief キャッシュした地形の版。
    struct SourceVersion {
        uint64_t layout = 0; ///< 地形の配置の版。
        uint64_t signature = 0; ///< 地形の内容の識別用ハッシュ。
        uint64_t revision = 0; ///< 地形の更新版。
    };
    uint64_t m_layout = 0; ///< 焼き込み時のアトラスの配置の版。変わったら全体を焼き直す。
    std::vector<SourceVersion> m_sources; ///< 前回の焼き込みに使った地形の版。取りこぼしの検出に使う。
    std::shared_ptr<const WaterTerrainInfoAtlas> m_atlas; ///< 焼き込み済みのアトラス。
};

/// @note Horizon の解像度は局所波紋の Extent から独立させる。
[[nodiscard]] FBZZ_ENGINE_API math::Vector2 ResolveWaterTerrainBakeResolution(const WaterTerrainInfoInputs& inputs,
    const WaterComponent& water, const Transform& transform, WaterSurfaceReadView view);

/// @brief 水深と岸泡を求める水面側の設定。
struct WaterTerrainDepthSettings {
    float meanWaterY; ///< 基準水位の world Y [m]。
    float depthLimit; ///< 水深の上限 [m]。正の有限値。
    float foamThreshold; ///< 岸泡が出始める水深 [m]。
    float foamFade; ///< 岸泡が消えるまでの水深の幅 [m]。0 以上。
};

/// @return 不正入力/結果では false、out 未変更。holes/範囲外を含め底が無い場合は成功し hasBottom=false。
/// @note 全 Terrain の最上交点を選び、水位より上の Terrain も dry として残す。深度-buffer の視線距離とは別の鉛直地形水深。
FBZZ_ENGINE_API bool TrySampleWaterTerrainInfo(const WaterTerrainInfoInputs& inputs, math::Vector2 worldXZ,
    const WaterTerrainDepthSettings& depth, WaterTerrainSample& out);

/// @return 有限で有効な water/settings の更新署名。失敗時は false、out 未変更。
/// @note Terrain 内容・water world TRS/extent/depthLimit・foam 設定・解像度を含み、camera/波の時刻を含めない。
FBZZ_ENGINE_API bool TryComputeWaterTerrainInfoSignature(const WaterTerrainInfoInputs& inputs, const WaterComponent& water,
    const Transform& transform, const WaterTerrainBakeSettings& settings, uint64_t& out,
    WaterSurfaceReadView view = WaterSurfaceReadView::LIVE_QUERY);

/// @return texel 中心を world へ写した RGBA8 atlas。失敗時は false、out 未変更。
/// @note 波を乗せる前の基準水位で焼く。浅瀬による波高の変更は行わず、GPU/CPU の波の正本を変えない。
FBZZ_ENGINE_API bool TryBakeWaterTerrainInfo(const WaterTerrainInfoInputs& inputs, const WaterComponent& water,
    const Transform& transform, const WaterTerrainBakeSettings& settings, WaterTerrainInfoAtlas& out,
    WaterSurfaceReadView view = WaterSurfaceReadView::LIVE_QUERY);

/// @return GB を [-depthRange,+depthRange] [m] へ復元する。無効 range/結果では false、out 未変更。
/// @note nearest の16bit丸め誤差は depthRange/65535 以下。GPU は各 texel を Load 復号し、底ありかつ範囲内の重みだけ補間する。
FBZZ_ENGINE_API bool TryDecodeWaterTerrainDepth(uint8_t highByte, uint8_t lowByte, float depthRange, float& out);
}
