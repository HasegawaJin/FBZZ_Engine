/// @file    VolumeOverrides.hpp
/// @brief   組み込みの VolumeOverride。設定の項目一覧から動く効果と、カスタム効果。
/// @author  Hasegawa Jin
/// @date    2026-08-14
///
/// @note 効果 1 つ = 設定の項目一覧のうち「その効果の値」と印を付けた項目の集まり。上書き側にメンバー・既定値・キー名・範囲・Apply・Reflect を書かない (VolumeEffectParams.hpp)。
/// @note オーバーライド自体は enabled を持たない (リストに載っていること自体が使用の意思表示で、一時的に外すときは基底の
///       active を落とす。両方あると「enabled=false の Bloom」という効かないのに存在する状態ができる)。
/// @note 効果を足す手順: 設定構造体の項目一覧の項目へ EnablesEffect / InEffect で効果名を付け、VolumeOverrides.cpp の効果の表へ 1 行足す。
///       Add Override メニューと .fzdata の読み書きは自動で追随する。
#pragma once
#include <Engine/Asset/RenderSettings/VolumeEffectParams.hpp>
#include <Engine/Asset/RenderSettings/VolumeOverride.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <vector>

namespace fbzz::asset {

/// @brief 設定の項目一覧から動く効果の登録情報。1 効果 1 行で、VolumeOverrides.cpp の表に並べる。
struct VolumeEffectInfo {
    const char* typeName;             ///< 保存キーと項目一覧の効果名。.fzdata の overrides 配列要素の "type" に入る。
    const char* displayName;          ///< Inspector のカード見出しと Add Override メニューの表示名。
    VolumeOverrideCategory category;  ///< Add Override メニューの分類。
};

/// @brief 設定の項目一覧から動く効果 1 つ分の上書き。
/// @note パラメーターの一覧は VolumeParamsOf(typeName) が返す。このクラスは、その一覧に対する値 (既定値で始まる) を持つだけ。
class SettingsEffectOverride final : public VolumeOverride {
public:
    /// @param[in] info 効果の登録情報。呼び出し側が、プログラムの終わりまで有効な表に置くこと。
    explicit SettingsEffectOverride(const VolumeEffectInfo& info);

    const char* GetTypeName() const override { return m_info->typeName; }
    const char* GetDisplayName() const override { return m_info->displayName; }
    VolumeOverrideCategory GetCategory() const override { return m_info->category; }
    void Apply(renderer::VolumeSettings& target, float weight) const override;
    void Reflect(scene::IReflector& r) override;

private:
    const VolumeEffectInfo* m_info = nullptr;       ///< 効果の登録情報。
    const std::vector<VolumeParam>* m_params = nullptr; ///< この効果のパラメーターの一覧 (VolumeParamsOf の結果)。
    std::vector<VolumeParamValue> m_values;         ///< パラメーターごとの現在値。m_params と同じ並び。
};

/// @name カスタム
/// @{

/// @brief 自作 HLSL をフルスクリーンパスとして差し込む。別々のシェーダーを重ねられるよう、これだけは
///        1 プロファイルに複数入れられる。
/// @note 値は設定の節の項目ではなく CustomPostProcessSettings の配列の要素 1 つなので、項目一覧には載せず、ここで手で宣言する。
class CustomEffectOverride final : public VolumeOverride {
public:
    static constexpr const char* TYPE_NAME = "CustomEffect"; ///< 保存キー。.fzdata の overrides 配列要素の "type" に入る。

    const char* GetTypeName() const override { return TYPE_NAME; }
    const char* GetDisplayName() const override { return "Custom Effect"; }
    VolumeOverrideCategory GetCategory() const override { return VolumeOverrideCategory::Custom; }
    void Apply(renderer::VolumeSettings& target, float weight) const override;
    void Reflect(scene::IReflector& r) override;
    [[nodiscard]] bool AllowsMultiple() const override { return true; }

    renderer::CustomPostProcessSettings effect; ///< 任意の後処理シェーダーの実行条件と入力パラメーター。
};
/// @}

} // namespace fbzz::asset
