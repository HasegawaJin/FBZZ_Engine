/// @file    UIImage.cs
/// @brief   UIImage の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @brief 画像表示の型付き facade。
public sealed class UIImage : NativeComponent
{
    internal UIImage(GameObject owner, ulong lifetimeToken = 0) : base(owner, 12, lifetimeToken) { }
    /// @brief 画像が有効か。
    [ApiContract(Call = "read")]
    public bool IsImageEnabled() => WidgetUI().IsImageEnabled();
    /// @brief 塗り潰し量 (0 〜 1)。UIImage が無ければ 0。
    [ApiContract(Call = "read")]
    public float GetImageFillAmount() => WidgetUI().GetImageFillAmount();
    /// @brief 画像の色 (RGBA)。UIImage が無ければ白。
    [ApiContract(Call = "read")]
    public Vector4 GetImageColor() => WidgetUI().GetImageColor();
    /// @brief 画像の色を設定する。
    /// @param color RGBA。
    public void SetImageColor(Vector4 color) => WidgetUI().SetImageColor(color);
    /// @brief スプライトシートの矩形を、テクスチャの大きさで正規化して UV に設定する。
    /// @param x 矩形の左端 [pixel]。
    /// @param y 矩形の上端 [pixel]。
    /// @param width 矩形の幅 [pixel]。
    /// @param height 矩形の高さ [pixel]。
    /// @param textureWidth テクスチャの幅 [pixel]。
    /// @param textureHeight テクスチャの高さ [pixel]。
    public void SetImageSpriteRect(float x, float y, float width, float height, float textureWidth, float textureHeight) => WidgetUI().SetImageSpriteRect(x, y, width, height, textureWidth, textureHeight);
    /// @brief 画像を差し替える。
    /// @param path 画像のパス、または Sprite サブアセットの参照 (例 "Assets/UI/Atlas.png::sprite::&lt;id&gt;")。サブアセットなら切り出し矩形などは .meta から解決される。
    public void SetImageTexture(string path) => WidgetUI().SetImageTexture(path);
    /// @brief 塗り潰し量を設定する。体力ゲージなどに使う。
    /// @param amount 塗り潰し量。0 〜 1 に丸められる。
    public void SetImageFillAmount(float amount) => WidgetUI().SetImageFillAmount(amount);
    /// @brief 画像の有効・無効を切り替える。
    /// @param enabled true で有効。
    public void SetImageEnabled(bool enabled) => WidgetUI().SetImageEnabled(enabled);
}
