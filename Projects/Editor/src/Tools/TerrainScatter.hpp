/// @file    TerrainScatter.hpp
/// @brief   地形の保存済み形状・層から再現可能なメッシュ配置を生成する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#pragma once
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <functional>
#include <array>
#include <span>
#include <string>
#include <vector>

namespace fbzz::scene {
struct TerrainComponent;
struct Transform;
}
namespace fbzz::editor {
class OperatorRegistry;
class OpArgs;
struct EditorContext;
struct TerrainMapRaster;

/// @return 失敗したときは out を変えない。プレビューと配置は、同じ線形の画像サンプリングと、ローカル XZ の範囲を使う。
[[nodiscard]] bool LoadTerrainScatterDensityMap(const std::string& projectRoot, const std::string& reference,
    const scene::TerrainComponent& terrain, TerrainMapRaster& out);

struct TerrainScatterSettings {
    /// @note 地形 X/Z 軸の scale 適用後の格子幅 [m]。個体間の最小距離ではない。
    float spacing = 6.0f;
    float density = 1.0f; ///< 散布の密度の倍率 [0,1]。
    uint32_t seed = 1; ///< 乱数シード。同じ値なら同じ配置になる。
    float minHeight = -100000.0f, maxHeight = 100000.0f; ///< 配置する地表の高さの範囲 (ワールド Y) [m]。
    float minSlope = 0.0f, maxSlope = 40.0f; ///< 配置する地表の傾斜角の範囲 [度]。
    int layer = -1; ///< 配置先のスプラット層。-1 で層を条件にしない。
    float layerThreshold = 0.25f; ///< 層の重みがこの値未満の位置には置かない [0,1]。
    float minScale = 0.8f, maxScale = 1.2f; ///< 配置するインスタンスの拡大率の範囲。
    float minYaw = 0.0f, maxYaw = 360.0f; ///< 配置するインスタンスのヨー角の範囲 [度]。
    bool alignToNormal = false; ///< 地表の法線へ向きを合わせるか。
    uint32_t maxInstances = 100000; ///< 配置数の上限。
    bool alignDownslope = false; ///< 斜面の下り方向へ向きを合わせるか。
    float downslopeJitter = 0.0f; ///< 下り方向からのヨーのずれの幅 [度]。0 でずれなし。
    float embedDepth = 0.0f; ///< 地表より埋め込む深さ [m]。
    float minimumDistance = 0.0f; ///< インスタンス間の最小距離 [m]。0 で制限なし。
    uint32_t maxPlacementsPerCell = 0; ///< 1 つの格子セルに置ける最大数。0 で制限なし。
};

inline constexpr size_t TERRAIN_SCATTER_STROKE_LIMIT = 512;
inline constexpr size_t TERRAIN_SCATTER_PALETTE_LIMIT = 16;
inline constexpr float TERRAIN_PAINT_MAX_BRUSH_RADIUS = 1024.0f;

/// @note 円の中心は world XYZ。半径は地形 X/Z 軸の scale 適用後の距離 [m]。
struct TerrainScatterBrush {
    std::span<const math::Vector3> centers; ///< 円または多角形の頂点。ワールド座標 [m]。
    float radius = 5.0f; ///< 円の半径 [m]。
    bool erase = false; ///< 消去として扱うか。
    bool polygon = false; ///< centers を単純な閉多角形として扱うか。
    float feather = 0.0f; ///< 縁をぼかす幅。半径に対する割合 [0,1]。
};

enum class TerrainPaintReason { ACCEPTED, DENSITY, HOLE, HEIGHT, SLOPE, LAYER, WATER, PATH, OBSTACLE, SPACING, OCCUPIED, CELL_BUDGET, COUNT };
struct TerrainPaintDiagnosticPoint {
    math::Vector3 position; ///< 候補の位置。ワールド座標 [m]。
    TerrainPaintReason reason; ///< 却下の理由。
};
struct TerrainPaintDiagnostics {
    std::array<size_t, static_cast<size_t>(TerrainPaintReason::COUNT)> counts{}; ///< 理由ごとの件数。
    std::array<size_t, TERRAIN_SCATTER_PALETTE_LIMIT> sources{}; ///< パレットの項目ごとの件数。
    std::vector<TerrainPaintDiagnosticPoint> points; ///< 却下または診断対象の点。
};
/// @brief 却下の理由を表示用の名前に変換する。
/// @param[in] reason 却下の理由。
/// @return 理由の表示名。
[[nodiscard]] const char* TerrainPaintReasonLabel(TerrainPaintReason reason);
/// @return 地形接平面で測った領域の被覆 [0,1]。polygon は単純な閉多角形。
[[nodiscard]] float TerrainRegionCoverage(const scene::Transform& terrain, const TerrainScatterBrush& brush, const math::Vector3& world);
[[nodiscard]] bool ValidateTerrainRegion(const scene::Transform& terrain, const TerrainScatterBrush& brush);
/// @pre 地形が 2x2 頂点以上で、セルの大きさが正であること。X と Z は地形ローカルの [m]。
[[nodiscard]] float SampleTerrainLayerWeight(const scene::TerrainComponent& terrain, float x, float z, int layer);

struct TerrainPaintPreviewPoint {
    math::Vector3 position; ///< 配置位置。ワールド座標 [m]。
    size_t sourceIndex; ///< パレット内の元の項目の番号。
    renderer::InstancePlacement placement; ///< 配置内容。
    math::Matrix4 world = math::Matrix4::Identity(); ///< 配置のワールド行列。
    std::string definition; ///< 配置するアセットの定義名。
    bool erase = false; ///< 消去として扱うか。
};

/// @note 確定処理と同じ配置案を読み取り、アセットや履歴を作らずに表示用の候補を返す。
[[nodiscard]] bool BuildTerrainPaintPreview(EditorContext& context, const OpArgs& args,
    std::vector<TerrainPaintPreviewPoint>& points, size_t& total, std::string& reason,
    TerrainPaintDiagnostics* diagnostics = nullptr);

/// @return 失敗時は placements を変更せず reason を設定する。成功時は配置を全置換する。
/// @note 高さは world m、傾斜・yaw は度。density は候補の採用率で、指定層の保存済み重みも乗算する。
/// @note 斜面方向では +Z を下り、+Y を法線に揃える。埋め込みは採用判定後に world m で適用する。
/// @note 穴と追加 surface は配置対象外。target の正の一様 worldScale だけが shear なしの姿勢を保持できる。
/// @note seed と格子から個体 ID を決める。100 万候補・指定個体数を超える処理は部分結果を返さず拒否する。
/// @note 全地形散布の128mセル予算を使う場合、全体の配置上限はセル内選別後に評価する。
/// @note densityMap は対象地形のローカル XZ 全域に対応し、採用率へ乗算する。
/// @see Docs/design/terrain-scatter.md
[[nodiscard]] bool BuildTerrainScatter(const scene::TerrainComponent& terrain,
    const scene::Transform& terrainTransform, const scene::Transform& targetTransform,
    const TerrainScatterSettings& settings, std::vector<renderer::InstancePlacement>& placements,
    std::string& reason, const TerrainScatterBrush* brush = nullptr,
    const std::function<bool(const math::Vector3&)>& accepts = {}, TerrainPaintDiagnostics* diagnostics = nullptr,
    const std::function<TerrainPaintReason(const math::Vector3&)>& classify = {}, const TerrainMapRaster* densityMap = nullptr);

/// @brief 地形への散布・配置の Op を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterTerrainScatterOperators(OperatorRegistry& registry);
} // namespace fbzz::editor
