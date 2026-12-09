/// @file    WorldPcg.hpp
/// @brief   制作時のバイオーム配置プロファイルとセル分割による決定的な生成。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Scene/World/WorldCell.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {

/// @brief 1 種類の配置物をどこへどれだけ散布するかの規則。
struct WorldPcgRule {
    std::string key, name, biome, prototypeRef; ///< 規則の識別キー、表示名、対象バイオーム、配置するプロトタイプの参照。
    std::vector<asset::InstanceMeshPart> parts; ///< プロトタイプを構成するメッシュ部品。
    std::vector<float> lodHeights{0.2f, 0.08f, 0.02f, 0.0f}; ///< LOD を切り替える画面上の高さのしきい値。
    float spacing = 8.0f, density = 1.0f; ///< 間隔とノイズの尺度は [ワールド m]、傾斜とヨーは [度]。
    float noiseScale = 128.0f, clusterStrength = 0.0f; ///< 強度は一様密度からワールド座標に固定した滑らかな値ノイズによる密度への補間量。
    float minHeight = -100000.0f, maxHeight = 100000.0f; ///< 配置を許す標高の範囲 [ワールド m]。
    float minSlope = 0.0f, maxSlope = 45.0f; ///< 配置を許す傾斜の範囲 [度]。
    float minWaterDistance = 0.0f, maxWaterDistance = 1000000.0f; ///< 配置を許す水面までの距離の範囲 [ワールド m]。
    float minScale = 0.8f, maxScale = 1.2f; ///< 乱数で決める拡大率の範囲。
    float minYaw = 0.0f, maxYaw = 360.0f; ///< ヨー角の範囲 [度]。
    bool alignToSurface = false; ///< 面法線へ姿勢を揃えるか。
    bool includeHlod = true; ///< HLOD へ含めるか。
    float embedDepth = 0.0f, protectedDistance = 0.0f; ///< 埋め込みは面法線の逆方向。保護距離はワールド XZ で測る。
    std::string patchGroup; ///< patchGroup と noiseScale を共有するルールはワールド座標に固定した同じ生息地マスクを読む。
    float minPatch = 0.0f, maxPatch = 1.0f; ///< 生息地マスクの値がこの範囲内の地点だけを許す (0..1)。
    float minSpacing = 0.0f, waterFade = 0.0f; ///< 距離は [ワールド XZ m]。0 は間隔、水面フェード、隣接距離の上限をそれぞれ無効にする。
    std::string neighborRule; ///< 隣接距離の条件が参照する別ルールのキー。
    float minNeighborDistance = 0.0f, maxNeighborDistance = 0.0f; ///< neighborRule の配置物からの距離の範囲 [ワールド XZ m]。maxNeighborDistance が 0 なら無効。
    /// @see https://dev.epicgames.com/documentation/unreal-engine/open-world-tools-property-reference-in-unreal-engine Epic Open World Tools: Landscape Layers and Overlap Priority.
    std::string includeMaterial, excludeMaterial, competitionGroup; ///< 配置に必要な地表材質、避ける地表材質、配置を競わせるグループ名。
    float minMaterialWeight = 0.25f, excludeMaterialWeight = 0.35f; ///< includeMaterial の重みがこの値以上の地点だけを許す。excludeMaterialWeight 以上の excludeMaterial では棄却する。
    float competitionRadius = 0.0f, competitionPriority = 0.0f; ///< 競合する配置物の間隔 [ワールド XZ m]。competitionPriority の高い方が残る。
    float heightFade = 0.0f, slopeFade = 0.0f; ///< フェードは各許容範囲の内側にかかる。高さは [ワールド m]、傾斜と方位角は [度]。
    float aspectHeading = 0.0f, aspectHalfAngle = 180.0f, aspectMinSlope = 3.0f, aspectFade = 0.0f; ///< 下り方向の角度は +Z から +X に向けて増える。半角 180 度で方位フィルターを無効にする。
    /// @note ソースタグは生成したルートに対応し、セルの上限を適用した後の配置だけを含む。
    std::string canopySourceGroup, canopyGroup; ///< 樹冠の元になる配置グループと、この規則が属する樹冠グループ。
    float canopyRadius = 0.0f; ///< 樹冠の影響半径 [ワールド XZ m]。
    int minCanopyCount = 0, maxCanopyCount = -1; ///< 樹冠内で許す配置数の範囲。maxCanopyCount が -1 なら上限なし。
    bool scaleCompetitionRadius = false; ///< 競合半径に配置物の拡大率を掛けるか。
    bool useWaterLevel = false; ///< true なら水中の地点も候補にし、符号付き水面差 (負は水中) を minWaterOffset..maxWaterOffset で絞る。false なら水中は棄却する。
    float minWaterOffset = -1000000.0f, maxWaterOffset = 1000000.0f; ///< useWaterLevel のときに許す水面との差の範囲 [ワールド m]。
    float minNearRelief = -1000000.0f, maxNearRelief = 1000000.0f; ///< 近傍の比高の範囲 [ワールド m]。
    float minFarRelief = -1000000.0f, maxFarRelief = 1000000.0f; ///< 遠方の比高の範囲 [ワールド m]。
    float maxCliffDistance = 0.0f, cliffFarScale = 0.45f; ///< 崖までの距離の上限 [ワールド m]、0 で無効。cliffFarScale は上限の位置での拡大率の倍率で、崖際の 1 から線形に近づく。
    float minPathDistance = 0.0f, maxPathDistance = 1000000.0f, pathFade = 0.0f; ///< 道までの距離の範囲 [ワールド XZ m]。pathFade はその内側のフェード幅。
    float scaleBias = 1.0f; ///< スケールは lerp(minScale,maxScale,u^scaleBias)。1 より大きいと小石が増え、1 で従来のサンプリングを維持する。
    float embedJitter = 0.0f; ///< スケールと密度に依存せず、embedDepth に決定的な変位 [0,embedJitter] をワールドメートルで加える。
    float waterLevelFade = 0.0f; ///< 符号付き水位帯 [ワールド m] の内側で密度を徐々に変える。useWaterLevel が必要。
    bool alignDownslope = false; ///< +Y を面法線、+Z を下り方向に揃え、シードで決まるばらつき角 [度] を適用する。平地では制作時のヨーを保つ。
    float downslopeJitter = 0.0f; ///< alignDownslope のばらつき角 [度]。

    /// @brief 道までの距離による絞り込みを使うか返す。
    bool UsesPathBand() const { return minPathDistance > 0.0f || maxPathDistance < 1000000.0f || pathFade > 0.0f; }
    /// @brief 近傍の比高による絞り込みを使うか返す。
    bool UsesNearRelief() const { return minNearRelief > -1000000.0f || maxNearRelief < 1000000.0f; }
    /// @brief 遠方の比高による絞り込みを使うか返す。
    bool UsesFarRelief() const { return minFarRelief > -1000000.0f || maxFarRelief < 1000000.0f; }
};

/// @brief 生成範囲、予算、規則を束ねた散布の設定。
struct WorldPcgProfile {
    std::string key = "WorldPcg", name; ///< プロファイルの識別キーと表示名。
    WorldCellGrid grid; ///< 配置結果を分けるセルの格子。
    WorldCellBounds bounds{{0,0,0},{256,0,256}}; ///< 埋め込み後のルート位置がワールド XZ の半開区間内にあるかで所属を決める。Y は使わない。
    uint64_t seed = 1; ///< 決定的な乱数の種。
    uint32_t maxInstances = 100000; ///< 生成する配置数の上限。
    uint64_t maxCandidates = 1000000; ///< 評価する候補数の上限。
    std::vector<WorldPcgRule> rules; ///< 散布規則。
    std::vector<WorldCellBounds> exclusions; ///< 除外ボックスは境界を含むワールド XYZ の閉区間。
    uint32_t maxPlacementsPerCell = 0; ///< grid.origin を基準とする各 128 m の XZ セルで、全ルールを合わせた上限。0 で無効。
    std::string pathMaterial; ///< 道とみなす地表材質の名前。
};

/// @brief 地表材質 1 つ分の重み。
struct WorldPcgMaterialWeight {
    std::string_view material; ///< 材質名。参照先の寿命はプロファイルが持つ。
    float weight = 0.0f; ///< その地点での材質の混合率。
};

/// @brief サンプラーが返す地表 1 点の情報。
struct WorldPcgSurfaceSample {
    math::Vector3 position{}, normal{0,1,0}; ///< 地表の位置 [ワールド m] と面法線。
    float waterDistance = 1000000.0f, biomeDensity = 1.0f; ///< 水面までの距離 [ワールド m] とバイオームの密度 (0..1)。
    std::string biome; ///< 地点が属するバイオーム名。
    bool water = false, excluded = false; ///< 水域か、除外ボックスの内側か。
    std::span<const WorldPcgMaterialWeight> materialWeights; ///< 重みのキーはプロファイル参照。次のサンプラー呼び出しまで読み取れる必要がある。
    float waterOffset = std::numeric_limits<float>::quiet_NaN(); ///< NaN は利用できる生息地データがないことを示す。
    float nearRelief = std::numeric_limits<float>::quiet_NaN(); ///< 近傍の比高 [ワールド m]。NaN は生息地データなし。
    float farRelief = std::numeric_limits<float>::quiet_NaN(); ///< 遠方の比高 [ワールド m]。NaN は生息地データなし。
    float cliffDistance = std::numeric_limits<float>::quiet_NaN(); ///< 崖までの距離 [ワールド m]。NaN は生息地データなし。
    float pathDistance = std::numeric_limits<float>::quiet_NaN(); ///< 道までの距離 [ワールド m]。NaN は生息地データなし。
    bool onPath = false; ///< 道の上か。
};

/// @note 呼び出しスレッドで同期実行する。地面に穴があるか取得できない場合は false。
/// @note ワーカーには固定済みの不変サンプルを参照するコールバックを渡す。実行中の Scene は参照しない。
using WorldPcgSampler = std::function<bool(float worldX, float worldZ, WorldPcgSurfaceSample& out)>;
/// @note 地形、材質、マスクの基本フィルター通過後に、必要なら生息地フィールドを埋める。
using WorldPcgHabitatSampler = std::function<void(const WorldPcgRule& rule, WorldPcgSurfaceSample& sample)>;

/// @brief 1 つのセルに属する 1 規則分の配置結果。
struct WorldPcgCellGroup {
    WorldCellId cell; ///< 所属するセル。
    std::string ruleKey, prototypeRef; ///< 生成元の規則キーとプロトタイプの参照。
    bool includeHlod = true; ///< HLOD へ含めるか。
    std::vector<asset::InstanceMeshPart> parts; ///< 配置するメッシュ部品。
    std::vector<float> lodHeights; ///< LOD を切り替える高さのしきい値。
    std::vector<renderer::InstancePlacement> placements; ///< 位置は WorldCellOrigin(profile.grid,cell) を基準としたローカル値。ID は正の 31 ビットキー。
    std::vector<uint64_t> candidateKeys; ///< 完全な候補キーでハッシュ衝突を区別し、制作時の上書きを識別する。
};

/// @brief 候補が採用または棄却された理由ごとの件数。
struct WorldPcgStats {
    uint64_t candidates = 0; ///< 検討した候補の数。
    uint64_t accepted = 0; ///< 採用した数。
    uint64_t noSurface = 0; ///< 地表を取得できず棄却した数。
    uint64_t biomeRejected = 0; ///< 生息域が合わず棄却した数。
    uint64_t densityRejected = 0; ///< 密度の判定で棄却した数。
    uint64_t heightRejected = 0; ///< 高度の範囲外で棄却した数。
    uint64_t slopeRejected = 0; ///< 傾斜の範囲外で棄却した数。
    uint64_t waterRejected = 0; ///< 水域に重なり棄却した数。
    uint64_t exclusionRejected = 0; ///< 除外領域に入り棄却した数。
    uint64_t protectedRejected = 0; ///< 保護領域に入り棄却した数。
    uint64_t cellBudgetRejected = 0; ///< セルごとの配置数の予算を超えて棄却した数。
    uint64_t patchRejected = 0; ///< パッチの判定で棄却した数。
    uint64_t neighborRejected = 0; ///< 近傍の条件を満たさず棄却した数。
    uint64_t spacingRejected = 0; ///< 間隔の最小値を満たさず棄却した数。
    uint64_t materialRejected = 0; ///< 地表の材質が条件に合わず棄却した数。
    uint64_t competitionRejected = 0; ///< 他の候補との競合に負けて棄却した数。
    uint64_t aspectRejected = 0; ///< 地表の向きが条件に合わず棄却した数。
    uint64_t canopyRejected = 0; ///< 樹冠の条件で棄却した数。
    uint64_t waterLevelRejected = 0; ///< 水面の高さの条件で棄却した数。
    uint64_t reliefRejected = 0; ///< 起伏の条件で棄却した数。
    uint64_t cliffRejected = 0; ///< 崖の条件で棄却した数。
    uint64_t pathRejected = 0; ///< 道の条件で棄却した数。
};

/// @brief 生成結果。セルごとの配置、統計、再現性を確かめる指紋。
struct WorldPcgResult {
    std::vector<WorldPcgCellGroup> groups; ///< セルと規則ごとの配置。
    WorldPcgStats stats; ///< 棄却理由ごとの件数。
    std::string fingerprint; ///< 入力と結果から求めた指紋。同じ入力で同じ値になる。
};

inline constexpr std::size_t MAX_WORLD_PCG_DEBUG_SAMPLES = 1024;

/// @brief 棄却された地点 1 つ。
struct WorldPcgRejectedSample {
    math::Vector3 position; ///< 地点の位置 [ワールド m]。
    std::string ruleKey; ///< 棄却した規則のキー。
    std::string_view reason; ///< プレビューの棄却件数と共有する固定の理由キー。
};

/// @brief 棄却地点を件数制限付きで集める診断用の入出力。
struct WorldPcgDiagnostics {
    std::size_t maxSamples = 0; ///< 集める最大件数。MAX_WORLD_PCG_DEBUG_SAMPLES 以下。
    std::vector<WorldPcgRejectedSample> rejected; ///< 集めた棄却地点。
};

/// @brief 層状の巨岩、周囲の岩屑、岸辺の砂利、水没石、崖下のがれ場のルールを構築する。
/// @note 入力はメートル尺度の形状と接地位置のピボットを持つ岩や小石のプロトタイプ。アセット I/O や Scene の変更は行わない。
/// @note 既定の範囲は 256 m。生成前にプレビューで確認してプロトタイプの倍率と水位帯を調整する。
[[nodiscard]] FBZZ_ENGINE_API WorldPcgProfile CreateRockNaturePcgProfile(std::string_view rockPrototype, std::string_view pebblePrototype);

/// @brief ワールドの生成範囲、予算、散布ルールとその参照を検証する。
/// @param[in] profile 生成に使う設定。配置範囲と距離はワールド空間の [m]。
/// @param[out] diagnostic 最初の検証エラー。全項目が有効なら空にする。
[[nodiscard]] FBZZ_ENGINE_API bool ValidateWorldPcgProfile(const WorldPcgProfile& profile, std::string& diagnostic);
/// @return 候補やインスタンスの上限超過、ID 衝突を含め、失敗時は out を変更しない。
/// @note ワールド空間に固定したジッター格子により、範囲やセル寸法を変えても既存候補の位置は変わらない。
/// @note 任意の配置上限はフィルター後の候補を決定的に選び、ストリーミングセルは変えない。
/// @note 結果は生成した個体だけを所有し、保護済み配置と手動配置は読み取り専用入力とする。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/using-pcg-generation-modes-in-unreal-engine Epic PCG partitioned generation concepts.
[[nodiscard]] FBZZ_ENGINE_API bool GenerateWorldPcg(const WorldPcgProfile& profile, const WorldPcgSampler& sample,
    std::span<const math::Vector3> protectedPositions, WorldPcgResult& out, std::string& diagnostic,
    const WorldPcgHabitatSampler& sampleHabitat = {});
/// @note 棄却した地表地点を件数制限付きで決定的に抜き出す。地面のない地点は件数だけを記録する。
/// @return 失敗時は out と diagnostics を変更しない。採取サンプルは配置や指紋に影響しない。
[[nodiscard]] FBZZ_ENGINE_API bool GenerateWorldPcg(const WorldPcgProfile& profile, const WorldPcgSampler& sample,
    std::span<const math::Vector3> protectedPositions, WorldPcgResult& out, std::string& diagnostic,
    const WorldPcgHabitatSampler& sampleHabitat, WorldPcgDiagnostics* diagnostics);
/// @return 検証済みの UTF-8 TOML。失敗時は outText を変更しない。ファイル I/O は行わない。
[[nodiscard]] FBZZ_ENGINE_API bool SerializeWorldPcgProfile(const WorldPcgProfile& profile, std::string& outText, std::string& diagnostic);
/// @return 不正なテキストや未知の版では out を変更しない。ファイル I/O は行わない。
[[nodiscard]] FBZZ_ENGINE_API bool DeserializeWorldPcgProfile(std::string_view text, WorldPcgProfile& out, std::string& diagnostic);
/// @note ネイティブ UTF-8 TOML の .pcg プロファイルはルールと表示定義を保持する。生成した配置は保存しない。
/// @return 無効、未知の版、読み取り不能な入力では out を変更しない。
[[nodiscard]] FBZZ_ENGINE_API bool LoadWorldPcgProfile(std::string_view path, WorldPcgProfile& out, std::string& diagnostic);
/// @return 検証後にアトミックに書き込む。検証に失敗したら既存ファイルを置き換えない。
[[nodiscard]] FBZZ_ENGINE_API bool SaveWorldPcgProfile(std::string_view path, const WorldPcgProfile& profile, std::string& diagnostic);

}
