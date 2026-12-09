/// @file    QualityPreset.cpp
/// @brief   画質プリセットの内容と、現在設定からの逆引き。
/// @author  Hasegawa Jin
/// @date    2026-08-23
#include <Graphics/Frame/View/RenderSettings.hpp>

#include <cstddef>
#include <iterator>

namespace fbzz::renderer {

namespace {

/// @note プリセット 1 段ぶんの構成。RenderSettings のうち「重さ」に効く項目だけを持つ。
/// @note 4 段を縦に並べて読めるよう構造体に切り出している。関数内の switch で個別代入を
/// @note       書くと段ごとの差分が目で追えなくなる。
struct PresetSpec {
    uint32_t shadowMapResolution;  ///< 影マップの解像度 [px]。
    int      shadowCascades;  ///< カスケード数。
    int      shadowPcfRadius;  ///< PCF の半径。
    bool     shadowPcss;  ///< PCSS を使うか。
    bool     ssao;              ///< postProcess.ambientOcclusion (軽い方の AO)
    bool     gtao;              ///< 高品質 AO。ssao と排他
    bool     fxaa;              ///< 軽い方の AA
    bool     taa;               ///< 高品質 AA。fxaa と排他
    bool     ssr;  ///< SSR を使うか。
    bool     volumetricLight;  ///< 体積光を使うか。
    bool     contactShadow;  ///< コンタクトシャドウを使うか。
    bool     motionBlur;  ///< モーションブラーを使うか。
    bool     lensFlare;  ///< レンズフレアを使うか。
    bool     bloom;  ///< ブルームを使うか。
};

constexpr PresetSpec kPresets[] = {
    /// @note Low    影を 1 枚 512、AA は FXAA、AO 以外の追加パスはすべて切る。
    { 512u,  1, 0, false, false, false, true,  false, false, false, false, false, false, false },
    /// @note Medium 影 1024 / 2 カスケード、SSAO と Bloom を戻す。
    { 1024u, 2, 1, false, true,  false, true,  false, false, false, false, false, false, true  },
    /// @note High   既定値。影 2048 / 4 カスケード、GTAO + TAA、接触影まで。
    { 2048u, 4, 2, false, false, true,  false, true,  true,  false, true,  false, true,  true  },
    /// @note Ultra  影 4096 / PCSS、体積光とモーションブラーまで全部入り。
    { 4096u, 4, 3, true,  false, true,  false, true,  true,  true,  true,  true,  true,  true  },
};

[[nodiscard]] const PresetSpec& SpecOf(QualityPreset preset)
{
    // プリセットの種類から表の行を返す。範囲外の値が来たら既定の High を返す (配列の範囲外アクセスを防ぐ)。
    const auto index = static_cast<size_t>(preset);
    return kPresets[index < std::size(kPresets) ? index : static_cast<size_t>(QualityPreset::High)];
}

[[nodiscard]] bool Matches(const RenderSettings& s, const PresetSpec& spec)
{
    // 現在の設定が、あるプリセットの全項目と完全に一致するかを返す。プリセットの逆引き (DetectQualityPreset) で使う。
    return s.shadow.mapResolution              == spec.shadowMapResolution
        && s.shadow.cascadeCount               == spec.shadowCascades
        && s.shadow.pcfRadius                  == spec.shadowPcfRadius
        && s.shadow.pcssEnabled                == spec.shadowPcss
        && s.postProcess.ambientOcclusion.enabled == spec.ssao
        && s.gtao.enabled                      == spec.gtao
        && s.postProcess.fxaaEnabled           == spec.fxaa
        && s.taa.enabled                       == spec.taa
        && s.ssr.enabled                       == spec.ssr
        && s.volumetricLight.enabled           == spec.volumetricLight
        && s.contactShadow.enabled             == spec.contactShadow
        && s.motionBlur.enabled                == spec.motionBlur
        && s.lensFlare.enabled                 == spec.lensFlare
        && s.postProcess.bloom.enabled         == spec.bloom;
}

} // namespace

void ApplyQualityPreset(RenderSettings& settings, QualityPreset preset)
{
    // オプション画面で画質プリセット (Low〜Ultra) が選ばれたときに呼ばれ、表の内容を描画設定へ書き込む。
    // 画質に関係する項目 (影・AO・AA・反射・体積光など) だけを変え、それ以外の設定には触らない。
    const PresetSpec& spec = SpecOf(preset);

    // 影: 解像度が高いほど鮮明で重い。カスケード (カメラからの距離で分けた複数枚の影マップ) の数、
    // PCF (周囲を平均して縁をぼかす) の半径、PCSS (遮蔽物からの距離で柔らかさを変える影) の有無。
    settings.shadow.mapResolution = spec.shadowMapResolution;
    settings.shadow.cascadeCount  = spec.shadowCascades;
    settings.shadow.pcfRadius     = spec.shadowPcfRadius;
    settings.shadow.pcssEnabled   = spec.shadowPcss;

    // AO (周囲の遮蔽による陰影) と AA (ギザギザの軽減)。それぞれ軽い方式と高品質な方式があり、同時には使えない。
    settings.postProcess.ambientOcclusion.enabled = spec.ssao;
    settings.gtao.enabled                         = spec.gtao;
    settings.postProcess.fxaaEnabled              = spec.fxaa;
    settings.taa.enabled                          = spec.taa;

    // 追加の効果 (画面内の反射、体積光、接触影、モーションブラー、レンズフレア、ブルーム)。
    settings.ssr.enabled             = spec.ssr;
    settings.volumetricLight.enabled = spec.volumetricLight;
    settings.contactShadow.enabled   = spec.contactShadow;
    settings.motionBlur.enabled      = spec.motionBlur;
    settings.lensFlare.enabled       = spec.lensFlare;
    settings.postProcess.bloom.enabled = spec.bloom;

    // 排他スロット (FXAA/TAA, SSAO/GTAO) の規則は 1 か所に集約されている。
    // プリセットの表が正しくても、ここを通しておけば表の書き間違いで
    // 両方立った状態が描画へ届くことはない。
    (void)settings.NormalizeExclusivePipelineSlots();
}

QualityPreset DetectQualityPreset(const RenderSettings& settings)
{
    // 現在の設定がどのプリセットに当たるかを返す (オプション画面の表示用)。

    // まず、全項目が完全一致するプリセットを探す。
    for (size_t i = 0; i < std::size(kPresets); ++i) {
        if (Matches(settings, kPresets[i])) {
            return static_cast<QualityPreset>(i);
        }
    }
    // どれとも一致しない = 個別に調整された状態。影の解像度を目安に
    // 一番近い (超えない) 段を返す。Option 画面が「カスタム」を持たない前提の妥協。
    const uint32_t resolution = settings.shadow.mapResolution;
    if (resolution >= kPresets[static_cast<size_t>(QualityPreset::Ultra)].shadowMapResolution) {
        return QualityPreset::Ultra;
    }
    if (resolution >= kPresets[static_cast<size_t>(QualityPreset::High)].shadowMapResolution) {
        return QualityPreset::High;
    }
    if (resolution >= kPresets[static_cast<size_t>(QualityPreset::Medium)].shadowMapResolution) {
        return QualityPreset::Medium;
    }
    return QualityPreset::Low;
}

} // namespace fbzz::renderer
