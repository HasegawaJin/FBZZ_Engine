/// @file    WaterSystem.hpp
/// @brief   水面の実効波 (.mat × 倍率 × 環境風) の解決と、剛体の着水 (波紋・しぶき) の検出。
/// @author  Hasegawa Jin
/// @date    2026-09-11
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Core/Scheduler/ISystem.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Scene/Fields/FlowFieldEval.hpp>
#include <Fluid/Fields/GerstnerWaves.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fbzz::asset {
class DataAsset;
class WaterWavesAsset;
struct MaterialAsset;
struct MaterialAssetAuthoring;
}

namespace fbzz::scene {

struct Transform;
class Scene;

/// @brief 各水面の制御点とワールド姿勢から不変のスプライン形状を構築または再利用する。
/// @param[in,out] scene WaterComponent のスプラインスナップショットを準備する対象 Scene。
FBZZ_ENGINE_API void PrepareWaterSplineSnapshots(Scene& scene);
/// @brief 元のスプラインを更新した後、Zone の共有形状とメンバーの所有関係を準備する。
FBZZ_ENGINE_API void PrepareWaterZoneSnapshots(Scene& scene);
/// @brief 元のスプライン、Zone の共有水面、対応する除外ボックスを準備する。
FBZZ_ENGINE_API void PrepareWaterSceneSurfaces(Scene& scene);
/// @brief 現在のシーンの水面入力を、一つの不変なシミュレーション読み取り境界として公開する。
FBZZ_ENGINE_API void PrepareWaterSimulationSurfaces(Scene& scene);
/// @brief Zone メンバーの有効な共有所有者を返す。存在しない場合は自身の Water を返す。
[[nodiscard]] FBZZ_ENGINE_API WaterComponent* ResolveWaterZoneOwner(Scene& scene, EntityID entity);
/// @brief ワールド空間の現在値を照会する前に、水面の不変なスプライン形状を構築または再利用する。
/// @param[in,out] water 共有ランタイムスナップショットを受け取る水面コンポーネント。
/// @param[in] transform スナップショットの検証や再構築に使う現在のワールド姿勢。
/// @return 対応する矩形または有効な現在のスプラインスナップショットで true。
[[nodiscard]] FBZZ_ENGINE_API bool PrepareWaterSplineSnapshot(WaterComponent& water, const Transform& transform);
/// @brief 現在の水面形状を準備する前に、水面の制作時またはバインド先の制御点を解決する。
[[nodiscard]] FBZZ_ENGINE_API bool PrepareWaterSplineSnapshot(Scene& scene, EntityID ownerId,
    WaterComponent& water, const Transform& transform);

/// @note 水の .mat が持つ «種類» のキー。Engine の解決処理と Editor の Inspector が同じ名前を引く。
namespace water_keys {
inline constexpr const char* kWaveDirection[4]  = { "wave0Direction",  "wave1Direction",  "wave2Direction",  "wave3Direction"  };
inline constexpr const char* kWaveAmplitude[4]  = { "wave0Amplitude",  "wave1Amplitude",  "wave2Amplitude",  "wave3Amplitude"  };
inline constexpr const char* kWaveWavelength[4] = { "wave0Wavelength", "wave1Wavelength", "wave2Wavelength", "wave3Wavelength" };
inline constexpr const char* kWaveSteepness[4]  = { "wave0Steepness",  "wave1Steepness",  "wave2Steepness",  "wave3Steepness"  };
/// @note 旧材質との互換用キー。水面の解決では読み取らない。
inline constexpr const char* kWindResponse  = "windResponse";
/// @note Rectangle の基流速度 [m/s]。Spline は制御点の流速を使う。
inline constexpr const char* kCurrentSpeed  = "currentSpeed";
/// @note 波の «群» の深さ [0,1]。0 でどの波頭も同じ高さ、上げるほど大きい波の塊と凪が交互に来る。
inline constexpr const char* kWaveGrouping  = "waveGrouping";
/// @note 方向広がり [0,1]。0 で «1 波 1 方向» の直線的な波頭、上げるほど波頭が有限の長さに切れる。
inline constexpr const char* kWaveSpread    = "waveSpread";
inline constexpr const char* kFlowDirection = "flowDirection";
}

/// @note 既存の波解決 API との互換用。現在の水面は環境風から独立している。
struct WaterWind {
    bool          active    = false; ///< 風が有効か。
    math::Vector3 direction = { 1.0f, 0.0f, 0.0f }; ///< 風の向き (ワールド空間、正規化済み)。
    float         speed     = 0.0f; ///< 水面での流速 [m/s]
};

/// @note 旧 API との互換用に保持する基準風速 [m/s]。
inline constexpr float kWaveGrowthReferenceWindSpeed = 10.0f;

/// @note .mat の波に個体の倍率を掛け、water.waves / water.current を組み立てる。
FBZZ_ENGINE_API void ResolveWaterWaves(WaterComponent& water, const asset::MaterialAsset* material, const WaterWind& wind);
/// @note 呼び出し側が所有する不変値だけから波を導出し、プレビューのスナップショット寿命を保つ。
FBZZ_ENGINE_API void ResolveWaterWaves(WaterComponent& water, const asset::MaterialAssetAuthoring& material, const WaterWind& wind);

/// @note water.materialPath の .mat を引く。未設定・読込失敗なら nullptr。
[[nodiscard]] FBZZ_ENGINE_API const asset::MaterialAsset* LoadWaterMaterial(const WaterComponent& water);
/// @note 材質パスの .mat のオーサリングの読み取り用スナップショットを引く。パスが空なら nullptr。
[[nodiscard]] FBZZ_ENGINE_API asset::MaterialAsset::AuthoringSnapshotPtr LoadWaterMaterialSnapshot(const std::string& materialPath);

/// @brief 物理の波と近景描画が使う最密区間の頂点間隔 [ワールド m]。
/// @note 集中格子では nearCellSize と均一格子の間隔の小さい方を使い、カメラへ依存させない。
/// @see Docs/design/water-waves.md 有限の矩形を保つカメラ集中グリッド。
[[nodiscard]] FBZZ_ENGINE_API math::Vector2 ResolveWaterCellSize(const WaterComponent& water, const Transform& transform);

/// @note ワールド座標に着水の波紋を 1 つ置く。大きさはメートルで決め、水面の広さに依らず揃える。
/// @param[in] strength 影響の強さ。0〜1。
/// @note 輪の正本は water.ripples (ワールド座標)。描画パスはそれを読んで焼くだけなので、
/// @note       ここで両方へ積む必要はない。
FBZZ_ENGINE_API void EmitWaterRipple(WaterComponent& water, const Transform& transform,
                     const math::Vector3& worldPos, float strength);

/// @note 生きている輪の寿命を進め、頂点で刻めるかを測り直す。
/// @note System 側で進める理由: 描画パスでやると SceneView と GameView で 2 回進む。
FBZZ_ENGINE_API void UpdateWaterRipples(WaterComponent& water, const Transform& transform, float dt);

/// @note シーンの流れから «この水面の形と質感に出るもの» を選び、water.surfaceFlows へ書く。

/// @note 拾うのは半径 (Baked は extents) を持ち、XZ がその半径ぶん広げた矩形と交わるもので、
/// @note (|形の高さ|, 流速) の強い順に kWaterSurfaceFlowCount 本まで。
/// @note 半径の無い要素と横倒しの渦を外すのは «どこまで効くか» が決まらないため。流速としては
/// @note       SampleFlow が出し続けるので、浮力と水中判定からは消えない。
/// @warning Baked の vectorField ポインタは今フレームだけ有効。毎フレーム呼び直すこと。
/// @see Docs/design/water-waves.md 「流れの場が水面に出る 3 つの道」
FBZZ_ENGINE_API void ResolveWaterSurfaceFlows(WaterComponent& water, const Transform& transform,
                              const std::vector<ActiveFlowField>& fields);

/// @note 水面の «その点の» 流速 [m/s] (ワールド、y は常に 0)。

/// @param[in] surfaceBaseY 水面 GameObject のワールド Y。流れは水面の高さでサンプルする。
/// @note Rectangle は .mat current、Spline は点ごとの authored flow を基流にし、明示 FlowField を足す。
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 WaterFlowVelocityAt(const WaterComponent& water,
                                                const std::vector<ActiveFlowField>& fields,
                                                float surfaceBaseY,
                                                const math::Vector3& worldPos,
                                                float time,
                                                WaterSurfaceReadView view = WaterSurfaceReadView::LIVE_QUERY);

/// @brief 水面の波・着水・水との干渉を更新するシステム。
class WaterSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "WaterSystem"; }
    /// @note 物理が動かした直後の位置で着水を見る。解決した波は同じフレームの描画と、次の物理ステップが読む。
    Phase            GetPhase()   const override { return Phase::PostPhysics; }
    /// @note 編集中も走らせる。止めると .mat の波を編集している間、ビューポートの水面が動かない。
    RunMode          GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief 水面の波を解決し、剛体の着水と退水を検出して更新する。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;

private:
    /// @brief 波アセットごとの、生成結果と診断を保持するキャッシュ。
    struct WaveAssetCache {
        /// @brief 波の生成を試みた入力の記録。
        struct GenerationAttempt {
            const asset::DataAsset* source; ///< 生成元のデータアセット。
            std::uint64_t signature; ///< 設定の識別用ハッシュ。
            bool succeeded; ///< 生成に成功したか。
        };
        /// @brief 生成した基本波の一式。
        struct GeneratedWaves {
            std::array<fluid::GerstnerWave, fluid::MAX_BASE_GERSTNER_WAVES> values{}; ///< 生成した Gerstner 波。
            std::uint32_t count = 0; ///< 有効な波の数。
            float grouping = 0.0f; ///< 波の集まり具合 (生成の入力値)。
            float spread = 0.0f; ///< 波の向きの広がり (生成の入力値)。
            math::Vector2 directionDisplay = math::Vector2::ZERO; ///< 表示用の波の向き。
        };
        /// @brief 波の生成に失敗した理由の記録。
        struct Diagnostic {
            const asset::DataAsset* source; ///< 失敗したときの生成元のデータアセット。
            std::uint64_t settingsSignature; ///< 失敗したときの設定の識別用ハッシュ。
            std::string_view reason; ///< 理由は静的な文字列リテラルを参照する。
        };
        std::string referencePath; ///< コンポーネントの再追加、参照変更、プリセット変更で試行と最後の正常値を破棄する。
        WaterSeaPreset preset = WaterSeaPreset::AUTHORED; ///< 前回の生成に使った海のプリセット。
        std::uint64_t componentLifetime = 0; ///< 所有コンポーネントの寿命識別値。ID の再利用を検出する。
        std::optional<GenerationAttempt> attempt; ///< 最後に試みた生成の入力。同じ入力なら再試行しない。
        std::optional<GeneratedWaves> lastGood; ///< 水面ごとの振幅倍率や現在の材質を適用する前の生成結果。
        std::optional<Diagnostic> diagnostic; ///< 最後に出した診断。同じ内容を何度も出さないために保持する。
        bool seen = false; ///< 今回の更新で水面が存在したか。false のまま残ったものは更新の最後に捨てる。
    };

    /// @brief 波のアセット (またはプリセット) の解決結果。
    struct WaveResolution {
        const asset::DataAsset* resolved = nullptr; ///< 解決したデータアセット。アセットまたは内蔵プリセット。
        std::uint64_t settingsSignature = 0; ///< 生成設定の識別用ハッシュ。
        std::string_view reason; ///< 失敗した理由。空なら成功。静的な文字列リテラルを参照する。
    };

    /// @brief 着水を判定する水面 1 つ。
    struct SplashTarget {
        WaterComponent* water; ///< 水面。
        const Transform* transform; ///< 水面の姿勢。
        EntityID owner; ///< 水面のエンティティ。
    };

    /// @brief 剛体 1 つの水中判定の状態。
    struct BodyState {
        bool  submerged = false; ///< 前のフレームで水中にいたか。
        float wakeTimer = 0.0f; ///< 着水・退水の演出を出してからの経過時間 [s]。
        bool  seen      = false; ///< 今回の更新で観測したか。false のまま残ったものは更新の最後に捨てる。
    };

    /// @brief 今フレームの剛体 1 つの位置・速度と、水面との位置関係。
    struct BodySample {
        math::Vector3 position; ///< 剛体のワールド位置。
        math::Vector3 velocity; ///< 剛体の速度 [m/s]。
        math::Vector3 surfacePoint; ///< 剛体の真下 (または真上) の水面上の点。
        bool submerged = false; ///< 水中にいるか。
    };

    /// @brief 水面の波の基本値を、参照アセットまたはプリセットから解決して水面へ反映する。
    /// @param[in] scene 対象の Scene。
    /// @param[in] entity 水面の個体。
    /// @param[in,out] water 解決した波を書き込む水面。
    void PrepareResolvedWaves(const Scene& scene, EntityID entity, WaterComponent& water);

    /// @brief 有効な全水面の波を解決する。
    void PrepareAllWaves(Scene& scene);

    /// @brief 水面の波キャッシュを返す。参照・寿命・プリセットが変わっていれば作り直し、今回見たと記録する。
    WaveAssetCache& AcquireWaveCache(const Scene& scene, EntityID entity, const WaterComponent& water);

    /// @brief 波のアセットを解決し、設定が変わっていれば生成し直してキャッシュへ残す。
    /// @return 解決したアセットと、失敗の理由 (成功なら空)。
    static WaveResolution RefreshGeneratedWaves(WaveAssetCache& cache, const WaterComponent& water);

    /// @brief 波の解決の失敗を、同じ内容を繰り返さずにログへ出し、キャッシュへ記録する。
    static void ReportWaveFailure(WaveAssetCache& cache, const WaveResolution& resolution,
        const std::string& referencePath);

    /// @brief 親ごと有効な水面の、セルの実寸・流れ・波紋を更新し、着水を判定する水面の一覧を返す。
    static std::vector<SplashTarget> PrepareWaterSurfaces(Scene& scene, float dt);

    /// @brief 位置を含む最初の水面と、その高さの標本を返す。無ければ nullptr。
    static const SplashTarget* FindSplashTarget(const std::vector<SplashTarget>& targets, const math::Vector3& p,
        float time, WaterSurfaceReadView view, WaterSurfaceHeightSample& sample);

    /// @brief 全剛体の着水・退水・航跡を検出して演出を出す。
    void UpdateBodies(SystemContext& ctx, const std::vector<SplashTarget>& targets);

    /// @brief 剛体 1 つについて、水面との位置関係を求め、着水・退水・航跡の演出を出す。
    void UpdateBody(SystemContext& ctx, EntityID id, const math::Vector3& position, const math::Vector3& velocity,
        const std::vector<SplashTarget>& targets);

    /// @brief 着水・退水の波紋としぶきと、水面を横切る航跡の波紋を出す。
    static void EmitBodyEffects(SystemContext& ctx, const SplashTarget& target, BodyState& state,
        const BodySample& body);
    std::unordered_map<uint64_t, BodyState> m_bodies; ///< 剛体ごとの «前のフレームで水中に居たか»。キーは EntityID (generation << 32 | index)。
    std::unordered_map<uint64_t, WaveAssetCache> m_waveAssets; ///< 水面ごとの波アセットのキャッシュ。キーは EntityID (generation << 32 | index)。
    std::uint64_t m_waveAssetSceneGeneration = 0; ///< WaterSystem は Scene 切替後も生存するため、last-good の寿命を Scene に揃える。
};

}
