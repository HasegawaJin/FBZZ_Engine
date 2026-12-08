/// @file    CanvasGroup.cs
/// @brief   CanvasGroup の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @brief 子孫の UI の不透明度・操作可否・ヒット判定をまとめて制御する CanvasGroup の型付き facade。
public sealed class CanvasGroup : NativeComponent
{
    internal CanvasGroup(GameObject owner, ulong lifetimeToken = 0) : base(owner, 24, lifetimeToken) { }
    /// @brief グループの子孫の表示に掛ける不透明度の倍率 (0 から 1) を返す。
    [ApiContract(Call = "read")]
    public float GetGroupAlpha() => WidgetUI().GetGroupAlpha();
    /// @brief グループの子孫の表示に掛ける不透明度の倍率を設定する。
    /// @param alpha 不透明度の倍率。0 から 1 に丸められる。
    public void SetGroupAlpha(float alpha) => WidgetUI().SetGroupAlpha(alpha);
    /// @brief グループの子孫の操作を許可するかを設定する。
    /// @param interactable false で操作を受け付けない。
    public void SetGroupInteractable(bool interactable) => WidgetUI().SetGroupInteractable(interactable);
    /// @brief グループの子孫がポインターのヒット判定を受けるかを設定する。
    /// @param blocks false で子孫はヒット判定を受けない。
    public void SetGroupBlocksRaycasts(bool blocks) => WidgetUI().SetGroupBlocksRaycasts(blocks);
}
