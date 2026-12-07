/// @file    Canvas.cs
/// @brief   Canvas の型付き Component facade と深度モード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

public enum CanvasDepthMode { SceneDepth = 0, AlwaysOnTop = 1 }

public sealed class Canvas : NativeComponent
{
    internal Canvas(GameObject owner, ulong lifetimeToken = 0) : base(owner, 14, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public Vector2 GetCanvasMousePosition() => WidgetUI().GetCanvasMousePosition();
    public void SetCanvasSortOrder(int order) => WidgetUI().SetCanvasSortOrder(order);
    public bool TryGetCanvasSize(out Vector2 size) => WidgetUI().TryGetCanvasSize(out size);
    [ApiContract(Call = "read")]
    public CanvasDepthMode GetDepthMode() => WidgetUI().GetCanvasDepthMode();
    public void SetDepthMode(CanvasDepthMode mode) => WidgetUI().SetCanvasDepthMode(mode);
    [ApiContract(Call = "read", Units = "m")]
    public float GetSurfaceOffset() => WidgetUI().GetCanvasSurfaceOffset();
    [ApiContract(ParameterUnits = new[] { "metres=m" }, Summary = "Metres toward the canvas front (-local Z), -1..1.")]
    public void SetSurfaceOffset(float metres) => WidgetUI().SetCanvasSurfaceOffset(metres);
}
