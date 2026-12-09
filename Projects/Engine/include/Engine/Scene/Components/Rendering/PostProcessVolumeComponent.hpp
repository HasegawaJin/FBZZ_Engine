/// @file    PostProcessVolumeComponent.hpp
/// @brief   ポストプロセス / 高度グラフィクス設定を、シーン内で領域・優先度つきに適用するボリューム。
/// @author  Hasegawa Jin
/// @date    2026-06-23
///
/// @note ルック設定は「その場所でどう見えるか」なので、屋外・洞窟・カットシーンのように場所ごとに
/// @note 切り替えられる必要がある。GameObject にプロファイルを
/// @note アサインする形にし、シーンを見れば効き方が分かるようにする。
///
/// @note 適用の仕組み (RenderSystem が毎フレーム合成する):
/// @note ベース = VolumeSettings の既定値 (+ スクリプトのランタイム上書き)
/// @note 有効なボリュームを priority 昇順に、重み付きで順次ブレンドする
/// @note 重み = blendWeight × (isGlobal ? 1 : 距離ウェイト)
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <Engine/Asset/RenderSettings/PostProcessProfile.hpp>

namespace fbzz::scene {

/// @brief ポストプロセス / 高度グラフィクス設定を、シーン内で領域・優先度つきに適用するボリューム。
struct PostProcessVolumeComponent {
    bool enabled = true; ///< このボリュームをビューのポストプロセス合成に含める。

    /// @note 適用するプロファイル (.fzdata)。未アサインのボリュームは何もしない。
    /// @note インライン設定を持たせないのは、複数のボリューム / シーンで同じルックを使うと
    /// @note フィールドが複製され調整が全箇所に及ぶため。プロファイル参照に一本化し、
    /// @note 「今どちらが効いているか」を確かめるコストを無くす。
    asset::Asset<asset::PostProcessProfile> profile; ///< 合成するプロファイルへの参照。未設定や解決失敗時は適用しない。

    bool isGlobal = true; ///< true: 距離に関係なく常時適用 / false: influenceRadius の球内でのみ適用

    /// @note 合成順序。小さいものから順にブレンドするため、大きいほど後勝ちで強く出る。
    /// @note 「屋外(全体) → 洞窟(局所) → ボス演出(最優先)」のような重ね方を決定的にするため。
    /// @note 順序が View の走査順に依存すると、GameObject を作り直しただけで見た目が変わる。
    int priority = 0; ///< ボリュームの合成順。大きい値ほど後で適用する。

    float blendWeight = 1.0f; ///< このボリューム自体の効き具合 (0=無効, 1=完全適用)

    float influenceRadius = 10.0f; ///< isGlobal=false 時の球影響半径 [m]

    /// @note 境界の内側でこの距離だけかけて 0 へフェードする [m]
    /// @note 半径の内外で 0/1 に切り替わると、境界をまたいだ瞬間にルックが飛んで見える。
    float blendDistance = 2.0f; ///< 球の境界から内側へ影響が強くなる距離（ワールド m）。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "PostProcessVolume"; }

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        // DataAssetRef の Field オーバーロードにより、Inspector には
        // .fzdata のドラッグ&ドロップスロットが出る。
        // シリアライズ時は path 文字列として保存され、GuidRefCodec が guid: へ変換する。
        r.BeginField("profile", "Profile");
        r.Field("profile", profile.ref);
        r.EndField();
        r.Field("isGlobal",        isGlobal);
        r.Field("priority",        priority);
        r.FloatRange("blendWeight", blendWeight, 0.0f, 1.0f);
        r.Field("influenceRadius", influenceRadius);
        r.Field("blendDistance",   blendDistance);
    }

    /// @note 適用するプロファイル。未アサイン / パス切れなら nullptr。
    /// @note 既定値へフォールバックしないのは、参照が切れたボリュームが「既定のルック」を
    /// @note 主張すると priority 次第で他のボリュームを打ち消すため。壊れている箇所は
    /// @note 画面ではなく Inspector の警告に留める。
    [[nodiscard]] const asset::PostProcessProfile* Resolve() const
    {
        return profile.Get();
    }
};

}
