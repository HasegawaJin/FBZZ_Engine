/// @file    RenderSettings.hpp
/// @brief   Rendering and post-process settings.
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Graphics/Api.hpp>
#include <Core/Util/EnumTable.hpp>
#include <Graphics/Frame/View/RenderMode.hpp>
#include <Graphics/Frame/View/HybridQualitySettings.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/ClusteredSettings.hpp>
#include <Graphics/Frame/View/Settings/PostProcessSettings.hpp>
#include <Graphics/Frame/View/Settings/RenderGraphSettings.hpp>
#include <Graphics/Frame/View/Settings/SelectionSettings.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
#include <Graphics/Frame/View/Settings/VolumeSettings.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <cmath>

namespace fbzz::renderer {

enum class RenderingPipeline : uint8_t {
    Forward      = 0,
    Deferred     = 1,
    /// @note クラスタライトカリングを併用する経路。不透明の描き方は上の 2 つと同じで、
    /// @note 「点光源 / スポットをどう供給するか」だけが変わる。
    ForwardPlus  = 2,
    DeferredPlus = 3,
};

/// @brief RenderingPipeline の名前表。保存名は ProjectSettings.toml の pipeline に書く綴り、読み込みでは旧来の小文字・記号の綴りも受け付ける。
/// @note 保存名・読み込み別名の唯一の定義。手書きの変換関数を足さず、この表から引く。
inline constexpr util::EnumTable<RenderingPipeline, 4, 6> RENDERING_PIPELINE_TABLE{
    {{
        {RenderingPipeline::Forward,      "Forward"},
        {RenderingPipeline::Deferred,     "Deferred"},
        {RenderingPipeline::ForwardPlus,  "Forward+"},
        {RenderingPipeline::DeferredPlus, "Deferred+"},
    }},
    util::EnumNameCase::Sensitive,
    {{
        {"forward",       RenderingPipeline::Forward},
        {"deferred",      RenderingPipeline::Deferred},
        {"forward_plus",  RenderingPipeline::ForwardPlus},
        {"forward+",      RenderingPipeline::ForwardPlus},
        {"deferred_plus", RenderingPipeline::DeferredPlus},
        {"deferred+",     RenderingPipeline::DeferredPlus},
    }}};

/// @note Experimental geometry paths retain the existing draw path on unsupported devices or inputs.
/// @see Docs/design/gpu-driven-geometry.md
enum class GeometryDrawMode : uint8_t {
    CPU = 0,
    GPU_INDIRECT = 1,
    MESH_SHADER = 2,
    GPU_INSTANCE_INDIRECT = 3,
};

/// @note 比較用のビュー設定。対応するラスタ描画でのみ使用する。
enum class RasterGeometryMode : uint8_t {
    TRIANGLE_LIST,
    TRIANGLE_STRIP,
    INDEXED_FIBER_LIST,
};

enum class ViewMode : uint8_t {
    Lit             = 0,
    Unlit           = 1,
    WireframeLit    = 2,
    WireframeUnlit  = 3,
    RayHitDistance = 4,
    RayGeometricNormal = 5,
    RayInstanceId = 6,
};

struct RenderSettings {
    static constexpr uint32_t SEQUENCE_MOVIE_VIEW = 64; ///< 動画出力専用の描画資源を識別するビュー番号。
    uint32_t sequenceMovieSamplesPerDispatch = 0; ///< 動画ビューの 1 ディスパッチあたりのサンプル数。0 は通常描画。
    bool projectRayQueryInputs = false; ///< Raster ビューでプロジェクトの照会パス用に材質と変形を抽出するフレームごとの要求。
    RenderingPipeline pipeline  = RenderingPipeline::Forward;  ///< 描画パイプライン (Forward / Deferred など)。
    ViewMode          viewMode  = ViewMode::Lit;  ///< 表示モード (Lit / Unlit / ワイヤーフレーム)。
    bool shadowEnabled = true;  ///< 影を描くか。
    ShadowSettings shadow;  ///< 影の設定。
    /// @note 同じメッシュ・同じマテリアルの連続する描画を 1 回の Instanced Draw へ束ねる。
    /// @note 切れるようにしておくのは、束ねても絵が変わらないことと、減ったドロー数が
    /// @note       本当に束ねによるものだということを同じシーンで確かめられるようにするため。
    /// @see Docs/design/gpu-instancing.md
    bool gpuInstancing = true;
    /// @note ビュー単位で描画方式を比較するための切り替え。水面のトポロジー分割とカスタムシェーダーのフォールバックは方式によらず保つ。
    GeometryDrawMode geometryDrawMode = GeometryDrawMode::CPU;
    RasterGeometryMode rasterGeometryMode = RasterGeometryMode::TRIANGLE_LIST;  ///< ラスタライズに渡すジオメトリの組み方。
    /// @note 大量配置レンダラーの GPU カリングを切り替える診断用の比較スイッチ。オーサリング用コンポーネントはバックエンドの選択を公開しない。
    bool bulkInstanceGpuCulling = true;
    /// @note 画面空間 Compute (今は AO) を非同期コンピュートキューへ出し、描画と重ねる。
    /// @note 既定 false。絵が 1 ピクセルも変わらないことと、速くなることを測ってから入れる。
    /// @note 機械がコンピュートキューを持たない場合は true でも描画キューのまま動く (絵は同じ)。
    /// @see Docs/design/async-compute.md
    bool asyncCompute = false;
    /// @note 診断表示のうち Graphics が読まない物 (コライダー・NavMesh・ギズモ等) は
    /// @note       scene::DebugViewSettings (Engine) が持つ。ここに残すのは Graphics のパスが読む物だけ。
    bool showSelectionOutline = true;
    /// @note 各パスの RT サムネイルと CPU タイミングを ImGui で出す。
    /// @pre RenderSystem を ImGuiNewFrame〜Render の間で呼ぶこと。
    bool passViewerEnabled = false;
    /// @note RenderGraph の実行順の決め方。既定は登録順どおり。
    /// @note MinimizeLifetimes は同時に生きる中間 RT を減らす代わりに実行順が
    /// @note       登録順から離れる。申告漏れのあるパス (読むと言っていないものを束縛する
    /// @note       パス) はそこで即座に壊れるので、«申告が本当に揃っているか» を試す
    /// @note       診断モードとしても使える。既定を変えないのはそのため。
    RenderGraphSchedulePolicy schedulePolicy = RenderGraphSchedulePolicy::RegistrationOrder;
    /// @note RenderGraph のパス単位の上書き。既定は空 (＝素のパイプライン)。
    /// @note StripDebugVisualization では消さない。診断表示ではなく «この構成で描く»
    /// @note       という指定なので、Game View でも同じ絵が出なければ確かめる意味が無い。
    std::vector<RenderPassOverride> passOverrides;
    /// @note 全Particleのフレーム予算。0以下は無制限。RenderPassがエミッター順に残量を配分する。
    int particleBudget = 20000;
    bool particleBudgetEnabled = true;  ///< パーティクルのフレーム予算を適用するか。
    /// @note true のとき、パーティクル描画の上へ「重なり枚数」のヒートマップを上書きする診断表示。
    /// @note パーティクルの実コストは粒子数ではなく fill rate で決まるが、重なりは通常の
    /// @note       絵からは読めない。VFX Editor のプレビューから切り替えて使う。
    bool particleOverdrawView = false;
    /// @note trueならヒートマップ未描画領域に通常のMesh/SkinnedMesh表示を残す。
    bool particleOverdrawIncludeModels = false;
    /// @note true のとき、重なり枚数を GPU から CPU へ読み戻して統計を取る (ParticleOverdrawStats)。
    /// @note ヒートマップは見れば判るが、AI は数値でないと閾値を持てない。
    /// @note 読み戻しは GPU 同期でフレームを止めるので既定は false。
    bool particleOverdrawReadback = false;

    /// @brief ワイヤーフレーム表示 (Lit または Unlit) か。
    bool IsWireframe() const { return viewMode == ViewMode::WireframeLit || viewMode == ViewMode::WireframeUnlit; }
    /// @brief ライティングを使わない表示 (Unlit またはワイヤーフレーム Unlit) か。
    bool IsUnlit()     const { return viewMode == ViewMode::Unlit        || viewMode == ViewMode::WireframeUnlit; }

    /// @brief Graphics が描く診断表示 (ワイヤーフレーム・パスビューア・カスケード / ヒートマップ等) をすべて切る。
    /// @note Game View へ渡す設定を作るときに使う。Scene View で点けた表示をゲーム画面へ漏らさない。
    /// @warning Graphics が読む診断表示のフラグを足したら、ここ、CopyDebugVisualizationFrom と RenderSettingsTests にも足すこと。
    /// @note コライダー・NavMesh・ギズモ等の Engine 側の診断表示は scene::DebugViewSettings::StripForGameView が落とす。
    void StripDebugVisualization()
    {
        viewMode                      = ViewMode::Lit;
        passViewerEnabled             = false;
        particleOverdrawView          = false;
        particleOverdrawReadback      = false;
        shadow.debugVisualizeCascades = false;
        clustered.debugHeatmap        = false;
    }

    /// @note Scene View diagnostics remain live during Play without replacing the runtime pipeline, quality or Volume snapshot.
    void CopyDebugVisualizationFrom(const RenderSettings& source)
    {
        viewMode                     = source.viewMode;
        showSelectionOutline         = source.showSelectionOutline;
        outlineWidth                 = source.outlineWidth;
        for (int i = 0; i < 4; ++i) {
            outlineColor[i] = source.outlineColor[i];
        }
        passViewerEnabled            = source.passViewerEnabled;
        particleOverdrawView         = source.particleOverdrawView;
        particleOverdrawIncludeModels = source.particleOverdrawIncludeModels;
        particleOverdrawReadback      = source.particleOverdrawReadback;
        shadow.debugVisualizeCascades = source.shadow.debugVisualizeCascades;
        clustered.debugHeatmap        = source.clustered.debugHeatmap;
        clustered.forceAllLights      = source.clustered.forceAllLights;
    }

    PostProcessSettings postProcess;  ///< ポストプロセスの設定。Volume が丸ごと差し替える。

    /// @note ユーザー設定レイヤー (Option 画面の「明るさ」)。Composite が画面フェードの
    /// @note 直前に 1 度だけ掛ける。1.0 で無加工、0.5〜2.0 を想定。
    /// @note postProcess の中には置かない ─ ApplyVolumeSettings が丸ごと差し替えるので、
    /// @note PostProcessVolume へ入った瞬間にプレイヤーの設定が消える。
    /// @note exposure も兼用しない (あちらはプロファイルが自由に上書きしてよい絵作りの値)。
    float userBrightness = 1.0f;

    /// @note 描画スケール (Option 画面の「描画解像度」)。内部の描画解像度だけを倍率で変え、
    /// @note 出力先 (ウィンドウ / ビューポート RT) は元の寸法のまま保つ。
    /// @note GPU コストは面積比で効くので 0.7 でおよそ半分になる。1.0 で等倍。
    /// @note UI は全ポストプロセスの後に出力先へ直接描くので、この倍率の影響を受けない。
    /// @note 値が変わると中間 RT を作り直す。UI 側は離散値か「離した時だけ反映」にすること。
    float renderScale = 1.0f;

    /// @note 発光の強さ (Option 画面の「発光の強さ」)。bloom.intensity へ掛ける倍率。
    /// @note 直接動かさないのは userBrightness と同じ理由 (ApplyVolumeSettings が丸ごと差し替える)。
    float userBloomScale = 1.0f;

    /// @note 高度グラフィクス設定 — 追加コストが大きい機能はここでまとめて制御する。
    IBLSettings              ibl;
    SSRSettings              ssr;  ///< SSR の設定。
    VolumetricLightSettings  volumetricLight;  ///< 体積光の設定。
    FroxelFogSettings        froxelFog;  ///< Froxel フォグの設定。
    AutoExposureSettings     autoExposure;  ///< 自動露出の設定。
    TAASettings              taa;  ///< TAA の設定。
    MotionBlurSettings       motionBlur;  ///< モーションブラーの設定。
    GTAOSettings             gtao;  ///< GTAO の設定。
    ContactShadowSettings    contactShadow;  ///< コンタクトシャドウの設定。
    LensFlareSettings        lensFlare;  ///< レンズフレアの設定。
    LUTColorGradingSettings  lutColorGrading;  ///< LUT カラーグレーディングの設定。
    ClusteredSettings        clustered;  ///< クラスタードライティングの設定。

    float outlineWidth = 0.045f;  ///< 選択アウトラインの太さ。
    float outlineColor[4] = { 1.0f, 0.82f, 0.22f, 1.0f };  ///< 選択アウトラインの色 (RGBA)。
    std::vector<RenderSelectionID> selectedObjects;  ///< アウトラインを描く選択中のオブジェクト。

    /// @brief エディターで選択中か (selectedObjects は選択の子孫も含む)。
    [[nodiscard]] bool IsSelected(uint32_t index, uint32_t generation) const
    {
        for (const RenderSelectionID& selected : selectedObjects) {
            if (selected.index == index && selected.generation == generation) {
                return true;
            }
        }
        return false;
    }

    /// @note ランタイムの輪郭要求。エディタ選択とは別の RT (objectMask) へ描かれ、
    /// @note 見た目は CustomPostProcess のシェーダーが決める。ProjectSettings へは保存しない。
    std::vector<RenderObjectMaskRequest> objectMaskRequests;

    /// @note 保存する要求。GPU 能力による縮退結果はビューの Plan に置き、この値を変更しない。
    RenderModeRequest modeRequest;
    HybridQualitySettings hybridQuality;  ///< Hybrid 描画の品質設定。

    /// @note 排他的な論理スロットを正規化し、修正した競合をビットで返す。
    /// @note TOML・Inspector・ランタイムで別々の排他規則を持つと、設定経路によって
    /// @note       FXAA/TAA や SSAO/GTAO が二重に有効化されるため、判定をここへ集約する。
    enum PipelineConflict : uint32_t {
        PIPELINE_CONFLICT_NONE    = 0,
        PIPELINE_CONFLICT_AA_SLOT = 1u << 0,
        PIPELINE_CONFLICT_AO_SLOT = 1u << 1,
    };

    uint32_t NormalizeExclusivePipelineSlots()
    {
        uint32_t conflicts = PIPELINE_CONFLICT_NONE;
        if (taa.enabled && postProcess.fxaaEnabled) {
            taa.enabled = false;
            conflicts |= PIPELINE_CONFLICT_AA_SLOT;
        }
        if (gtao.enabled && postProcess.ambientOcclusion.enabled) {
            gtao.enabled = false;
            conflicts |= PIPELINE_CONFLICT_AO_SLOT;
        }
        return conflicts;
    }

    /// @note 登録順で最初の override を採用し、未指定のパスは許可する。
    [[nodiscard]] bool IsPassEnabled(std::string_view name) const
    {
        for (const auto& override : passOverrides) {
            if (override.MatchesPass(name)) {
                return override.enabled;
            }
        }
        return true;
    }

    /// @note ジッター・履歴確保・パス登録を同じ実効判定に揃える。
    [[nodiscard]] bool IsTaaActive() const
    {
        return taa.enabled && !postProcess.fxaaEnabled && IsPassEnabled("TAA");
    }

    /// @note 水域の存在では起動しない。大気・水中の積分、資源確保、Composite の読取を同じ設定に揃える。
    /// @see Docs/design/volumetric-light.md
    [[nodiscard]] bool IsVolumetricLightActive() const
    {
        return volumetricLight.enabled && IsPassEnabled("VolumetricLight") && volumetricLight.steps > 0
            && std::isfinite(volumetricLight.intensity) && volumetricLight.intensity > 0.0f
            && std::isfinite(volumetricLight.maxDist) && volumetricLight.maxDist > 0.0f;
    }

    [[nodiscard]] bool IsGtaoActive() const
    {
        return gtao.enabled && !postProcess.ambientOcclusion.enabled;
    }

    /// @note クラスタライティング経路を使うか。
    /// @note 実際に有効化できるかは CS とバッファが揃っているかにも依存するため、
    /// @note       RenderSystem 側でリソースの有無と AND を取ってから使うこと。
    [[nodiscard]] bool UsesClusteredLighting() const
    {
        return clustered.enabled
            && (pipeline == RenderingPipeline::ForwardPlus
             || pipeline == RenderingPipeline::DeferredPlus);
    }

    /// @note 不透明物を GBuffer へ描くパイプラインか。
    /// @note スクリーンスペース系 (SSAO / GTAO / SSR / 接触影) はどれも GBuffer の法線を要るので、
    /// @note この 1 つの条件が「有効にしても効かない」機能の境界を決める。
    /// @note RenderSystem のパス登録と UI の警告が同じ関数を見ること。
    /// @note 実際に入れるかは RT とシェーダーの有無にも依存するので、呼び出し側で AND を取る。
    [[nodiscard]] bool UsesGBuffer() const
    {
        return pipeline == RenderingPipeline::Deferred
            || pipeline == RenderingPipeline::DeferredPlus;
    }

    /// @note IBL は irradiance と prefilter の両キューブマップが揃って初めて有効になる。
    [[nodiscard]] bool HasValidIblAssets() const
    {
        return !ibl.irradiancePath.empty() && !ibl.prefilterPath.empty();
    }
};

/// @name 描画スケール
/// @{
/// @note renderScale として意味を持つ範囲。これを超える値は丸められる。
/// @note 上限 2.0 はスーパーサンプリング用。面積が 4 倍になり VRAM も 4 倍要る。
inline constexpr float kMinRenderScale = 0.5f;
inline constexpr float kMaxRenderScale = 2.0f;

/// @note 縮小してもここより小さくはしない。ポストプロセスが破綻して
/// @note 「軽くはなったが何も見えない」状態を避けるための床。
inline constexpr uint32_t kMinRenderWidth  = 640u;
inline constexpr uint32_t kMinRenderHeight = 360u;

/// @note 出力寸法と倍率から内部描画解像度を決める。
/// @note RenderTarget の生成側とビューポート計算側で同じ値を出す必要があり、丸めが
/// @note       1 ピクセルずれるだけでポストプロセスの UV が半テクセルずれるため、丸め規則を
/// @note       1 か所に閉じる。
/// @note 元の寸法が床より小さい場合は元の寸法をそのまま使う。小さなビューポートで
/// @note       床が勝ってしまい、縮小のつもりが拡大になるのを防ぐ。
inline void ResolveRenderResolution(uint32_t nativeWidth, uint32_t nativeHeight, float scale,
                                    uint32_t& outWidth, uint32_t& outHeight)
{
    const float clamped = (scale < kMinRenderScale) ? kMinRenderScale
                        : (scale > kMaxRenderScale) ? kMaxRenderScale
                                                    : scale;
    const auto apply = [clamped](uint32_t native, uint32_t minimum) -> uint32_t {
        if (native == 0u) {
            return 0u;
        }
        const float scaled = static_cast<float>(native) * clamped + 0.5f;
        const uint32_t value = static_cast<uint32_t>(scaled);
        const uint32_t floorValue = native < minimum ? native : minimum;
        return value < floorValue ? floorValue : value;
    };
    outWidth  = apply(nativeWidth,  kMinRenderWidth);
    outHeight = apply(nativeHeight, kMinRenderHeight);
}
/// @}

/// @note Option 画面の「画質」。1 つのつまみで重い機能をまとめて切り替える。
enum class QualityPreset : uint8_t {
    Low = 0,
    Medium,
    High,
    Ultra,
};

/// @note preset に対応する影・AA・AO・反射・体積光の構成を settings へ流し込む。
/// @note アセット参照 (IBL の cubemap パス) と絵作りのパラメーターには触れない。
/// @note 中身を Engine 側に置くのは、ゲーム側へ散らすと機能追加時に古いまま取り残されるため。
/// @note プリセットは出発点でしかないので、適用後に個別 setter で上書きできる。
FBZZ_GRAPHICS_API void ApplyQualityPreset(RenderSettings& settings, QualityPreset preset);

/// @note settings の構成が どのプリセットと一致するかを引き当てる。一致しなければ
/// @note 直近の (= より軽い側の) プリセットを返す。Option 画面の初期表示に使う。
[[nodiscard]] FBZZ_GRAPHICS_API QualityPreset DetectQualityPreset(const RenderSettings& settings);

} // namespace fbzz::renderer
