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

/// @brief 流れの種類。UNIFORM は一様流、SINK は中心へ向かう吸い込み、SOURCE は中心から遠ざかる湧き出し、VORTEX は Direction を軸とした周回流、CURL はカールノイズによる発散ゼロの乱流、BAKED は焼いた速度場のサンプル。値 5 は廃止した型の欠番。
public enum FlowFieldType { UNIFORM = 0, SINK = 1, SOURCE = 2, VORTEX = 3, CURL = 4, BAKED = 6 }

/// @brief パーティクルなどに力を与える流れの場 FlowField の型付き facade。複数の流れを持つ場合は先頭の流れだけを操作する。
public sealed class FlowField : NativeComponent
{
    internal FlowField(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.FLOW_FIELD, lifetimeToken) { }
    /// @brief 先頭の流れが作用するか。
    /// @note 先頭の流れを操作する。空のリストは診断し暗黙に追加しない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(FlowFieldSelector.GET_ENABLED).Flag; set => Invoke(FlowFieldSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 先頭の流れの種類。読み取りはすべての種類、書き込みは UNIFORM から CURL まで。BAKED は設定できない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Summary = "Reads all native field types; assignment accepts Uniform through Curl. Baked and legacy Drag are authored-only.")]
    public FlowFieldType Type
    {
        get => RuntimeComponentValue.ReadEnum<FlowFieldType>(Invoke(FlowFieldSelector.GET_TYPE));
        set { int type = RuntimeComponentValue.EnumValue(value); if (type > 4) throw new ArgumentOutOfRangeException(nameof(value)); Invoke(FlowFieldSelector.SET_TYPE, type); }
    }
    /// @brief 流速の大きさ [m/s]。BAKED のときだけ無次元の倍率。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m/s_or_baked_dimensionless_scale")]
    public float Speed { get => Invoke(FlowFieldSelector.GET_SPEED).Scalar; set => Invoke(FlowFieldSelector.SET_SPEED, values: [value]); }
    /// @brief 影響半径 [m]。0 以下ならシーン全体へ減衰なしに作用する。変更は SetRadius で行う。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float Radius => Invoke(FlowFieldSelector.GET_RADIUS).Scalar;
    /// @brief 影響半径と距離減衰の指数を設定する。
    /// @param radius 影響半径 [m]。0 以下で距離減衰なしにシーン全体へ作用する。
    /// @param falloffPower 距離減衰の指数 (無次元)。influence = (1 - dist/radius)^falloffPower で、0.01 未満は 0.01 に丸められる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "radius=m", "falloffPower=dimensionless" }, Summary = "Nonpositive radius removes distance attenuation; falloff clamps to at least 0.01.")]
    public void SetRadius(float radius, float falloffPower = 2) => Invoke(FlowFieldSelector.SET_RADIUS, values: [radius, falloffPower]);
    /// @brief 流れの向き (VORTEX では回転軸)。コンポーネントのローカル方向。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Coordinate = "component_local_direction")]
    public Vector3 Direction { get => Invoke(FlowFieldSelector.GET_DIRECTION).Vector3; set => Invoke(FlowFieldSelector.SET_DIRECTION, values: [value.X, value.Y, value.Z]); }
    /// @brief CURL 用のノイズの空間周波数 [1/m] を X、スクロール速度を Y に入れて返す。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Summary = "Returns native noise frequency and scroll speed.")]
    public Vector2 GetTurbulence() => Invoke(FlowFieldSelector.GET_TURBULENCE).Vector2;
    /// @brief CURL 用のノイズの周波数とスクロール速度を設定する。
    /// @param frequency ノイズ格子の空間周波数 [1/m]。
    /// @param speed ノイズのスクロール速度 [スクロール量/s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "frequency=1/m", "speed=noise_scroll/s" })]
    public void SetTurbulence(float frequency, float speed) => Invoke(FlowFieldSelector.SET_TURBULENCE, values: [frequency, speed]);
    /// @brief 作用するチャンネルのビットマスク。読み取りは先頭の流れの値で、書き込みはすべての流れへ同じマスクを設定する。ParticleEmitter 側のマスクと 1 ビットでも重なる対象にだけ作用する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Summary = "Reads first-force channels; writes the full uint32 mask to every force as native FlowField does.")]
    public uint Channels { get => checked((uint)Invoke(FlowFieldSelector.GET_CHANNELS).Integer); set => Invoke(FlowFieldSelector.SET_CHANNELS, value); }
    /// @brief この FlowField が持つ流れの数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int ForceCount => Invoke(FlowFieldSelector.GET_FORCE_COUNT).Int32;
}
