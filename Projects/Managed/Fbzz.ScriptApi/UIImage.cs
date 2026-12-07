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

public sealed class UIImage : NativeComponent
{
    internal UIImage(GameObject owner, ulong lifetimeToken = 0) : base(owner, 12, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool IsImageEnabled() => WidgetUI().IsImageEnabled();
    [ApiContract(Call = "read")]
    public float GetImageFillAmount() => WidgetUI().GetImageFillAmount();
    [ApiContract(Call = "read")]
    public Vector4 GetImageColor() => WidgetUI().GetImageColor();
    public void SetImageColor(Vector4 color) => WidgetUI().SetImageColor(color);
    public void SetImageSpriteRect(float x, float y, float width, float height, float textureWidth, float textureHeight) => WidgetUI().SetImageSpriteRect(x, y, width, height, textureWidth, textureHeight);
    public void SetImageTexture(string path) => WidgetUI().SetImageTexture(path);
    public void SetImageFillAmount(float amount) => WidgetUI().SetImageFillAmount(amount);
    public void SetImageEnabled(bool enabled) => WidgetUI().SetImageEnabled(enabled);
}
