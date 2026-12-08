/// @file    TerrainOperatorsInternal.hpp
/// @brief   Terrain Operator 群 (Rule / Seam / Map / Flow / Recipe / Authoring) が共有する対象解決・共通部品・型の宣言。Op 層の内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

#include <Editor/Op/OperatorGroups.hpp>
#include "TerrainBrushOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Inspector/Authoring/TerrainWaterDefaults.hpp>
#include <Tools/TerrainAssetFiles.hpp>
#include <Tools/TerrainAuthoring.hpp>
#include <Tools/TerrainBrush.hpp>
#include <Tools/TerrainHistory.hpp>
#include <Tools/TerrainPaintClearance.hpp>
#include <Tools/TerrainSnapshotCommand.hpp>
#include <Tools/WorldAuthoring.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Flipbook/BakeFingerprint.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Terrain/TerrainHeightMapLoader.hpp>
#include <Engine/Asset/Terrain/TerrainSplat.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/Water/Waterfall/Waterfall.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Geometry/MeshBuilder.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace fbzz::editor::terrain_ops {

/// @brief 自然さ検証の結果に載せる違反の最大件数。これを超える違反は件数だけ数える。
inline constexpr std::size_t MAX_REPORTED_ISSUES = 64;

/// @brief 自然さ検証で見つけた違反を、件数と先頭の MAX_REPORTED_ISSUES 件の一覧にまとめる。
class NatureRuleReport {
public:
    /// @brief 違反を 1 件追加する。件数は常に数え、一覧は上限までしか持たない。
    /// @param[in] code 違反の種類を表すコード。
    /// @param[in] position 違反の位置 (ワールド座標 [m])。
    /// @param[in] metric 追加で載せる数値の名前。nullptr なら載せない。
    /// @param[in] value metric の値。
    /// @param[in] rate 変化率の違反で、実測の変化率。
    void Add(const char* code, const math::Vector3& position, const char* metric = nullptr,
        double value = 0.0, std::optional<double> rate = std::nullopt)
    {
        ++m_count;
        if (m_issues.AsArray().size() >= MAX_REPORTED_ISSUES) {
            return;
        }
        auto row = OpData::MakeObject();
        row.Set("code", OpData(code));
        row.Set("position", OpData(position));
        if (metric) {
            row.Set(metric, OpData(value));
        }
        if (rate) {
            row.Set("rate", OpData(*rate));
        }
        m_issues.Push(std::move(row));
    }

    /// @brief 一覧にまだ違反を載せられるかを返す。
    bool HasRoom() const { return m_issues.AsArray().size() < MAX_REPORTED_ISSUES; }

    /// @brief 検証結果 (valid / issueCount / truncated / issues) を data へ書き出す。
    /// @param[in,out] data 書き出し先。
    void Finish(OpData& data) &&
    {
        data.Set("valid", OpData(m_count == 0));
        data.Set("issueCount", OpData(m_count));
        data.Set("truncated", OpData(static_cast<std::size_t>(m_count) > m_issues.AsArray().size()));
        data.Set("issues", std::move(m_issues));
    }

private:
    OpData m_issues = OpData::MakeArray(); ///< 検出した違反の一覧。
    int m_count = 0; ///< 検出した違反の件数。
};

/// @brief 川の流れに直交する断面。左右の岸の位置を持つ。
struct RiverSection {
    math::Vector2 left; ///< 川の断面の左岸の位置。ワールド XZ [m]。
    math::Vector2 right; ///< 川の断面の右岸の位置。ワールド XZ [m]。

    /// @brief 断面の中心 (左右の岸の中点)。ワールド XZ [m]。
    math::Vector2 Center() const { return {std::midpoint(left.x, right.x), std::midpoint(left.y, right.y)}; }
};

/// @brief 継ぎ目の検査に使う地形タイルの、ワールド空間での格子の位置と間隔。
struct TerrainSeamTile {
    const scene::TerrainComponent* terrain; ///< ReadSeamTile で検査した非所有の地形コンポーネント。
    double x; ///< 格子原点のワールド X 座標 [m]。
    double y; ///< 格子原点のワールド Y 座標 [m]。
    double z; ///< 格子原点のワールド Z 座標 [m]。
    double stepX; ///< X 方向に隣り合う頂点のワールド間隔 [m]。
    double stepZ; ///< Z 方向に隣り合う頂点のワールド間隔 [m]。
    double heightScale; ///< 正規化した頂点の高さをワールド Y の変位 [m] へ変換する係数。

    /// @brief 格子の東端 (X 最大側) のワールド X 座標 [m]。
    double East() const { return x + stepX * (terrain->columns - 1); }
    /// @brief 格子の南端 (Z 最大側) のワールド Z 座標 [m]。
    double South() const { return z + stepZ * (terrain->rows - 1); }
};

/// @brief タイルの 1 辺。継ぎ目で向かい合う 2 辺の高さと横断勾配を同じ向きで引くために使う。
struct TerrainSeamEdge {
    const TerrainSeamTile& tile; ///< 辺を持つタイル。参照先は呼び出し側が保持する。
    bool alongZ; ///< 辺が Z 方向に沿うか。false なら X 方向に沿う。
    bool highSide; ///< 辺がタイルの高い側 (東または南) か。false なら低い側。

    /// @brief 辺に沿う軸の、格子原点のワールド座標 [m]。
    double Origin() const { return alongZ ? tile.z : tile.x; }
    /// @brief 辺に沿う方向の頂点間隔 [m]。
    double Step() const { return alongZ ? tile.stepZ : tile.stepX; }
    /// @brief 辺に沿う頂点数。
    int Count() const { return alongZ ? tile.terrain->rows : tile.terrain->columns; }
    /// @brief 辺に直交する方向の頂点数。
    int CrossCount() const { return alongZ ? tile.terrain->columns : tile.terrain->rows; }
    /// @brief 辺に直交する方向の頂点間隔 [m]。
    double CrossStep() const { return alongZ ? tile.stepX : tile.stepZ; }
    /// @brief 辺に沿う軸の、辺の終端のワールド座標 [m]。
    double End() const { return Origin() + (Count() - 1) * Step(); }
    /// @brief 辺が乗る、固定された軸のワールド座標 [m]。
    double Fixed() const { return alongZ ? (highSide ? tile.East() : tile.x) : (highSide ? tile.South() : tile.z); }

    /// @brief 辺に沿うワールド座標を、頂点番号の単位の位置 (0 〜 Count() - 1) へ変換する。範囲外は端へ丸める。
    /// @param[in] position 辺に沿う軸のワールド座標 [m]。
    double GridPosition(double position) const
    {
        return std::clamp((position - Origin()) / Step(), 0.0, static_cast<double>(Count() - 1));
    }

    /// @brief 辺上の頂点から内側へ inward 列進んだ頂点の、高さ配列の添字を返す。
    /// @param[in] vertex 辺に沿う頂点番号。
    /// @param[in] inward 辺から内側へ進む列数。0 が辺上。
    std::size_t HeightIndex(int vertex, int inward) const
    {
        const int fixed = highSide ? CrossCount() - 1 - inward : inward;
        const int x = alongZ ? fixed : vertex;
        const int z = alongZ ? vertex : fixed;
        return static_cast<std::size_t>(z) * tile.terrain->columns + x;
    }

    /// @brief 辺上の頂点から内側へ inward 列進んだ頂点の、正規化した高さを返す。
    /// @param[in] vertex 辺に沿う頂点番号。
    /// @param[in] inward 辺から内側へ進む列数。0 が辺上。
    double HeightSample(int vertex, int inward = 0) const
    {
        return tile.terrain->heightData[HeightIndex(vertex, inward)];
    }

    /// @brief 辺に沿う位置のワールド高さ [m] を、頂点間の線形補間で返す。
    /// @param[in] position 辺に沿う軸のワールド座標 [m]。
    double Height(double position) const
    {
        const double grid = GridPosition(position);
        const int first = (std::min)(static_cast<int>(grid), Count() - 2);
        return tile.y + std::lerp(HeightSample(first), HeightSample(first + 1), grid - first) * tile.heightScale;
    }

    /// @brief 辺を横切る方向の勾配 (上昇量 / 水平距離) を返す。いずれかの高さが有限でなければ NaN。
    /// @param[in] position 辺に沿う軸のワールド座標 [m]。
    /// @note 東南の対角線では、高い辺は、横断勾配に次の行または列を使う三角形に乗る。
    /// @note 向かい合う 2 辺は、どちらも同じ正のワールド軸方向について、1 m あたりの上昇量を報告する。
    double CrossGradient(double position) const
    {
        const int first = (std::min)(static_cast<int>(GridPosition(position)), Count() - 2);
        const int vertex = highSide ? first + 1 : first;
        const double outer = HeightSample(vertex), inner = HeightSample(vertex, 1);
        if (!std::isfinite(outer) || !std::isfinite(inner)) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const double rise = highSide ? outer - inner : inner - outer;
        return rise * tile.heightScale / CrossStep();
    }

    /// @brief 辺を横切る方向の傾斜角 [度] を返す。CrossGradient の逆正接。
    /// @param[in] position 辺に沿う軸のワールド座標 [m]。
    double CrossSlopeDegrees(double position) const
    {
        return std::atan(CrossGradient(position)) * (180.0 / std::numbers::pi_v<double>);
    }
};

/// @brief 継ぎ目の辺を同じ位置・重なりありと見なす許容差 [m]。
inline constexpr double SEAM_EDGE_TOLERANCE = 0.01;

/// @brief node 引数の GUID から地形ノードを引く。空なら選択中のオブジェクトを返す。
/// @param[in] context Op の文脈。
/// @param[in] nodeId 対象ノードの GUID。空なら選択中。
/// @return 見つからない、またはシーンが無いなら nullptr。地形コンポーネントの有無は見ない。
scene::GameObject* ResolveTerrainNode(const OpContext& context, const std::string& nodeId);

/// @brief 地形の列数・行数として許される値か (2〜4097。Inspector と同じ上限)。
bool IsValidTerrainDimension(int value);

/// @brief Operator の引数宣言を作る。defaultValue が空なら必須引数になる。
/// @param[in] name 引数名。
/// @param[in] type 引数の型。
/// @param[in] description 引数の説明。
/// @param[in] defaultValue 既定値。空 (std::monostate) なら必須。
OpParam TerrainParameter(std::string name, OpParamType type, std::string description, OpValue defaultValue = {});

/// @brief 範囲付きの Float 引数を Operator へ足す。
/// @param[in,out] op 引数を足す Operator。
/// @param[in] name 引数名。
/// @param[in] description 引数の説明。
/// @param[in] initial 既定値。
/// @param[in] minimum 下限。
/// @param[in] maximum 上限。
void AddRuleRange(EditorOperator& op, const char* name, const char* description,
    float initial, float minimum, float maximum);

/// @brief 水コンポーネントの制御点から、川のスプラインメッシュを作る。
/// @param[in] owner 水を持つオブジェクト。
/// @param[in] water 水コンポーネント。
/// @param[out] points 解決した制御点。
/// @param[out] mesh 作ったスプラインのスナップショット。
/// @return 制御点が有効でメッシュを作れたら true。
bool BuildAuthoredWater(scene::GameObject& owner, scene::WaterComponent& water,
    scene::WaterControlPointSnapshot& points, scene::WaterSplineSnapshot& mesh);

/// @brief 2 点のワールド XZ 平面での距離 [m]。
double DistanceXZ(const math::Vector2& a, const math::Vector2& b);

/// @brief 川のスプラインの輪郭から、spacing 以下の間隔で断面を並べる。
/// @param[in] mesh 川のスプラインのスナップショット。
/// @param[in] spacing 断面の間隔 [m]。
/// @param[in] reverse true なら下流側から並べ直す。
/// @param[out] sections 断面を追記する。
/// @return 断面数が MAX_RIVER_SAMPLES に収まれば true。超えるときは false。
bool MakeRiverSections(const scene::WaterSplineSnapshot& mesh, float spacing, bool reverse,
    std::vector<RiverSection>& sections);

/// @brief terrain.river.validate を登録する。
void RegisterRiverRuleOperator(OperatorRegistry& registry);

/// @brief terrain.relief.validate を登録する。
void RegisterTerrainReliefOperator(OperatorRegistry& registry);

/// @brief 地形の格子をワールド XZ 軸に平行な辺として扱えるか調べる。ワールドスケールが正で有限、かつ回転が無ければ true。
/// @param[in] pose 対象地形の最新のワールド Transform。
bool HasAxisAlignedTerrainAxes(const scene::Transform& pose);

/// @brief 地形ノードから継ぎ目の検査用タイルを読む。
/// @param[in] owner 地形を持つオブジェクト。
/// @param[out] out 読んだタイル。失敗時は変更しない。
/// @return 地形が有効で、格子・スケール・原点が検査に使えるなら true。
bool ReadSeamTile(const scene::GameObject& owner, TerrainSeamTile& out);

/// @brief 2 枚のタイルが辺を共有しているか探す。
/// @param[in] first 1 枚目のタイル。
/// @param[in] second 2 枚目のタイル。
/// @return 向かい合う辺の組 (first 側、second 側)。共有する辺が無ければ std::nullopt。
std::optional<std::pair<TerrainSeamEdge, TerrainSeamEdge>> FindTerrainSeam(const TerrainSeamTile& first, const TerrainSeamTile& second);

/// @brief terrain.seam.validate を登録する。
void RegisterTerrainSeamOperator(OperatorRegistry& registry);

/// @brief 地形を変更する Operator の雛形を作る。node 引数と、Edit モードで対象に地形がある間だけ有効になる poll を持つ。
/// @param[in] id Operator の ID。
/// @param[in] label 表示名。Undo の名前にも使う。
EditorOperator TerrainMutation(const char* id, const char* label);

/// @brief 読み込む画像の実パスを解決する。プロジェクト内を先に探し、無ければ SDK の共有素材の解決規則に従う。
/// @param[in] context Editor の文脈。
/// @param[in] path プロジェクト相対パス。
/// @return 実パス。path が空なら空文字列。
std::string ResolveTerrainInput(const EditorContext& context, const std::string& path);

/// @brief 編集後の地形を適用し、PCG の再生成を含めた 1 つの Undo として返す。
/// @param[in] context Op の文脈。
/// @param[in] go 地形を持つオブジェクト。
/// @param[in] after 適用する編集後の地形。
/// @param[in] label Undo の名前。
/// @param[in] geometry 形状が変わるなら true。false ならマテリアルだけの変更。
OpResult CommitTerrain(OpContext& context, scene::GameObject& go, scene::TerrainComponent after, const char* label, bool geometry = true);

/// @brief 地形マップの解析に使う地形タイルを集める。対象を先頭に並べる。
/// @param[in,out] world 対象を含むシーン。
/// @param[in] owner 対象の地形。
/// @param[in] args Op の引数。terrainTiles があればそれを使い、無ければ includeNeighbors に従って辺を共有するタイルを集める。
/// @param[out] surfaces 集めた解析面。
/// @return 集められたら true。タイルが 16 枚を超える、または対象が含まれないときは false。
bool ResolveMapSurfaces(scene::Scene& world, const scene::GameObject& owner, const OpArgs& args,
    std::vector<TerrainAnalysisSurface>& surfaces);

/// @brief 地形の補助アセットの保存先を、プロジェクトの Assets 配下に限って解決する。
/// @param[in] context Editor の文脈。
/// @param[in] requested 要求されたパス。
/// @param[in] suffix 要求するファイル名の末尾 (拡張子)。
/// @param[in] allowAbsolute true なら絶対パスも許す。
/// @return 解決したパス。プロジェクトが無い・拡張子が違う・Assets の外なら空。
std::filesystem::path TerrainAuthoringAssetPath(const EditorContext& context, const std::string& requested, std::string_view suffix,
    bool allowAbsolute = false);

/// @brief 流路解析の領域 (flowCenter / flowSize) を引数から読む。
/// @param[in] args Op の引数。
/// @param[in] owner 対象の地形。flowCenter の既定は地形の中心。
/// @param[in] sizeDefault flowSize の既定値 [m]。
TerrainFlowRegion ReadFlowRegion(const OpArgs& args, const scene::GameObject& owner, float sizeDefault = 0.0f);

/// @brief 地形マップの生成設定を引数から読む。未指定は既定値のまま。
/// @param[in] args Op の引数。
/// @param[in] owner 対象の地形。
TerrainMapSettings ReadMapSettings(const OpArgs& args, const scene::GameObject& owner);

/// @brief 流路解析の領域に関する引数 (terrainTiles / includeNeighbors / flowCenter / flowSize) を Operator へ足す。
/// @param[in,out] op 引数を足す Operator。
/// @param[in] defaultSize flowSize の既定値 [m]。
void AddTerrainFlowParameters(EditorOperator& op, float defaultSize);

/// @brief 地形マップの標本化に関する引数 (resolution / radius / flowFullArea) を Operator へ足す。
/// @param[in,out] op 引数を足す Operator。
void AddTerrainMapSamplingParameters(EditorOperator& op);

/// @brief 地形マップ (terrain.maps.*) の Operator を登録する。
void RegisterTerrainMapOperators(OperatorRegistry& registry);

/// @brief rules 引数から素材ベイクの規則 (最大 8 件) を読む。
/// @param[in] args Op の引数。
/// @param[out] settings 規則を書き込む設定。
/// @return 規則が配列で、1〜8 件で、各項目が正しければ true。
bool ReadMaterialRules(const OpArgs& args, TerrainMaterialBakeSettings& settings);

/// @brief 素材ルールに従ってレイヤーの重みをベイクし、Undo 付きで適用する。
OpResult RunTerrainMaterialBake(OpContext& context, const OpArgs& args);

/// @brief 掘削計画の高さとスプラットの変更を地形へ書き込む。
/// @param[in,out] terrain 書き込む地形。
/// @param[in] plan 適用する計画。
void ApplyRiverCarvePlan(scene::TerrainComponent& terrain, const TerrainRiverCarvePlan& plan);

/// @brief 流路掘削の設定を引数から読む。未指定は既定値のまま。
/// @param[in] args Op の引数。
/// @param[in] owner 対象の地形。
TerrainFlowCarveSettings ReadFlowCarveSettings(const OpArgs& args, const scene::GameObject& owner);

/// @brief 集水解析から流路を掘る。
/// @param[in] context Op の文脈。
/// @param[in] args Op の引数。
/// @param[in] preview true なら地形を変えず結果だけ返す。
OpResult RunTerrainFlowCarve(OpContext& context, const OpArgs& args, bool preview);

/// @brief 集水解析から流路ネットワーク (川・水面) を作る。
/// @param[in] context Op の文脈。
/// @param[in] args Op の引数。
/// @param[in] preview true ならシーンを変えず結果だけ返す。false のときは Undo の記録が有効であること。
OpResult RunTerrainFlowNetwork(OpContext& context, const OpArgs& args, bool preview);

/// @brief 素材ルールのベイク (terrain.maps.bake_materials)・流路の掘削とネットワーク (terrain.flow.*)・レシピの保存と読み込み (terrain.recipe.*) の Operator を登録する。
void RegisterNaturalTerrainOperators(OperatorRegistry& registry);

/// @brief 隣接する 2 枚の地形の共有辺をなじませ、対象の地形を Undo 付きで更新する。
/// @param[in] context Op の文脈。
/// @param[in] args Op の引数 (node / neighbor / blendRows / strength / maxCorrection)。
OpResult BlendTerrainSeam(OpContext& context, const OpArgs& args);

/// @brief 川のスプラインに沿って地形を掘り、岸を成形する。
/// @param[in] context Op の文脈。
/// @param[in] args Op の引数。
/// @param[in] preview true なら地形を変えず結果だけ返す。
OpResult CarveTerrainRiver(OpContext& context, const OpArgs& args, bool preview);

/// @brief 地形の編集系 Operator (川床掘削・継ぎ目・起伏・ハイトマップなど) を登録する。
void RegisterTerrainAuthoringOperators(OperatorRegistry& registry);

/// @brief terrain.drainage.inspect を登録する。
void RegisterTerrainDrainageOperator(OperatorRegistry& registry);

/// @brief terrain.resize を登録する。
void RegisterTerrainResizeOperator(OperatorRegistry& registry);

} // namespace fbzz::editor::terrain_ops
