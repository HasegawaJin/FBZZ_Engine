/// @file    UICanvasGroup.hpp
/// @brief   UI の一群をまとめて薄くする・触れなくするコンポーネント
/// @author  Hasegawa Jin
/// @date    2026-08-27
///
/// @note 要素ごとの色ではなく群で持つのは、画面の出し入れが「メニュー全体を 0.2 秒で
/// @note フェードする」という単位で起きるため。要素の色でやるとスクリプトが UI の構成を
/// @note 知る必要が出る。透明度を階層の属性にすれば構成は関係なくなる。
/// @note alpha と interactable を分けるのは、完全に透明でも押せると隠したメニューがクリックを
/// @note 吸うため。「薄く見せたまま操作だけ止める」も要り、見た目と入力は別の軸で持つ。
#pragma once

#include <Engine/Reflection/Reflection.hpp>

namespace fbzz::scene {

/// @brief UI の一群をまとめて薄くする・触れなくするコンポーネント。
struct UICanvasGroup {
    bool  enabled = true; ///< 子孫へのキャンバスグループの色と操作設定を適用するかどうか。
    /// @note この GameObject 以下の UIImage / UIText の不透明度へ掛かる係数 [0,1]。
    /// @note 入れ子になった場合は掛け合わさる。
    float alpha = 1.0f; ///< このグループの子孫の表示に掛ける不透明度倍率。
    /// @note false の間、配下の UIButton / UISlider などが一切入力を受け取らない。
    /// @note 見た目は変わらない。
    bool  interactable = true; ///< このグループの子孫の操作を許可するかどうか。
    /// @note false の間、配下はポインターを「素通し」する。
    /// @note interactable = false は入力を止めるが、最前面にいる限り背後にも渡らない
    /// @note (吸って捨てる)。背後を触らせたい全画面の暗幕やフェード板ではこちらを false にする。
    bool  blocksRaycasts = true; ///< このグループの子孫がポインターのヒット判定を受けられるかどうか。
    /// @note true にすると、上位の UICanvasGroup の alpha / interactable を無視して
    /// @note この群の値から始め直す。
    /// @note フェードアウト中の画面の上に、確認ダイアログのように常に見えていてほしい層を
    /// @note 重ねる場面があるため。
    bool  ignoreParentGroups = false; ///< このグループで先祖から受け継いだグループ設定を遮断するかどうか。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "UI Canvas Group"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.FloatRange("alpha", alpha, 0.0f, 1.0f);
        r.Field("interactable", interactable);
        r.Tooltip("When false, the UI beneath no longer receives input (the appearance does not change)");
        r.Field("blocksRaycasts", blocksRaycasts);
        r.Tooltip("When false, the UI beneath lets the pointer pass through."
                  "Turn this off for dim overlays and fade panels that should let the user touch what is behind");
        r.Field("ignoreParentGroups", ignoreParentGroups);
        r.Tooltip("Does not inherit the settings of the upper Canvas Group and starts from this group's values");
    }
};

}
