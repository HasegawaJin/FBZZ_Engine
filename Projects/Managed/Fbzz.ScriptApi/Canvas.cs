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

/// @brief ワールド空間の Canvas をシーンの深度に対してどう描くか。SceneDepth は不透明なシーンメッシュに遮蔽され、UI 自身は深度を書かない。AlwaysOnTop は 3D 空間の位置と大きさを保ったままメッシュの手前へ描く。
public enum CanvasDepthMode { SceneDepth = 0, AlwaysOnTop = 1 }

/// @brief UI の描画面になる Canvas の型付き facade。
public sealed class Canvas : NativeComponent
{
    internal Canvas(GameObject owner, ulong lifetimeToken = 0) : base(owner, 14, lifetimeToken) { }
    /// @brief キャンバス座標系でのポインター位置を返す。自分が Canvas ならその値、そうでなければシーン最初の Canvas の値。Canvas が無ければ 0。
    [ApiContract(Call = "read")]
    public Vector2 GetCanvasMousePosition() => WidgetUI().GetCanvasMousePosition();
    /// @brief 複数の Canvas の描画順を決める優先順位を設定する。
    /// @param order 優先順位。値が大きいほど後 (手前) に描かれる。
    public void SetCanvasSortOrder(int order) => WidgetUI().SetCanvasSortOrder(order);
    /// @brief Canvas の矩形の大きさを取得する。
    /// @param size キャンバス座標系での幅と高さ。失敗時は変更されない。
    /// @return 取得できれば true。Canvas が無い、またはビューポートの大きさが 0 のときは false。
    public bool TryGetCanvasSize(out Vector2 size) => WidgetUI().TryGetCanvasSize(out size);
    /// @brief ワールド空間の Canvas の深度の扱いを返す。
    [ApiContract(Call = "read")]
    public CanvasDepthMode GetDepthMode() => WidgetUI().GetCanvasDepthMode();
    /// @brief ワールド空間の Canvas の深度の扱いを設定する。
    /// @param mode 深度の扱い。
    public void SetDepthMode(CanvasDepthMode mode) => WidgetUI().SetCanvasDepthMode(mode);
    /// @brief Canvas の面をローカルの -Z 方向 (表示面の手前) へずらす距離 [m] を返す。
    [ApiContract(Call = "read", Units = "m")]
    public float GetSurfaceOffset() => WidgetUI().GetCanvasSurfaceOffset();
    /// @brief Canvas の面をローカルの -Z 方向 (表示面の手前) へずらす距離を設定する。
    /// @param metres ずらす距離 [m]。-1 から 1 の範囲。
    [ApiContract(ParameterUnits = new[] { "metres=m" }, Summary = "Metres toward the canvas front (-local Z), -1..1.")]
    public void SetSurfaceOffset(float metres) => WidgetUI().SetCanvasSurfaceOffset(metres);
}
