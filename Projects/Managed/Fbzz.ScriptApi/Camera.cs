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

public enum CameraClearMode { SOLID_COLOR = 0, DEPTH_ONLY = 1 }

public sealed class Camera : NativeComponent
{
    internal Camera(GameObject owner, ulong lifetimeToken = 0) : base(owner, 8, lifetimeToken) { }
    public void SetAsMain() => Invoke(CameraSelector.SET_AS_MAIN);
    [ApiContract(ParameterUnits = new[] { "fovY=deg" })]
    public void SetFOV(float fovY) => Invoke(CameraSelector.SET_FOV, values: [fovY]);
    public void SetAspectRatio(float aspectRatio) => Invoke(CameraSelector.SET_ASPECT_RATIO, values: [aspectRatio]);
    [ApiContract(ParameterUnits = new[] { "nearZ=m", "farZ=m" }, Summary = "Sets the perspective near and far clipping planes.", Failure = "requires_finite_positive_near_and_far_greater_than_near; invalid_scope_or_component_throws")]
    public void SetNearFar(float nearZ, float farZ) => Invoke(CameraSelector.SET_NEAR_FAR, values: [nearZ, farZ]);
    public void SetCullingMask(uint mask) => Invoke(CameraSelector.SET_CULLING_MASK, (long)mask);
    public void SetBackgroundColor(Vector4 color) => Invoke(CameraSelector.SET_BACKGROUND_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    public void SetClearMode(CameraClearMode mode) => Invoke(CameraSelector.SET_CLEAR_MODE, (long)mode);
    [ApiContract(Units = "xy_px_z_DirectX_depth", ParameterUnits = new[] { "worldPosition=m" }, Coordinate = "top_left_screen_pixels", ParameterCoordinates = new[] { "worldPosition=world" }, Call = "read")]
    public Vector3 WorldToScreenPoint(Vector3 worldPosition) => Invoke(CameraSelector.WORLD_TO_SCREEN_POINT, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]).Vector3;
    [ApiContract(Units = "m", Coordinate = "world", ParameterCoordinates = new[] { "screenPosition=top_left_screen_pixels_with_DirectX_depth" }, ParameterUnits = new[] { "screenPosition=xy_px_z_DirectX_depth" }, Call = "read")]
    public Vector3 ScreenToWorldPoint(Vector3 screenPosition) => Invoke(CameraSelector.SCREEN_TO_WORLD_POINT, values: [screenPosition.X, screenPosition.Y, screenPosition.Z]).Vector3;
    [ApiContract(Units = "deg", Coordinate = "not_applicable", Call = "read")]
    public float GetFOV() => Invoke(CameraSelector.GET_FOV).Scalar;
    [ApiContract(Units = "m", Coordinate = "not_applicable", Call = "read")]
    public float GetNearZ() => Invoke(CameraSelector.GET_NEAR_Z).Scalar;
    [ApiContract(Units = "m", Coordinate = "not_applicable", Call = "read")]
    public float GetFarZ() => Invoke(CameraSelector.GET_FAR_Z).Scalar;
    [ApiContract(Call = "read")]
    public float GetAspectRatio() => Invoke(CameraSelector.GET_ASPECT_RATIO).Scalar;
    public uint GetCullingMask() => checked((uint)Invoke(CameraSelector.GET_CULLING_MASK).Integer);
    [ApiContract(Call = "read")]
    public Vector4 GetBackgroundColor() => Invoke(CameraSelector.GET_BACKGROUND_COLOR).Vector4;
    public CameraClearMode GetClearMode() => (CameraClearMode)Invoke(CameraSelector.GET_CLEAR_MODE).Int32;
    [ApiContract(Call = "read")]
    public bool IsMain() => Invoke(CameraSelector.IS_MAIN).Flag;
    [ApiContract(Call = "read")]
    public bool IsVisible(Vector3 worldPosition) => Invoke(CameraSelector.IS_VISIBLE, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]).Flag;
    public Ray ScreenPointToRay(float x, float y) => Ray.From(Invoke(CameraSelector.SCREEN_POINT_TO_RAY, values: [x, y]));
    [ApiContract(ParameterUnits = new[] { "worldPosition=m", "viewport=xy_ratio_z_DirectX_depth" }, ParameterCoordinates = new[] { "worldPosition=world", "viewport=top_left_viewport_uv_and_DirectX_depth" }, Summary = "Converts world position to viewport coordinates.", Returns = "False when the native conversion cannot produce a point; the output is set to zero.", Failure = "false_sets_viewport_to_zero; invalid_scope_lifetime_component_or_nonfinite_argument_throws", Call = "read")]
    public bool TryWorldToViewportPoint(Vector3 worldPosition, out Vector3 viewport)
    {
        NativeServiceResult result = Invoke(CameraSelector.TRY_WORLD_TO_VIEWPORT_POINT, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
        if (!result.Flag) { viewport = default; return false; }
        viewport = result.Vector3; return true;
    }
    [ApiContract(ParameterUnits = new[] { "uv=ratio", "depth=m", "worldPosition=m" }, ParameterCoordinates = new[] { "uv=top_left_viewport_uv", "worldPosition=world" }, Summary = "Unprojects viewport UV at a forward distance in metres, not DirectX depth.", Returns = "False when the native conversion cannot produce a point; the output is set to zero.", Failure = "false_sets_worldPosition_to_zero; invalid_scope_lifetime_component_or_nonfinite_argument_throws", Call = "read")]
    public bool TryViewportToWorldPoint(Vector2 uv, float depth, out Vector3 worldPosition)
    {
        NativeServiceResult result = Invoke(CameraSelector.TRY_VIEWPORT_TO_WORLD_POINT, values: [uv.X, uv.Y, depth]);
        if (!result.Flag) { worldPosition = default; return false; }
        worldPosition = result.Vector3; return true;
    }
}
