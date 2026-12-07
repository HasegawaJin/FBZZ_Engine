/// @file    VirtualCamera.cs
/// @brief   VirtualCamera の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

public sealed class VirtualCamera : NativeComponent
{
    internal VirtualCamera(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.VIRTUAL_CAMERA, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(VirtualCameraSelector.GET_ENABLED).Flag; set => Invoke(VirtualCameraSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsActive => Invoke(VirtualCameraSelector.GET_IS_ACTIVE).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int Priority { get => Invoke(VirtualCameraSelector.GET_PRIORITY).Int32; set => Invoke(VirtualCameraSelector.SET_PRIORITY, value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "degree", Summary = "Vertical field of view, clamped to 1 through 179 degrees.")]
    public float FieldOfView { get => Invoke(VirtualCameraSelector.GET_FIELD_OF_VIEW).Scalar; set => Invoke(VirtualCameraSelector.SET_FIELD_OF_VIEW, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "s")]
    public float BlendInTime { get => Invoke(VirtualCameraSelector.GET_BLEND_IN_TIME).Scalar; set => Invoke(VirtualCameraSelector.SET_BLEND_IN_TIME, values: [value]); }
}
