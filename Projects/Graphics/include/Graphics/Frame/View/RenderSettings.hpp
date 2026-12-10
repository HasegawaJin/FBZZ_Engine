/// @file    RenderSettings.hpp
/// @brief   Rendering and post-process settings.
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Graphics/Api.hpp>
#include <Core/Util/AggregateMemberCount.hpp>
#include <Graphics/Frame/View/RenderMode.hpp>
#include <Graphics/Frame/View/HybridQualitySettings.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/ClusteredSettings.hpp>
#include <Graphics/Frame/View/Settings/DisplaySettings.hpp>
#include <Graphics/Frame/View/Settings/GeometrySettings.hpp>
#include <Graphics/Frame/View/Settings/ParticleSettings.hpp>
#include <Graphics/Frame/View/Settings/PostProcessSettings.hpp>
#include <Graphics/Frame/View/Settings/RenderGraphSettings.hpp>
#include <Graphics/Frame/View/Settings/RenderPlanSettings.hpp>
#include <Graphics/Frame/View/Settings/SelectionSettings.hpp>
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
#include <Graphics/Frame/View/Settings/VolumeSettings.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <cmath>

namespace fbzz::renderer {

/// @brief 描画設定。直下のメンバーは機能別の「節」(構造体) だけで、設定の値は必ずどれかの節に入る。
/// @note 節を足したら RENDER_SETTINGS_SECTIONS へも足すこと。書き漏れはメンバー数との static_assert が止める。
/// @note パスが読む設定は節の型で指す (`FindSettingsSection<ShadowSettings>(settings)`)。
struct RenderSettings {
    RenderPlanSettings plan;  ///< 描画パイプライン・表示モード・動画出力・RT 照会の要求。
    ShadowSettings shadow;  ///< 影の設定。
    GeometrySettings geometry;  ///< ジオメトリの描き方 (描画方式・インスタンス化・非同期コンピュート)。
    ParticleSettings particles;  ///< パーティクルのフレーム予算と重なり枚数の診断表示。
    SelectionSettings selection;  ///< 選択アウトラインとオブジェクトマスクの要求。
    RenderGraphSettings graph;  ///< RenderGraph の実行順・パス単位の上書き・パスビューア。
    PostProcessSettings postProcess;  ///< ポストプロセスの設定。Volume が丸ごと差し替える。
    DisplaySettings display;  ///< ユーザーが Option 画面から変える表示 (明るさ・描画解像度・発光の強さ)。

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

    /// @note 保存する要求。GPU 能力による縮退結果はビューの Plan に置き、この値を変更しない。
    RenderModeRequest modeRequest;
    HybridQualitySettings hybridQuality;  ///< Hybrid 描画の品質設定。

    /// @brief ワイヤーフレーム表示 (Lit または Unlit) か。
    bool IsWireframe() const { return plan.viewMode == ViewMode::WireframeLit || plan.viewMode == ViewMode::WireframeUnlit; }
    /// @brief ライティングを使わない表示 (Unlit またはワイヤーフレーム Unlit) か。
    bool IsUnlit()     const { return plan.viewMode == ViewMode::Unlit        || plan.viewMode == ViewMode::WireframeUnlit; }

    /// @brief Graphics が描く診断表示 (ワイヤーフレーム・パスビューア・カスケード / ヒートマップ等) をすべて切る。
    /// @note Game View へ渡す設定を作るときに使う。Scene View で点けた表示をゲーム画面へ漏らさない。
    /// @warning Graphics が読む診断表示のフラグを足したら、ここ、CopyDebugVisualizationFrom と RenderSettingsTests にも足すこと。
    /// @note コライダー・NavMesh・ギズモ等の Engine 側の診断表示は scene::DebugViewSettings::StripForGameView が落とす。
    void StripDebugVisualization()
    {
        plan.viewMode                 = ViewMode::Lit;
        graph.passViewerEnabled       = false;
        particles.overdrawView        = false;
        particles.overdrawReadback    = false;
        shadow.debugVisualizeCascades = false;
        clustered.debugHeatmap        = false;
    }

    /// @note Scene View diagnostics remain live during Play without replacing the runtime pipeline, quality or Volume snapshot.
    void CopyDebugVisualizationFrom(const RenderSettings& source)
    {
        plan.viewMode                 = source.plan.viewMode;
        selection.showOutline         = source.selection.showOutline;
        selection.outlineWidth        = source.selection.outlineWidth;
        for (int i = 0; i < 4; ++i) {
            selection.outlineColor[i] = source.selection.outlineColor[i];
        }
        graph.passViewerEnabled       = source.graph.passViewerEnabled;
        particles.overdrawView        = source.particles.overdrawView;
        particles.overdrawIncludeModels = source.particles.overdrawIncludeModels;
        particles.overdrawReadback    = source.particles.overdrawReadback;
        shadow.debugVisualizeCascades = source.shadow.debugVisualizeCascades;
        clustered.debugHeatmap        = source.clustered.debugHeatmap;
        clustered.forceAllLights      = source.clustered.forceAllLights;
    }

    /// @brief エディターで選択中か (selection.selectedObjects は選択の子孫も含む)。
    [[nodiscard]] bool IsSelected(uint32_t index, uint32_t generation) const
    {
        for (const RenderSelectionID& selected : selection.selectedObjects) {
            if (selected.index == index && selected.generation == generation) {
                return true;
            }
        }
        return false;
    }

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
        for (const auto& override : graph.passOverrides) {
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
            && (plan.pipeline == RenderingPipeline::ForwardPlus
             || plan.pipeline == RenderingPipeline::DeferredPlus);
    }

    /// @note 不透明物を GBuffer へ描くパイプラインか。
    /// @note スクリーンスペース系 (SSAO / GTAO / SSR / 接触影) はどれも GBuffer の法線を要るので、
    /// @note この 1 つの条件が「有効にしても効かない」機能の境界を決める。
    /// @note RenderSystem のパス登録と UI の警告が同じ関数を見ること。
    /// @note 実際に入れるかは RT とシェーダーの有無にも依存するので、呼び出し側で AND を取る。
    [[nodiscard]] bool UsesGBuffer() const
    {
        return plan.pipeline == RenderingPipeline::Deferred
            || plan.pipeline == RenderingPipeline::DeferredPlus;
    }

    /// @note IBL は irradiance と prefilter の両キューブマップが揃って初めて有効になる。
    [[nodiscard]] bool HasValidIblAssets() const
    {
        return !ibl.irradiancePath.empty() && !ibl.prefilterPath.empty();
    }
};

/// @brief RenderSettings の節 (直下のメンバー) を 1 つずつ並べた一覧。メンバーポインターのタプル。
/// @note 資産・プロジェクトの読み書きが節ごとに項目一覧を回す (CopySettingsOwnedBy・ReflectSettingSections) ときと、
/// @note       パスが設定の節を型で受け取る (FindSettingsSection) ときの、唯一の節の台帳。
/// @note 並びは RenderSettings のメンバーの宣言順。節を足したら RenderSettings と、この一覧の両方へ書く。
inline constexpr auto RENDER_SETTINGS_SECTIONS = std::tuple{
    &RenderSettings::plan,
    &RenderSettings::shadow,
    &RenderSettings::geometry,
    &RenderSettings::particles,
    &RenderSettings::selection,
    &RenderSettings::graph,
    &RenderSettings::postProcess,
    &RenderSettings::display,
    &RenderSettings::ibl,
    &RenderSettings::ssr,
    &RenderSettings::volumetricLight,
    &RenderSettings::froxelFog,
    &RenderSettings::autoExposure,
    &RenderSettings::taa,
    &RenderSettings::motionBlur,
    &RenderSettings::gtao,
    &RenderSettings::contactShadow,
    &RenderSettings::lensFlare,
    &RenderSettings::lutColorGrading,
    &RenderSettings::clustered,
    &RenderSettings::modeRequest,
    &RenderSettings::hybridQuality,
};
static_assert(std::tuple_size_v<std::remove_cvref_t<decltype(RENDER_SETTINGS_SECTIONS)>> == util::AggregateMemberCount<RenderSettings>,
    "RenderSettings に節を足したら RENDER_SETTINGS_SECTIONS へも 1 行足すこと。節に入らないメンバーを RenderSettings の直下へ置かないこと。");

namespace detail {

/// @brief メンバーポインター型 Section Owner::* から Section を取り出す。
template<typename MemberPointer>
struct SectionOfPointer;

template<typename Section, typename Owner>
struct SectionOfPointer<Section Owner::*> {
    using Type = Section; ///< 節の型。
};

/// @brief RENDER_SETTINGS_SECTIONS の Index 番目の節の型。
template<std::size_t Index>
using SectionAt = typename SectionOfPointer<std::tuple_element_t<Index, std::remove_cvref_t<decltype(RENDER_SETTINGS_SECTIONS)>>>::Type;

/// @brief RENDER_SETTINGS_SECTIONS に型 Section の節がいくつあるか。
template<typename Section>
constexpr std::size_t CountSectionsOfType()
{
    constexpr std::size_t SECTION_COUNT = std::tuple_size_v<std::remove_cvref_t<decltype(RENDER_SETTINGS_SECTIONS)>>;
    return []<std::size_t... Index>(std::index_sequence<Index...>) {
        return (std::size_t{0} + ... + (std::is_same_v<SectionAt<Index>, Section> ? std::size_t{1} : std::size_t{0}));
    }(std::make_index_sequence<SECTION_COUNT>{});
}

/// @brief どの節の型も一覧にちょうど 1 つだけか (型で節を引けるか)。
constexpr bool SectionTypesAreUnique()
{
    constexpr std::size_t SECTION_COUNT = std::tuple_size_v<std::remove_cvref_t<decltype(RENDER_SETTINGS_SECTIONS)>>;
    return []<std::size_t... Index>(std::index_sequence<Index...>) {
        return (true && ... && (CountSectionsOfType<SectionAt<Index>>() == 1));
    }(std::make_index_sequence<SECTION_COUNT>{});
}

/// @brief 1 つの節について、owner が一致する項目だけを source から target へコピーする。項目一覧を持たない節は何もしない。
template<typename Section>
void CopySectionOwnedBy(const Section& source, Section& target, SettingOwner owner)
{
    if constexpr (HAS_SETTING_FIELDS<Section>) {
        CopySettingFields(source, target, SETTING_FIELDS_OF<Section>, owner);
    }
}

} // namespace detail

static_assert(detail::SectionTypesAreUnique(),
    "RENDER_SETTINGS_SECTIONS に同じ型の節が 2 つある。型で節を引けなくなるので、節ごとに別の型にすること。");

/// @brief 型 Section の節を返す。パスが「設定のどの節を読むか」を型で宣言するための取り出し口。
/// @tparam Section 節の型 (ShadowSettings など)。RENDER_SETTINGS_SECTIONS にちょうど 1 つ載っていること。
/// @param[in] settings 描画設定。
/// @return settings の中の、型 Section の節への参照。
/// @note 載っていない型や、同じ型の節が 2 つある場合はコンパイルエラーになる。
template<typename Section>
[[nodiscard]] constexpr const Section& FindSettingsSection(const RenderSettings& settings)
{
    static_assert(detail::CountSectionsOfType<Section>() == 1,
        "FindSettingsSection: この型の節が RENDER_SETTINGS_SECTIONS に 1 つだけ載っていない。");
    return settings.*std::get<Section RenderSettings::*>(RENDER_SETTINGS_SECTIONS);
}

/// @copydoc FindSettingsSection(const RenderSettings&)
template<typename Section>
[[nodiscard]] constexpr Section& FindSettingsSection(RenderSettings& settings)
{
    static_assert(detail::CountSectionsOfType<Section>() == 1,
        "FindSettingsSection: この型の節が RENDER_SETTINGS_SECTIONS に 1 つだけ載っていない。");
    return settings.*std::get<Section RenderSettings::*>(RENDER_SETTINGS_SECTIONS);
}

/// @brief 設定の節を型で探す取り出し口。パスの部品の取り出し (PassPartSource の Settings 引数) へそのまま渡せる。
/// @note `HAS<T>` は T が RENDER_SETTINGS_SECTIONS にちょうど 1 つ載っている型なら true。`Get<T>(settings)` は FindSettingsSection<T> と同じ。
struct RenderSettingsSections {
    /// @tparam T 調べる型。
    template<typename T>
    static constexpr bool HAS = detail::CountSectionsOfType<T>() == 1;

    /// @brief 型 T の節を返す。HAS が true の型でだけ呼ぶこと。
    /// @tparam T 節の型。
    /// @param[in] settings 描画設定。
    /// @return settings の中の、型 T の節への参照。
    template<typename T>
    [[nodiscard]] static const T& Get(const RenderSettings& settings)
    {
        return FindSettingsSection<T>(settings);
    }
};

/// @brief すべての節を一覧の順に訪問する。
/// @param[in] settings 描画設定 (const でも非 const でもよい)。
/// @param[in] visit 節ごとに呼ぶ関数。引数は節への参照。
template<typename Settings, typename Visitor>
constexpr void ForEachSettingsSection(Settings& settings, Visitor&& visit)
{
    std::apply([&](const auto... member) { (visit(settings.*member), ...); }, RENDER_SETTINGS_SECTIONS);
}

/// @brief owner が一致する列挙型の項目が、すべての節で保存名の数の範囲内か調べる。
/// @param[in] settings 調べる描画設定。
/// @param[in] owner 調べる項目の持ち主 (アセットなら SettingOwner::Asset)。
/// @return すべて範囲内なら true。項目一覧を持たない節は調べない。
[[nodiscard]] inline bool AreSettingEnumsInRange(const RenderSettings& settings, SettingOwner owner)
{
    bool inRange = true;
    ForEachSettingsSection(settings, [&](const auto& section) {
        using Section = std::remove_cvref_t<decltype(section)>;
        if constexpr (HAS_SETTING_FIELDS<Section>) {
            inRange = AreEnumFieldsInRange(section, SETTING_FIELDS_OF<Section>, owner) && inRange;
        }
    });
    return inRange;
}

/// @brief owner が一致する項目を、すべての節について source から target へコピーする。
/// @param[in] source コピー元。
/// @param[out] target コピー先。owner が一致しない項目と、項目一覧を持たない節は変更しない。
/// @param[in] owner コピーする項目の持ち主 (アセットなら SettingOwner::Asset)。
inline void CopySettingsOwnedBy(const RenderSettings& source, RenderSettings& target, SettingOwner owner)
{
    std::apply([&](const auto... member) { (detail::CopySectionOwnedBy(source.*member, target.*member, owner), ...); },
        RENDER_SETTINGS_SECTIONS);
}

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
