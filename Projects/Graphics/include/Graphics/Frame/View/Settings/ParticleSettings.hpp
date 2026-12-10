/// @file    ParticleSettings.hpp
/// @brief   パーティクル描画の予算と重なり枚数の診断表示の設定と項目一覧。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <tuple>

namespace fbzz::renderer {

/// @brief パーティクル描画のフレーム予算と、重なり枚数 (オーバードロー) の診断表示の設定。
struct ParticleSettings {
    bool budgetEnabled = true;  ///< パーティクルのフレーム予算を適用するか。
    /// @note 全Particleのフレーム予算。0以下は無制限。RenderPassがエミッター順に残量を配分する。
    int budget = 20000;
    /// @note true のとき、パーティクル描画の上へ「重なり枚数」のヒートマップを上書きする診断表示。
    /// @note パーティクルの実コストは粒子数ではなく fill rate で決まるが、重なりは通常の
    /// @note       絵からは読めない。VFX Editor のプレビューから切り替えて使う。
    bool overdrawView = false;
    /// @note trueならヒートマップ未描画領域に通常のMesh/SkinnedMesh表示を残す。
    bool overdrawIncludeModels = false;
    /// @note true のとき、重なり枚数を GPU から CPU へ読み戻して統計を取る (ParticleOverdrawStats)。
    /// @note ヒートマップは見れば判るが、AI は数値でないと閾値を持てない。
    /// @note 読み戻しは GPU 同期でフレームを止めるので既定は false。
    bool overdrawReadback = false;
};

/// @brief ParticleSettings の項目一覧。並びがアセット (.fzdata) の `[particles]` 節の項目の並びになる。
/// @note overdraw* は診断表示で、アセットも ProjectSettings も保存しない。
/// @note `InProject` の綴りは ProjectSettings.toml の `[render]` の旧来のキー。
inline constexpr auto PARTICLE_SETTINGS_FIELDS = std::tuple{
    AssetField("enabled", &ParticleSettings::budgetEnabled).InProject("particleBudgetEnabled"),
    AssetField("budget", &ParticleSettings::budget).InProject("particleBudget"),
    RuntimeField("overdrawView", &ParticleSettings::overdrawView),
    RuntimeField("overdrawIncludeModels", &ParticleSettings::overdrawIncludeModels),
    RuntimeField("overdrawReadback", &ParticleSettings::overdrawReadback),
};
static_assert(IsCompleteSettingFieldList<ParticleSettings>(PARTICLE_SETTINGS_FIELDS),
    "ParticleSettings にメンバーを足したら PARTICLE_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief ParticleSettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<ParticleSettings> = PARTICLE_SETTINGS_FIELDS;

} // namespace fbzz::renderer
