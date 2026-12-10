/// @file    VolumeSettings.hpp
/// @brief   PostProcessVolume が上書きできる「シーンのルック」設定の全体。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/PostProcessSettings.hpp>
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <tuple>
#include <type_traits>

namespace fbzz::renderer {

/// @note VolumeSettings — PostProcessVolume が上書きできる「シーンのルック」設定の全体。
/// @note ポストプロセスも高度グラフィクスも「この場所ではどう見えるか」を決める設定なので、
/// @note ブレンドできる単位を 1 つの型へ集約する。
/// @note RenderSettings をそのまま使わないのは、pipeline / shadow / デバッグ表示が
/// @note 「プロジェクトの構成」で、場所ごとに切り替えるものではないため。
/// @note IBL も含めない ─ EnvironmentLightComponent が既に唯一の所有者になっている。
struct VolumeSettings {
    PostProcessSettings     post;  ///< ポストプロセスの設定。
    SSRSettings             ssr;  ///< SSR の設定。
    GTAOSettings            gtao;  ///< GTAO の設定。
    ContactShadowSettings   contactShadow;  ///< コンタクトシャドウの設定。
    TAASettings             taa;  ///< TAA の設定。
    MotionBlurSettings      motionBlur;  ///< モーションブラーの設定。
    VolumetricLightSettings volumetricLight;  ///< 体積光の設定。
    /// @note グリッド寸法は Volume でブレンドしない。ApplyVolumeSettings が
    /// @note       RenderSettings 側の寸法を残す (解像度が変わるとボリュームの再確保が走る)。
    FroxelFogSettings       froxelFog;
    AutoExposureSettings    autoExposure;  ///< 自動露出の設定。
    LensFlareSettings       lensFlare;  ///< レンズフレアの設定。
    LUTColorGradingSettings lutColorGrading;  ///< LUT カラーグレーディングの設定。

    /// @note 既定は「全効果 OFF」。ルックの供給源は VolumeOverride のリストで、
    /// @note 「リストに入っている効果だけが効く」のが唯一の規則。
    /// @note 個々の XxxSettings の既定値は他の経路 (旧シーン・単体テスト) が期待しているので触らない。
    /// @note 全効果 OFF にするのは、項目一覧で EnablesEffect を付けた項目 (効果の ON/OFF) をすべて false にすることで行う。定義は下の ForEachVolumeSettingField の後ろ。
    VolumeSettings();

    /// @note 排他的な論理スロット (AA: FXAA/TAA, AO: SSAO/GTAO) を正規化する。
    /// @note 両方をリストへ入れることは操作として可能なので、履歴バッファを必要としない
    /// @note 既存パス (FXAA / SSAO) を優先する。
    void NormalizeExclusiveSlots()
    {
        if (taa.enabled && post.fxaaEnabled) {
            taa.enabled  = false;
        }
        if (gtao.enabled && post.ambientOcclusion.enabled) {
            gtao.enabled = false;
        }
    }
};

/// @brief VolumeSettings の節 (直下のメンバー) を 1 つずつ並べた一覧。メンバーポインターのタプル。
/// @note Volume の効果の収集 (VolumeEffectParams)・ApplyVolumeSettings・全効果 OFF の初期化が、この一覧から節ごとの項目一覧を回す。
/// @note VolumeSettings は構築時に初期化するのでコンストラクターを持ち、メンバー数をコンパイル時に数えられない。節を足したらここへ 1 行足すこと。足し忘れは、その節の項目が Volume から外れる (ApplyVolumeSettings が写さず、効果の上書きも出ない) ので VolumeOverrideFormatGoldenTests の ApplyVolumeSettings の記録 (節を 1 つずつ書き出す) が検出する。
inline constexpr auto VOLUME_SETTINGS_SECTIONS = std::tuple{
    &VolumeSettings::post,
    &VolumeSettings::ssr,
    &VolumeSettings::gtao,
    &VolumeSettings::contactShadow,
    &VolumeSettings::taa,
    &VolumeSettings::motionBlur,
    &VolumeSettings::volumetricLight,
    &VolumeSettings::froxelFog,
    &VolumeSettings::autoExposure,
    &VolumeSettings::lensFlare,
    &VolumeSettings::lutColorGrading,
};

/// @brief VolumeSettings のすべての節の項目を、入れ子の節の中まで 1 つずつ訪問する。
/// @param[in] visit 項目ごとに呼ぶ関数 `visit(locate, field)`。locate は VolumeSettings (根) から項目の持ち主 (節の実体) を返す関数。
/// @note 道筋 (locate) だけを渡すので、1 回集めて保存し、あとで任意の VolumeSettings へ当てられる。
template<typename Visitor>
void ForEachVolumeSettingField(const Visitor& visit)
{
    std::apply([&visit](const auto... member) {
        (ForEachLeafSettingField<typename detail::ValueOfMemberPointer<std::remove_cvref_t<decltype(member)>>::Type>(
             [member](auto& root) -> auto& { return root.*member; }, visit),
         ...);
    }, VOLUME_SETTINGS_SECTIONS);
}

inline VolumeSettings::VolumeSettings()
{
    // 効果の ON/OFF の項目 (EnablesEffect) をすべて false にして、全効果 OFF から始める。
    ForEachVolumeSettingField([this](const auto& locate, const auto& field) {
        using Value = typename std::remove_cvref_t<decltype(field)>::ValueType;
        if constexpr (std::is_same_v<Value, bool>) {
            if (field.volume.enablesEffect) {
                locate(*this).*(field.member) = false;
            }
        }
    });
}

} // namespace fbzz::renderer
