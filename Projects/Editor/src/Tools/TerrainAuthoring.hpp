/// @file    TerrainAuthoring.hpp
/// @brief   高さ画像の部分貼り付けと標高・斜面による地形の塗り分け。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#pragma once
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Asset/Terrain/TerrainSplat.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace fbzz::scene {
class GameObject;
class Scene;
struct WaterSplineSnapshot;
}

namespace fbzz::editor {

class OpData;

/// @note 保存後の参照と実行時世代を保持する。geometry=false は塗りだけを失効させ、形状・物理を再構築しない。
void ApplyTerrainAuthoringSnapshot(scene::TerrainComponent& terrain, const scene::TerrainComponent& snapshot, bool geometry);

/// @note 保存時に割り当てる terrainAssetPath と描画・物理の実行時状態を除き、編集内容の競合を判定する。
bool TerrainAuthoringValuesEqual(const scene::TerrainComponent& first, const scene::TerrainComponent& second);

/// @brief 高さ・スプラット・穴の配列を除く地形の設定値が等しいか比べる。
/// @param[in] first 比べる地形。
/// @param[in] second 比べる地形。
/// @return 設定値が等しければ true。
/// @note 格子の配列は、変更の無いブロックを共有するブラシ履歴が別に検証する。
bool TerrainAuthoringMetadataEqual(const scene::TerrainComponent& first, const scene::TerrainComponent& second);
/// @brief 2 つの高さ配列が等しいか比べる。
/// @param[in] first 比べる配列。
/// @param[in] second 比べる配列。
/// @return 要素数が同じで全要素が等しければ true。符号違いのゼロは等しく、NaN を含めば等しくない。
bool TerrainAuthoringHeightsEqual(std::span<const float> first, std::span<const float> second);

enum class TerrainHeightStampBlend { ADD, REPLACE, MAXIMUM, MINIMUM };

struct TerrainHeightStampSettings {
    math::Vector3 centerLocal; ///< 貼り付け矩形の中心。地形ローカル座標 [m]。
    float width = 20.0f; ///< 矩形の X 方向の幅 [m]。
    float depth = 20.0f; ///< 矩形の Z 方向の奥行き [m]。
    float rotationDegrees = 0.0f; ///< +Y 軸まわりの回転 [度]。
    float heightScale = 10.0f; ///< 画像の正規化高さに掛ける高さ倍率 [m]。
    float heightOffset = 0.0f; ///< 目標高さへ足す高さオフセット [m]。
    float strength = 1.0f; ///< 既存高さと目標高さの合成強さ [0,1]。
    float edgeFade = 0.1f; ///< 矩形の縁でなだらかに弱める幅の比率 [0,0.5]。
    TerrainHeightStampBlend blend = TerrainHeightStampBlend::ADD; ///< 既存高さとの合成方法。
};

struct TerrainHeightEdit {
    scene::TerrainHeightRegion region; ///< 変更した頂点を含む格子範囲。
    std::vector<scene::TerrainHeightOverride> vertices; ///< 変更後の頂点高さ。行優先順。
};

/// @return 地形寸法・設定が不正なら false。画像の読み込み前と範囲プレビューでも共用する。
bool IsValidTerrainHeightStamp(const scene::TerrainComponent& terrain, const TerrainHeightStampSettings& settings);

/// @return 不正な設定・配列・非有限値では false、out は未変更。頂点は行優先順の正規化高さ。
/// @note 寸法・高さは地形ローカルの m、回転は +Y 軸の度数。画像上端を -Z、右端を +X に写す。
/// @note image.heightData は線形の正規化値。双線形補間し、矩形の外は保持、内側は strength と edgeFade [0,0.5] で合成する。
/// @note ADD は画像高さを加算、他は heightOffset + image * heightScale を目標高にする。結果は地形の [-maxHeight,+maxHeight] 内へ収める。
/// @see https://speakerdeck.com/cygames/dainamitukunabian-geng-woke-neng-nisurucyllista-game-enginefalseopunwarudoxiang-kepurosiziyarubei-jing-zhi-zuo-turutomiao-hua-ji-neng Cygames Tech Conference 2021、スライド21の画像ブラシ。
/// @see Docs/design/terrain-authoring.md
bool PlanTerrainHeightStamp(const scene::TerrainComponent& terrain, const scene::TerrainComponent& image,
    const TerrainHeightStampSettings& settings, TerrainHeightEdit& out);

struct TerrainBiomeSettings {
    int grassLayer = 0; ///< 草に割り当てるスプラット層の番号。
    int rockLayer = 1; ///< 岩に割り当てるスプラット層の番号。
    int snowLayer = 2; ///< 雪に割り当てるスプラット層の番号。
    float snowHeight = 420.0f; ///< 雪が積もり始める標高 (ワールド Y) [m]。
    float snowFade = 60.0f; ///< 雪の境界をぼかす標高幅 [m]。
    float rockSlope = 38.0f; ///< 岩が露出し始める傾斜角 (ワールド上方向から) [度]。
    float slopeFade = 10.0f; ///< 岩の境界をぼかす傾斜角の幅 [度]。
};

/// @return 無効な寸法・非有限値・重複層・非可逆変換では false、地形は未変更。
/// @note 標高は world Y [m]、傾斜は world 上方向からの角度 [度]。高さ場の三層を置換し、穴と追加メッシュは保持する。
/// @note 雪は緩斜面へ積もり、急斜面では標高によらず岩が残る。結果は保存スプラットなので Fiber と共有できる。
/// @see Docs/design/terrain-authoring.md
bool BakeTerrainBiome(scene::TerrainComponent& terrain, const scene::Transform& transform,
    const TerrainBiomeSettings& settings);

struct TerrainRidgeSettings {
    math::Vector3 start; ///< 稜線の始点 (ワールド座標) [m]。
    math::Vector3 end; ///< 稜線の終点 (ワールド座標) [m]。
    float height = 45.0f; ///< 稜線の最大隆起高さ [m]。
    float leftWidth = 75.0f; ///< 稜線の進行方向に向かって左側の裾幅 [m]。
    float rightWidth = 45.0f; ///< 稜線の進行方向に向かって右側の裾幅 [m]。
    float bend = 0.0f; ///< 稜線を横へ湾曲させる量 [m]。0 で直線。
    float peakAlong = 0.55f; ///< 始点から終点までの割合で表した頂上の位置。有効範囲は [0.1,0.9]。
};

/// @brief 稜線の山を地形の高さへ直接彫る。
/// @param[in,out] terrain 彫る対象の地形。失敗したときは高さを変えない。
/// @param[in] pose 地形のワールド姿勢。
/// @param[in] settings 稜線の形状設定。
/// @return 形状が不正、または予算を超えたときは false。
/// @note 稜線はワールド XZ と符号付きのワールド [m] で扱う。タイルの縁は保つ。
bool SculptTerrainRidge(scene::TerrainComponent& terrain, const scene::Transform& pose, const TerrainRidgeSettings& settings);

/// @brief 稜線の山を彫ったときの高さの変更を、地形へ適用せずに計画する。
/// @param[in] terrain 計画の基になる地形。
/// @param[in] pose 地形のワールド姿勢。
/// @param[in] settings 稜線の形状設定。
/// @param[out] out 高さの変更計画。失敗したときは変えない。
/// @return 計画できたら true。
/// @note 計画は正規化した高さで持ち、タイルの縁は保つ。
bool PlanTerrainRidge(const scene::TerrainComponent& terrain, const scene::Transform& pose,
    const TerrainRidgeSettings& settings, TerrainHeightEdit& out);

struct TerrainMassifSettings {
    TerrainRidgeSettings spine; ///< 山塊の主稜線。
    int branchesPerSide = 3; ///< 主稜線の片側に伸ばす支稜の本数。2 から 4。
    std::uint32_t seed = 1; ///< 支稜の揺らぎを決める乱数シード。
    float erosion = 0.35f; ///< 侵食ブラシの強さ [0,1]。0 で侵食しない。
};

/// @brief 主稜線と支稜からなる山塊を地形の高さへ彫る。
/// @param[in,out] terrain 彫る対象の地形。失敗したときは高さを変えない。
/// @param[in] pose 地形のワールド姿勢。
/// @param[in] settings 山塊の形状設定。
/// @return 形状が不正、または予算を超えたときは false。
bool SculptTerrainMassif(scene::TerrainComponent& terrain, const scene::Transform& pose, const TerrainMassifSettings& settings);

struct TerrainRiverCarveSection {
    math::Vector2 center; ///< 断面の中心。ワールド XZ [m]。
    float waterHeight = 0.0f; ///< その断面での水面高さ (ワールド Y) [m]。
    float halfWidth = 0.0f; ///< 川幅の半分 [m]。
    float depth = 0.0f; ///< 川床を水面から掘り下げる深さ [m]。
    bool beginsReach = false; ///< この断面から新しい流れ区間が始まるか。
    bool openStart = false; ///< 区間の始端が他の流れと合流して開いているか。
    bool openEnd = false; ///< 区間の終端が開いているか。
    float groundHeight = 0.0f; ///< 断面位置の元の地面高さ (ワールド Y) [m]。
    std::optional<float> sourceLakeHeight; ///< 湖から流れ出す断面なら、その湖の水面高さ [m]。
};

struct TerrainRiverCarveSettings {
    float bankWidth = 8.0f; ///< 川岸として整形する水際からの幅 [m]。
    float bankRise = 1.5f; ///< 水面から岸の外縁までの盛り上がり [m]。
    float endFade = 8.0f; ///< 区間端で掘削を弱める距離 [m]。
    float maxCut = 12.0f; ///< 1 頂点あたりの最大掘削量 [m]。
    int bankLayer = -1; ///< 川岸に塗るスプラット層。-1 で塗らない。
    int protectedLayer = -1; ///< 上書きしないスプラット層。-1 で保護なし。
    int gentleBankLayer = -1; ///< 緩斜面の川岸に塗るスプラット層。-1 で bankLayer を使う。
    float gentleGrade = 0.08f; ///< 緩斜面とみなす水面勾配の上限 (落差 / 区間長)。
    float depositHeight = 0.0f; ///< 緩斜面の岸に堆積させる高さ [m]。0 で堆積しない。
};

struct TerrainRiverCarvePlan {
    using Vertex = scene::TerrainHeightOverride;
    struct Material {
        std::size_t offset; ///< スプラット頂点の配列内の位置。
        std::array<std::uint8_t, scene::TERRAIN_SPLAT_SLOTS> indices; ///< スロットごとのスプラット層番号。
        std::array<std::uint8_t, scene::TERRAIN_SPLAT_SLOTS> weights; ///< スロットごとのスプラット重み。
    };
    std::vector<Vertex> vertices; ///< 高さを変更する頂点。
    std::vector<Material> materials; ///< スプラットを変更する頂点。
    std::vector<std::size_t> protectedIndices; ///< 保護された頂点の位置。
    std::size_t protectedVertices = 0; ///< 保護により変更を見送った頂点数。
    float deepestCut = 0.0f; ///< 最も深い掘削量 [m]。
    float highestDeposit = 0.0f; ///< 最も高い堆積量 [m]。
    float analysisSpacing = 0.0f; ///< 解析格子の間隔 [m]。
};

/// @brief 川の断面列に沿った川床と川岸の掘削を、地形へ適用せずに計画する。
/// @param[in] terrain 計画の基になる地形。
/// @param[in] pose 地形のワールド姿勢。
/// @param[in] sections 川の断面列。
/// @param[in] settings 川岸と掘削量の設定。
/// @param[out] out 掘削計画。失敗したときは変えない。
/// @param[in] includeBoundary タイルの境界の頂点も計画に含めるか。
/// @return 計画できたら true。形状が不正、または予算を超えたときは false。
/// @note 断面の位置と設定はワールド [m]。計画する高さは正規化した地形標本の絶対値。
bool PlanTerrainRiverCarve(const scene::TerrainComponent& terrain, const scene::Transform& pose,
    std::span<const TerrainRiverCarveSection> sections, const TerrainRiverCarveSettings& settings, TerrainRiverCarvePlan& out,
    bool includeBoundary = false);

struct TerrainShoreSettings {
    math::Vector3 seed; ///< 海岸線を追跡する起点。水面高さは seed.y。ワールド座標 [m]。
    float width = 120.0f; ///< 探索範囲の X 方向の幅 [m]。
    float depth = 120.0f; ///< 探索範囲の Z 方向の奥行き [m]。
    float spacing = 2.0f; ///< 探索格子の間隔 [m]。
    float tolerance = 0.5f; ///< 輪郭を単純化するときの許容誤差 [m]。
};

struct TerrainShoreOutline {
    std::vector<math::Vector3> outer; ///< 外周の輪郭。ワールド座標の閉曲線。
    std::vector<std::vector<math::Vector3>> islands; ///< 外周の内側にある島の輪郭。
};

struct TerrainAnalysisSurface {
    const scene::TerrainComponent* terrain; ///< 解析対象の地形。所有しない。
    const scene::Transform* pose; ///< 地形のワールド姿勢。所有しない。
};

/// @brief 解析に使う地形の組を解決する。
/// @param[in,out] world GUID の引き当てに使うシーン。
/// @param[in] single tiles を省略したときの単一の対象。
/// @param[in] tiles 対象の GUID の配列。重複しない明示の配列。省略可。
/// @param[out] out 解析対象の地形と姿勢の組。
/// @return 解決できたら true。
/// @note 配列があればその GUID の地形 (1 から 16 枚、重複不可) を、無ければ単一の対象を返す。有効でない地形や姿勢が不正な地形は失敗にする。返した地形を標本化する前に、ワールド変換を更新しておくこと。
bool ResolveTerrainAnalysisSurfaces(scene::Scene& world, const scene::GameObject* single, const OpData* tiles,
    std::vector<TerrainAnalysisSurface>& out);

enum class TerrainMapChannel { HEIGHT, SLOPE, CAVITY, FLOW, ROUGHNESS, DENSITY };
inline constexpr std::array TERRAIN_MAP_NAMES{"Height", "Slope", "Cavity", "Flow", "Roughness", "Density"};
inline constexpr int TERRAIN_MAP_PREVIEW_SIZE = 48;

struct TerrainFlowRegion {
    math::Vector3 center; ///< 流量を解析する範囲の中心 (ワールド座標) [m]。
    float size = 0.0f; ///< 解析範囲の一辺の長さ [m]。
};

struct TerrainHabitatBand {
    float minimum = 0.0f; ///< 帯の下限値。
    float maximum = 0.0f; ///< 帯の上限値。
    float fade = 8.0f; ///< 帯の縁をぼかす幅。
};

struct TerrainHabitatSettings {
    float patchScale = 0.0f; ///< 分布を斑点状に変える模様の大きさ [m]。0 で模様なし。
    float patchMin = 0.0f; ///< 模様による密度の下限。
    float patchMax = 1.0f; ///< 模様による密度の上限。
    int seed = 1; ///< 斑点模様の乱数シード。
    bool avoidWater = false; ///< 水域を避けるか。
    int pathLayer = -1; ///< 道として避けるスプラット層。-1 で無効。
    TerrainHabitatBand water; ///< 水域に対する分布の帯。
    TerrainHabitatBand path; ///< 道に対する分布の帯。
};

struct TerrainMapSettings {
    int resolution = 257; ///< 出力ラスターの一辺の画素数。
    float radius = 12.0f; ///< 傾斜・空洞度・粗さを求めるときの高さ標本の半径 [m]。
    float flowFullArea = 250000.0f; ///< 流量が最大値になる集水面積 [平方 m]。
    float density = 1.0f; ///< 密度チャンネルの全体倍率。
    std::array<float, 5> preferences{0.0f, -1.0f, 0.2f, -0.3f, -0.5f}; ///< 高さ・傾斜・空洞度・流量・粗さの各チャンネルの好み。正で高い値を好み、負で低い値を好む。
    TerrainFlowRegion flowRegion; ///< 流量を解析する範囲。
};

struct TerrainMapRaster {
    int width = 0; ///< ラスターの横方向の画素数。
    int height = 0; ///< ラスターの縦方向の画素数。
    std::vector<float> pixels; ///< 画素値。行優先順。

    /// @brief 正規化座標でラスターを双線形補間して読む。
    /// @param[in] u 横方向の正規化座標。
    /// @param[in] v 縦方向の正規化座標。
    /// @return 補間した値。
    /// @pre ラスターが各軸 2 標本以上あり、u / v が [0,1] であること。
    float Sample(float u, float v) const;
};

/// @brief 地形の解析マップを 1 チャンネル分ラスターへ作る。
/// @param[in] surfaces 解析対象の地形の組。
/// @param[in] settings マップの解像度や好みの設定。
/// @param[in] channel 作るチャンネル。
/// @param[out] out 出力ラスター。失敗したときは変えない。
/// @param[in] habitat 生息域の重みをワールド座標から返す関数。省略可。
/// @return 作れたら true。入力が不正なら false。
/// @note 先頭の地形が出力タイル。全地形でワールド XZ の排水領域を共有する。
/// @see Docs/design/terrain-authoring.md
bool BuildTerrainMap(std::span<const TerrainAnalysisSurface> surfaces, const TerrainMapSettings& settings,
    TerrainMapChannel channel, TerrainMapRaster& out, const std::function<float(const math::Vector3&)>& habitat = {});

struct TerrainMaterialRule {
    int layer = -1; ///< 塗るスプラット層の番号。
    float weight = 1.0f; ///< 規則の重み。適合度に掛ける。
    std::array<float, 5> preferences{}; ///< 各チャンネルの好み。0 のチャンネルは評価しない。
};

inline constexpr std::array TERRAIN_MATERIAL_ROLES{"Ridge Rock", "Slope Soil", "Valley Litter", "Bank Gravel"};
inline constexpr std::array<TerrainMaterialRule, 4> TERRAIN_NATURAL_MATERIAL_RULES{{
    {0, 1.0f, {0.25f, 0.7f, -1.0f, -0.2f, 0.45f}},
    {1, 0.35f, {0.0f, -0.35f, 0.0f, -0.65f, -0.5f}},
    {2, 0.85f, {-0.1f, -0.8f, 1.0f, -0.65f, -0.6f}},
    {3, 1.4f, {0.0f, -0.65f, 0.3f, 1.0f, -0.4f}},
}};

struct TerrainMaterialBakeSettings {
    std::vector<TerrainMaterialRule> rules; ///< 適用する材質規則。
    std::vector<int> protectedLayers; ///< 上書きしないスプラット層の番号。
    float protectedThreshold = 0.35f; ///< 保護層の重みの合計がこの値以上の頂点は塗り替えない (0,1]。
    float strength = 1.0f; ///< 塗り替えの強さ [0,1]。
    const TerrainMapRaster* protection = nullptr; ///< 保護領域を示すマップ。省略可で所有しない。
};

/// @brief 解析マップの好みに従って、地形のスプラットへ材質を塗り込む。
/// @param[in,out] terrain 塗る対象の地形。
/// @param[in] surfaces 解析対象の地形の組。
/// @param[in] maps マップの設定。
/// @param[in] settings 材質規則と保護の設定。
/// @return 塗れたら true。
/// @note 先頭の地形は terrain そのもの、または変更前のその複製であること。スプラットを変える前に全規則を評価する。
bool BakeTerrainMaterials(scene::TerrainComponent& terrain, std::span<const TerrainAnalysisSurface> surfaces,
    const TerrainMapSettings& maps, const TerrainMaterialBakeSettings& settings);

struct TerrainFlowCarveSettings {
    TerrainFlowRegion region; ///< 流路を解析する範囲。
    TerrainRiverCarveSettings bed; ///< 川床の掘削設定。
    float minArea = 6000.0f; ///< 流路として扱う最小集水面積 [平方 m]。
    float depthScale = 0.65f; ///< 集水面積に応じた掘削深さの倍率。
};

/// @brief 先頭の地形に対し、分岐する流路網の掘削を計画する。広域と詳細で共有する排水グラフを使う。
/// @param[in] sources 解析対象の地形の組。
/// @param[in] settings 解析範囲と掘削の設定。
/// @param[out] out 掘削計画。
/// @param[out] reaches 計画した流れ区間の数。
/// @param[out] diagnostic 失敗の理由や警告。
/// @return 計画できたら true。
bool PlanTerrainFlowCarve(std::span<const TerrainAnalysisSurface> sources, const TerrainFlowCarveSettings& settings,
    TerrainRiverCarvePlan& out, int& reaches, std::string& diagnostic);

struct TerrainFlowNetworkPlan {
    std::vector<TerrainRiverCarvePlan> tiles; ///< タイルごとの掘削計画。
    std::vector<TerrainRiverCarveSection> sections; ///< 全タイルで共有する流れの断面列。
    float analysisSpacing = 0.0f; ///< 解析格子の間隔 [m]。
    int sourceOutletCount = 0; ///< 解析範囲の外へ流れ出す出口の数。
};

inline constexpr float DEFAULT_WATERFALL_DROP = 3.0f;
inline constexpr float DEFAULT_WATERFALL_GRADE = 0.85f;

/// @brief 湖から流れ出す崖の縁のうち、同じ区間の前後に水のある断面を探す。
/// @param[in] sections 川の断面列。
/// @param[in] minDrop 水面と地面の両方に必要な最小の落差 [m]。
/// @param[in] minGrade 区間の水平距離あたりの最小の落差 (落差 / 距離)。
/// @return 見つかった縁の断面番号。
[[nodiscard]] std::vector<std::size_t> FindTerrainWaterfallLips(std::span<const TerrainRiverCarveSection> sections,
    float minDrop, float minGrade);

/// @brief 重ならない複数タイルをまたぐ流路網の掘削を計画する。
/// @param[in] sources 編集できる、重ならないタイルの組。
/// @param[in] settings 解析範囲と掘削の設定。
/// @param[out] out タイルごとの掘削計画と共有する断面列。
/// @param[out] diagnostic 失敗の理由や警告。
/// @param[in] sourceLakes 流れの源になる湖の水面。省略可。
/// @return 計画できたら true。
/// @note スプラット層の番号は先頭のタイルを基準にする。共有する高さはワールド空間で計画してから、各タイルの高さスケールへ戻す。
bool PlanTerrainFlowNetwork(std::span<const TerrainAnalysisSurface> sources, const TerrainFlowCarveSettings& settings,
    TerrainFlowNetworkPlan& out, std::string& diagnostic, std::span<const scene::WaterSplineSnapshot> sourceLakes = {});

/// @brief ラスターの値を重みとして、指定したスプラット層へ塗り足す。
/// @param[in,out] terrain 塗る対象の地形。
/// @param[in] raster 塗る強さのマスク。
/// @param[in] layer 塗るスプラット層の番号。
/// @param[in] strength 塗る強さ [0,1]。
/// @pre マスクの寸法と層の番号が検証済みで、strength が [0,1] であること。
/// @note 穴に接する頂点は変えない。
void BlendTerrainMap(scene::TerrainComponent& terrain, const TerrainMapRaster& raster, int layer, float strength);

/// @brief 起点の水面高さで水没する領域の海岸線を追跡する。
/// @param[in] surfaces 解析対象の地形の組。
/// @param[in] settings 起点と探索範囲の設定。
/// @param[out] out 外周と島の輪郭。失敗したときは変えない。
/// @param[out] diagnostic 失敗の理由。
/// @return seed.y の高さで閉じたワールド座標の輪郭を得られたら true。
/// @note 起点とつながる水没部分だけを追跡する。地形が欠けている場合や、水が探索範囲の外へ溢れる場合は失敗にする。
bool TraceTerrainShore(std::span<const TerrainAnalysisSurface> surfaces,
    const TerrainShoreSettings& settings, TerrainShoreOutline& out, std::string& diagnostic);

struct TerrainDrainageNode {
    math::Vector3 ground; ///< サンプル位置の地表。ワールド座標 [m]。
    /// @note Priority-Flood で求めた溢れ出しの標高。流路の決定に使い、描画する川の水面ではない。
    float waterHeight = 0.0f;
    double area = 0.0; ///< このサンプルへ流れ込む集水面積 [平方 m]。
    int downstream = -1; ///< 流れ下る先のノード番号。-1 で下流なし。
    /// @note 地表を上限とし、下流へ向かって増えない川の水面高さ (ワールド [m])。川床の掘削が必要になる。
    float riverHeight = 0.0f;
};

struct TerrainDrainage {
    std::vector<TerrainDrainageNode> nodes; ///< ドレナージのノード列。
    int seed = -1; ///< 起点のノード番号。-1 で未設定。
    int spill = -1; ///< 溢れ出し地点のノード番号。-1 で未設定。
    int outlet = -1; ///< 探索範囲の外へ出る出口のノード番号。-1 で未設定。
    float step = 0.0f; ///< 解析格子の間隔 [m]。
};

/// @brief 川の水面を地表より浮かせる量 [m]。掘っていない川床の上でも、勾配を変えずに作った流れが見えるようにする。
inline constexpr float DRAINAGE_RIVER_SURFACE_CLEARANCE = 0.05f;

/// @brief 探索範囲に区切った排水グラフを作る。
/// @param[in] surfaces 解析対象の地形の組。
/// @param[in] settings 起点と探索範囲の設定。
/// @param[out] out 排水グラフ。
/// @param[out] diagnostic 失敗の理由。
/// @param[in] minRiverArea 川として扱う最小の集水面積 [平方 m]。
/// @return 作れたら true。
/// @note 探索範囲の縁へ到達できない標本の集水面積は 0 になる。
/// @see https://doi.org/10.1016/j.cageo.2013.04.024 Barnes et al., Priority-Flood.
bool BuildTerrainDrainage(std::span<const TerrainAnalysisSurface> surfaces,
    const TerrainShoreSettings& settings, TerrainDrainage& out, std::string& diagnostic, double minRiverArea = 0.0);

/// @brief 集水面積から川幅と川床の深さを求める。溢れ出しの埋め立てとは独立に決まる。
/// @param[in] node 排水グラフのノード。
/// @param[in] step 解析格子の間隔 [m]。
/// @return 川幅と川床の深さ (ワールド [m])。
math::Vector2 DrainageRiverSize(const TerrainDrainageNode& node, float step);

} // namespace fbzz::editor
