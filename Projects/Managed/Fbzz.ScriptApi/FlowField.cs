/// @file    FlowField.cs
/// @brief   FlowField の型付き Component facade と種別。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

public enum FlowFieldType { UNIFORM = 0, SINK = 1, SOURCE = 2, VORTEX = 3, CURL = 4, LEGACY_DRAG = 5, BAKED = 6 }

public sealed class FlowField : NativeComponent
{
    internal FlowField(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.FLOW_FIELD, lifetimeToken) { }
    /// @note 先頭の流れを操作する。空のリストは診断し暗黙に追加しない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(FlowFieldSelector.GET_ENABLED).Flag; set => Invoke(FlowFieldSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Summary = "Reads all native field types; assignment accepts Uniform through Curl. Baked and legacy Drag are authored-only.")]
    public FlowFieldType Type
    {
        get => RuntimeComponentValue.ReadEnum<FlowFieldType>(Invoke(FlowFieldSelector.GET_TYPE));
        set { int type = RuntimeComponentValue.EnumValue(value); if (type > 4) throw new ArgumentOutOfRangeException(nameof(value)); Invoke(FlowFieldSelector.SET_TYPE, type); }
    }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m/s_or_baked_dimensionless_scale")]
    public float Speed { get => Invoke(FlowFieldSelector.GET_SPEED).Scalar; set => Invoke(FlowFieldSelector.SET_SPEED, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float Radius => Invoke(FlowFieldSelector.GET_RADIUS).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "radius=m", "falloffPower=dimensionless" }, Summary = "Nonpositive radius removes distance attenuation; falloff clamps to at least 0.01.")]
    public void SetRadius(float radius, float falloffPower = 2) => Invoke(FlowFieldSelector.SET_RADIUS, values: [radius, falloffPower]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Coordinate = "component_local_direction")]
    public Vector3 Direction { get => Invoke(FlowFieldSelector.GET_DIRECTION).Vector3; set => Invoke(FlowFieldSelector.SET_DIRECTION, values: [value.X, value.Y, value.Z]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Summary = "Returns native noise frequency and scroll speed.")]
    public Vector2 GetTurbulence() => Invoke(FlowFieldSelector.GET_TURBULENCE).Vector2;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "frequency=1/m", "speed=noise_scroll/s" })]
    public void SetTurbulence(float frequency, float speed) => Invoke(FlowFieldSelector.SET_TURBULENCE, values: [frequency, speed]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Summary = "Reads first-force channels; writes the full uint32 mask to every force as native FlowField does.")]
    public uint Channels { get => checked((uint)Invoke(FlowFieldSelector.GET_CHANNELS).Integer); set => Invoke(FlowFieldSelector.SET_CHANNELS, value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int ForceCount => Invoke(FlowFieldSelector.GET_FORCE_COUNT).Int32;
}
