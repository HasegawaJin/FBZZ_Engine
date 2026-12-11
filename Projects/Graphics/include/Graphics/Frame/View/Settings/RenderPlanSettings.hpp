/// @file    RenderPlanSettings.hpp
/// @brief   ビューをどの方式・どの表示で描くかの要求 (パイプライン・表示モード・動画出力・RT 照会) と項目一覧。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Core/Util/EnumTable.hpp>
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <tuple>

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

/// @brief RenderingPipeline の保存名を添字順に並べた配列。項目一覧の Named が使う。
/// @note 値は RENDERING_PIPELINE_TABLE の保存名と同じで、食い違うと下の static_assert が止める。
inline constexpr const char* const RENDERING_PIPELINE_NAMES[] = {"Forward", "Deferred", "Forward+", "Deferred+"};

namespace detail {

/// @brief RENDERING_PIPELINE_NAMES の各要素が RENDERING_PIPELINE_TABLE の保存名と一致するか。
constexpr bool PipelineNamesMatchTable()
{
    for (std::size_t i = 0; i < std::size(RENDERING_PIPELINE_NAMES); ++i) {
        const auto name = RENDERING_PIPELINE_TABLE.TryToString(static_cast<RenderingPipeline>(i));
        if (!name || *name != std::string_view(RENDERING_PIPELINE_NAMES[i])) {
            return false;
        }
    }
    return true;
}

} // namespace detail

static_assert(std::size(RENDERING_PIPELINE_NAMES) == RENDERING_PIPELINE_TABLE.Size(),
    "RENDERING_PIPELINE_NAMES の要素数が RENDERING_PIPELINE_TABLE と一致しない。");
static_assert(detail::PipelineNamesMatchTable(),
    "RENDERING_PIPELINE_NAMES が RENDERING_PIPELINE_TABLE の保存名と食い違っている。");

/// @brief 保存名 (旧来の別名を含む) から RenderingPipeline の添字を引く。未知の名前は fallback を返す。
/// @param[in] text 保存名。
/// @param[in] fallback 未知の名前のときに返す添字 (現在の値)。
/// @return 列挙値の整数表現。
/// @note 項目一覧の Parsed へ渡し、ProjectSettings の読み込みが別名を受け付ける規則を名前表 1 つに保つ。
[[nodiscard]] constexpr std::size_t ParseRenderingPipelineIndex(std::string_view text, std::size_t fallback)
{
    return static_cast<std::size_t>(RENDERING_PIPELINE_TABLE.FromStringOr(text, static_cast<RenderingPipeline>(fallback)));
}

enum class ViewMode : uint8_t {
    Lit             = 0,
    Unlit           = 1,
    WireframeLit    = 2,
    WireframeUnlit  = 3,
    RayHitDistance = 4,
    RayGeometricNormal = 5,
    RayInstanceId = 6,
};

/// @brief ビューをどの方式・どの表示で描くかの要求。
struct RenderPlanSettings {
    static constexpr uint32_t SEQUENCE_MOVIE_VIEW = 64; ///< 動画出力専用の描画資源を識別するビュー番号。

    RenderingPipeline pipeline = RenderingPipeline::Forward;  ///< 描画パイプライン (Forward / Deferred など)。
    ViewMode          viewMode = ViewMode::Lit;  ///< 表示モード (Lit / Unlit / ワイヤーフレーム)。
    uint32_t sequenceMovieSamplesPerDispatch = 0; ///< 動画ビューの 1 ディスパッチあたりのサンプル数。0 は通常描画。
    bool projectRayQueryInputs = false; ///< Raster ビューでプロジェクトの照会パス用に材質と変形を抽出するフレームごとの要求。

    /// @brief ワイヤーフレーム表示 (Lit または Unlit) か。判定の唯一の定義。RenderSettings::IsWireframe と描画パスの両方がここを呼ぶ。
    [[nodiscard]] constexpr bool IsWireframe() const { return viewMode == ViewMode::WireframeLit || viewMode == ViewMode::WireframeUnlit; }
    /// @brief ライティングを使わない表示 (Unlit またはワイヤーフレーム Unlit) か。判定の唯一の定義。
    [[nodiscard]] constexpr bool IsUnlit() const { return viewMode == ViewMode::Unlit || viewMode == ViewMode::WireframeUnlit; }
    /// @brief 不透明物を GBuffer へ描くパイプライン (Deferred / DeferredPlus) か。判定の唯一の定義。RenderSettings::UsesGBuffer と描画パスの両方がここを呼ぶ。
    [[nodiscard]] constexpr bool UsesGBuffer() const
    {
        return pipeline == RenderingPipeline::Deferred || pipeline == RenderingPipeline::DeferredPlus;
    }
};

/// @brief RenderPlanSettings の項目一覧。
/// @note アセット (.fzdata) が保存するのは pipeline だけ。viewMode は ProjectSettings.toml だけが整数で保存する診断表示で、残りの 2 項目はフレームごとの要求なので保存しない。
/// @note pipeline の読み込みは旧来の綴り (小文字・記号) も受け付ける。規則は RENDERING_PIPELINE_TABLE が持つ。
inline constexpr auto RENDER_PLAN_SETTINGS_FIELDS = std::tuple{
    AssetField("pipeline", &RenderPlanSettings::pipeline)
        .Named(RENDERING_PIPELINE_NAMES, std::size(RENDERING_PIPELINE_NAMES))
        .Parsed(&ParseRenderingPipelineIndex).InProject("pipeline"),
    RuntimeField("viewMode", &RenderPlanSettings::viewMode).InProject("viewMode"),
    RuntimeField("sequenceMovieSamplesPerDispatch", &RenderPlanSettings::sequenceMovieSamplesPerDispatch),
    RuntimeField("projectRayQueryInputs", &RenderPlanSettings::projectRayQueryInputs),
};
static_assert(IsCompleteSettingFieldList<RenderPlanSettings>(RENDER_PLAN_SETTINGS_FIELDS),
    "RenderPlanSettings にメンバーを足したら RENDER_PLAN_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief RenderPlanSettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<RenderPlanSettings> = RENDER_PLAN_SETTINGS_FIELDS;

} // namespace fbzz::renderer
