/// @file    QualityPreset.cpp
/// @brief   画質プリセットの内容と、現在設定からの逆引き。
/// @author  Hasegawa Jin
/// @date    2026-08-23
#include <Graphics/Frame/View/RenderSettings.hpp>

#include <array>
#include <cstddef>
#include <tuple>
#include <type_traits>

namespace fbzz::renderer {

namespace {

/// @brief プリセットの段数 (Low / Medium / High / Ultra)。値の並びの添字は QualityPreset の値と同じ。
constexpr std::size_t PRESET_COUNT = 4;

/// @brief 設定 1 項目の、プリセットごとの値。
/// @tparam Access 設定 (const でも非 const でも) から項目の参照を返す関数の型。
/// @tparam Value 項目の型 (bool / int / uint32_t)。
/// @note 項目ごとに 1 行ずつ値を並べる。プリセットごとに行を並べると、14 個の値が位置だけで意味を持ち、段ごとの差分が追えなくなるため。
template<typename Access, typename Value>
struct PresetItem {
    Access access;                              ///< RenderSettings から項目を取り出す関数。
    std::array<Value, PRESET_COUNT> values;     ///< プリセット (Low〜Ultra) ごとの値。
};

/// @brief 描画設定の節 section の項目 member を、プリセットの項目にする。
/// @param[in] section RenderSettings の節 (例 &RenderSettings::shadow)。
/// @param[in] member 節の中の項目 (例 &ShadowSettings::mapResolution)。
/// @param[in] low Low の値。
/// @param[in] medium Medium の値。
/// @param[in] high High の値。
/// @param[in] ultra Ultra の値。
template<typename Section, typename Value>
[[nodiscard]] auto Item(Section RenderSettings::* section, Value Section::* member,
                        std::type_identity_t<Value> low, std::type_identity_t<Value> medium,
                        std::type_identity_t<Value> high, std::type_identity_t<Value> ultra)
{
    const auto access = [section, member](auto& settings) -> auto& { return settings.*section.*member; };
    return PresetItem<decltype(access), Value>{access, {low, medium, high, ultra}};
}

/// @brief 入れ子の節 (postProcess の中のブルームなど) の項目を、プリセットの項目にする。
/// @param[in] section RenderSettings の節 (例 &RenderSettings::postProcess)。
/// @param[in] inner 節の中の入れ子の節 (例 &PostProcessSettings::bloom)。
/// @param[in] member 入れ子の節の中の項目 (例 &BloomSettings::enabled)。
/// @param[in] low Low の値。
/// @param[in] medium Medium の値。
/// @param[in] high High の値。
/// @param[in] ultra Ultra の値。
template<typename Section, typename Inner, typename Value>
[[nodiscard]] auto Item(Section RenderSettings::* section, Inner Section::* inner, Value Inner::* member,
                        std::type_identity_t<Value> low, std::type_identity_t<Value> medium,
                        std::type_identity_t<Value> high, std::type_identity_t<Value> ultra)
{
    const auto access = [section, inner, member](auto& settings) -> auto& { return settings.*section.*inner.*member; };
    return PresetItem<decltype(access), Value>{access, {low, medium, high, ultra}};
}

/// @brief プリセットが決める項目の一覧。RenderSettings のうち「重さ」に効く項目だけを持つ。
/// @note 列は左から Low / Medium / High / Ultra。Low は影を 1 枚 512・AA は FXAA・AO 以外の追加パスはすべて切る。
/// @note Medium は影 1024 / 2 カスケードで SSAO と Bloom を戻す。High (既定値) は影 2048 / 4 カスケード・GTAO + TAA・接触影まで。Ultra は影 4096 / PCSS で体積光とモーションブラーまで全部入り。
/// @note 行の順は、影 (解像度・カスケード数・PCF 半径・PCSS)、AO と AA (軽い方式と高品質な方式があり同時には使えない)、追加の効果 (反射・体積光・接触影・モーションブラー・レンズフレア・ブルーム)。
/// @note 先頭の項目 (影の解像度) は、どのプリセットにも一致しない設定を最も近い段へ寄せる DetectQualityPreset も使う。
const auto PRESET_ITEMS = std::tuple{
    Item(&RenderSettings::shadow, &ShadowSettings::mapResolution,   512u, 1024u, 2048u, 4096u),
    Item(&RenderSettings::shadow, &ShadowSettings::cascadeCount,    1,    2,     4,     4),
    Item(&RenderSettings::shadow, &ShadowSettings::pcfRadius,       0,    1,     2,     3),
    Item(&RenderSettings::shadow, &ShadowSettings::pcssEnabled,     false, false, false, true),

    Item(&RenderSettings::postProcess, &PostProcessSettings::ambientOcclusion, &AmbientOcclusionSettings::enabled, false, true, false, false),
    Item(&RenderSettings::gtao,        &GTAOSettings::enabled,            false, false, true,  true),
    Item(&RenderSettings::postProcess, &PostProcessSettings::fxaaEnabled, true,  true,  false, false),
    Item(&RenderSettings::taa,         &TAASettings::enabled,             false, false, true,  true),

    Item(&RenderSettings::ssr,             &SSRSettings::enabled,             false, false, true,  true),
    Item(&RenderSettings::volumetricLight, &VolumetricLightSettings::enabled, false, false, false, true),
    Item(&RenderSettings::contactShadow,   &ContactShadowSettings::enabled,   false, false, true,  true),
    Item(&RenderSettings::motionBlur,      &MotionBlurSettings::enabled,      false, false, false, true),
    Item(&RenderSettings::lensFlare,       &LensFlareSettings::enabled,       false, false, true,  true),
    Item(&RenderSettings::postProcess, &PostProcessSettings::bloom, &BloomSettings::enabled, false, true, true, true),
};

/// @brief プリセットの種類を表の列の添字にする。範囲外の値が来たら既定の High にする (配列の範囲外アクセスを防ぐ)。
[[nodiscard]] std::size_t ColumnOf(QualityPreset preset)
{
    const auto index = static_cast<std::size_t>(preset);
    return index < PRESET_COUNT ? index : static_cast<std::size_t>(QualityPreset::High);
}

/// @brief 現在の設定が、表の column 列 (1 つのプリセット) の全項目と完全に一致するかを返す。プリセットの逆引き (DetectQualityPreset) で使う。
[[nodiscard]] bool Matches(const RenderSettings& settings, std::size_t column)
{
    return std::apply([&](const auto&... item) { return ((item.access(settings) == item.values[column]) && ...); }, PRESET_ITEMS);
}

/// @brief 表の column 列の影の解像度 [px]。表の先頭の項目。
[[nodiscard]] uint32_t ShadowResolutionOf(QualityPreset preset)
{
    return std::get<0>(PRESET_ITEMS).values[ColumnOf(preset)];
}

} // namespace

void ApplyQualityPreset(RenderSettings& settings, QualityPreset preset)
{
    // オプション画面で画質プリセット (Low〜Ultra) が選ばれたときに呼ばれ、表の内容を描画設定へ書き込む。
    // 画質に関係する項目 (影・AO・AA・反射・体積光など) だけを変え、それ以外の設定には触らない。
    const std::size_t column = ColumnOf(preset);
    std::apply([&](const auto&... item) { ((item.access(settings) = item.values[column]), ...); }, PRESET_ITEMS);

    // 排他スロット (FXAA/TAA, SSAO/GTAO) の規則は 1 か所に集約されている。
    // プリセットの表が正しくても、ここを通しておけば表の書き間違いで
    // 両方立った状態が描画へ届くことはない。
    (void)settings.NormalizeExclusivePipelineSlots();
}

QualityPreset DetectQualityPreset(const RenderSettings& settings)
{
    // 現在の設定がどのプリセットに当たるかを返す (オプション画面の表示用)。

    // まず、全項目が完全一致するプリセットを探す。
    for (std::size_t column = 0; column < PRESET_COUNT; ++column) {
        if (Matches(settings, column)) {
            return static_cast<QualityPreset>(column);
        }
    }
    // どれとも一致しない = 個別に調整された状態。影の解像度を目安に
    // 一番近い (超えない) 段を返す。Option 画面が「カスタム」を持たない前提の妥協。
    const uint32_t resolution = settings.shadow.mapResolution;
    if (resolution >= ShadowResolutionOf(QualityPreset::Ultra)) {
        return QualityPreset::Ultra;
    }
    if (resolution >= ShadowResolutionOf(QualityPreset::High)) {
        return QualityPreset::High;
    }
    if (resolution >= ShadowResolutionOf(QualityPreset::Medium)) {
        return QualityPreset::Medium;
    }
    return QualityPreset::Low;
}

} // namespace fbzz::renderer
