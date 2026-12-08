/// @file    Camera.cs
/// @brief   Camera の型付き Component facade とクリアモード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @brief Camera が毎フレームの描画前に画面をどう初期化するか。SOLID_COLOR は背景色で塗りつぶし、DEPTH_ONLY は色を残して深度だけを消す。
/// @note 値は C++ 側の renderer::CameraClearMode と対応し、SetClearMode は 0 と 1 以外を拒否する。
public enum CameraClearMode { SOLID_COLOR = 0, DEPTH_ONLY = 1 }

/// @brief 視点・投影・クリア設定を持つ Camera の型付き facade。投影系の変換は無効なカメラ (無効化・非アクティブ・不正なレンズ設定) では 0 を返す。
public sealed class Camera : NativeComponent
{
    internal Camera(GameObject owner, ulong lifetimeToken = 0) : base(owner, 8, lifetimeToken) { }
    /// @brief このカメラをシーンの主カメラにする。シーン内の他のカメラの主カメラ指定は外れる。
    public void SetAsMain() => Invoke(CameraSelector.SET_AS_MAIN);
    /// @brief 垂直方向の視野角を設定する。
    /// @param fovY 垂直視野角 [度]。0 より大きく 180 未満。範囲外は拒否される。
    [ApiContract(ParameterUnits = new[] { "fovY=deg" })]
    public void SetFOV(float fovY) => Invoke(CameraSelector.SET_FOV, values: [fovY]);
    /// @brief 投影の縦横比 (幅 / 高さ) を設定する。
    /// @param aspectRatio 縦横比。0 より大きい値。それ以外は拒否される。
    public void SetAspectRatio(float aspectRatio) => Invoke(CameraSelector.SET_ASPECT_RATIO, values: [aspectRatio]);
    /// @brief 透視投影のニアクリップ面とファークリップ面の距離を設定する。
    /// @param nearZ ニアクリップ面までの距離 [m]。0 より大きい有限値。
    /// @param farZ ファークリップ面までの距離 [m]。nearZ より大きい有限値で、不正な組み合わせは拒否される。
    [ApiContract(ParameterUnits = new[] { "nearZ=m", "farZ=m" }, Summary = "Sets the perspective near and far clipping planes.", Failure = "requires_finite_positive_near_and_far_greater_than_near; invalid_scope_or_component_throws")]
    public void SetNearFar(float nearZ, float farZ) => Invoke(CameraSelector.SET_NEAR_FAR, values: [nearZ, farZ]);
    /// @brief このカメラが描画する Layer の集合を設定する。
    /// @param mask Layer のビットマスク。ビットが立った Layer のオブジェクトだけが描かれる。既定は全 Layer。
    public void SetCullingMask(uint mask) => Invoke(CameraSelector.SET_CULLING_MASK, (long)mask);
    /// @brief 背景の塗りつぶし色を設定する。クリアモードが SOLID_COLOR のときに使われる。
    /// @param color RGBA の色 (X=R, Y=G, Z=B, W=A)。
    public void SetBackgroundColor(Vector4 color) => Invoke(CameraSelector.SET_BACKGROUND_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    /// @brief 描画前の画面の初期化方法を設定する。
    /// @param mode 初期化方法。CameraClearMode の定義外の値は拒否される。
    public void SetClearMode(CameraClearMode mode) => Invoke(CameraSelector.SET_CLEAR_MODE, (long)mode);
    /// @brief ワールド座標をスクリーン座標へ変換する。
    /// @param worldPosition 変換するワールド座標 [m]。
    /// @return X, Y は左上原点のピクセル、Z は DirectX の深度 (0 から 1)。カメラが無効、または投影できない点では 0 を返す。
    [ApiContract(Units = "xy_px_z_DirectX_depth", ParameterUnits = new[] { "worldPosition=m" }, Coordinate = "top_left_screen_pixels", ParameterCoordinates = new[] { "worldPosition=world" }, Call = "read")]
    public Vector3 WorldToScreenPoint(Vector3 worldPosition) => Invoke(CameraSelector.WORLD_TO_SCREEN_POINT, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]).Vector3;
    /// @brief スクリーン座標 (ピクセルと DirectX 深度) をワールド座標へ変換する。
    /// @param screenPosition X, Y は左上原点のピクセル、Z は DirectX の深度 (0 から 1。範囲外は丸められる)。
    /// @return ワールド座標 [m]。カメラが無効、または変換できない入力では 0 を返す。
    [ApiContract(Units = "m", Coordinate = "world", ParameterCoordinates = new[] { "screenPosition=top_left_screen_pixels_with_DirectX_depth" }, ParameterUnits = new[] { "screenPosition=xy_px_z_DirectX_depth" }, Call = "read")]
    public Vector3 ScreenToWorldPoint(Vector3 screenPosition) => Invoke(CameraSelector.SCREEN_TO_WORLD_POINT, values: [screenPosition.X, screenPosition.Y, screenPosition.Z]).Vector3;
    /// @brief 垂直視野角 [度] を返す。
    [ApiContract(Units = "deg", Coordinate = "not_applicable", Call = "read")]
    public float GetFOV() => Invoke(CameraSelector.GET_FOV).Scalar;
    /// @brief ニアクリップ面までの距離 [m] を返す。
    [ApiContract(Units = "m", Coordinate = "not_applicable", Call = "read")]
    public float GetNearZ() => Invoke(CameraSelector.GET_NEAR_Z).Scalar;
    /// @brief ファークリップ面までの距離 [m] を返す。
    [ApiContract(Units = "m", Coordinate = "not_applicable", Call = "read")]
    public float GetFarZ() => Invoke(CameraSelector.GET_FAR_Z).Scalar;
    /// @brief 投影の縦横比 (幅 / 高さ) を返す。
    [ApiContract(Call = "read")]
    public float GetAspectRatio() => Invoke(CameraSelector.GET_ASPECT_RATIO).Scalar;
    /// @brief このカメラが描画する Layer のビットマスクを返す。
    public uint GetCullingMask() => checked((uint)Invoke(CameraSelector.GET_CULLING_MASK).Integer);
    /// @brief 背景の塗りつぶし色を RGBA で返す。
    [ApiContract(Call = "read")]
    public Vector4 GetBackgroundColor() => Invoke(CameraSelector.GET_BACKGROUND_COLOR).Vector4;
    /// @brief 描画前の画面の初期化方法を返す。
    public CameraClearMode GetClearMode() => (CameraClearMode)Invoke(CameraSelector.GET_CLEAR_MODE).Int32;
    /// @brief このカメラが主カメラなら true。
    [ApiContract(Call = "read")]
    public bool IsMain() => Invoke(CameraSelector.IS_MAIN).Flag;
    /// @brief ワールド座標がこのカメラの視錐台 (ビューポート 0 から 1、深度 0 から 1) に入っているか。
    /// @param worldPosition 判定するワールド座標 [m]。
    /// @return 入っていれば true。カメラが無効、またはカメラの背後の点では false。
    [ApiContract(Call = "read")]
    public bool IsVisible(Vector3 worldPosition) => Invoke(CameraSelector.IS_VISIBLE, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]).Flag;
    /// @brief スクリーン上の点を通るワールド空間のレイを作る。
    /// @param x 左上原点のピクセル X。
    /// @param y 左上原点のピクセル Y。
    /// @return ニア面上の点を原点とし、ファー面へ向かう単位方向を持つレイ。カメラが無効なら原点・方向とも 0。
    public Ray ScreenPointToRay(float x, float y) => Ray.From(Invoke(CameraSelector.SCREEN_POINT_TO_RAY, values: [x, y]));
    /// @brief ワールド座標をビューポート座標へ変換する。
    /// @param worldPosition 変換するワールド座標 [m]。
    /// @param viewport X, Y は左上原点の 0 から 1 の割合、Z は DirectX の深度。失敗時は 0。
    /// @return 変換できれば true。カメラが無効、またはカメラの背後の点では false。
    [ApiContract(ParameterUnits = new[] { "worldPosition=m", "viewport=xy_ratio_z_DirectX_depth" }, ParameterCoordinates = new[] { "worldPosition=world", "viewport=top_left_viewport_uv_and_DirectX_depth" }, Summary = "Converts world position to viewport coordinates.", Returns = "False when the native conversion cannot produce a point; the output is set to zero.", Failure = "false_sets_viewport_to_zero; invalid_scope_lifetime_component_or_nonfinite_argument_throws", Call = "read")]
    public bool TryWorldToViewportPoint(Vector3 worldPosition, out Vector3 viewport)
    {
        NativeServiceResult result = Invoke(CameraSelector.TRY_WORLD_TO_VIEWPORT_POINT, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
        if (!result.Flag) { viewport = default; return false; }
        viewport = result.Vector3; return true;
    }
    /// @brief ビューポート座標を、カメラ前方の距離 [m] を指定してワールド座標へ変換する。
    /// @param uv 左上原点の 0 から 1 の割合。
    /// @param depth カメラの前方向に沿った距離 [m]。0 以下は失敗。DirectX の深度ではない。
    /// @param worldPosition ワールド座標 [m]。失敗時は 0。
    /// @return 変換できれば true。
    [ApiContract(ParameterUnits = new[] { "uv=ratio", "depth=m", "worldPosition=m" }, ParameterCoordinates = new[] { "uv=top_left_viewport_uv", "worldPosition=world" }, Summary = "Unprojects viewport UV at a forward distance in metres, not DirectX depth.", Returns = "False when the native conversion cannot produce a point; the output is set to zero.", Failure = "false_sets_worldPosition_to_zero; invalid_scope_lifetime_component_or_nonfinite_argument_throws", Call = "read")]
    public bool TryViewportToWorldPoint(Vector2 uv, float depth, out Vector3 worldPosition)
    {
        NativeServiceResult result = Invoke(CameraSelector.TRY_VIEWPORT_TO_WORLD_POINT, values: [uv.X, uv.Y, depth]);
        if (!result.Flag) { worldPosition = default; return false; }
        worldPosition = result.Vector3; return true;
    }
}
