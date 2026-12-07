/// @file    WorldFamilies.cs
/// @brief   Terrain/Water/VFX/Sequence の実行時 facade と明示座標・callback 契約。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
using System.Globalization;
namespace Fbzz;

public readonly struct TerrainSurfaceSample
{
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
    public TerrainSurfaceSample(Vector3 position, Vector3 normal) { Position = position; Normal = normal; }
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m", Coordinate = "world")]
    public Vector3 Position { get; }
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "unit_vector", Coordinate = "world")]
    public Vector3 Normal { get; }
}

public sealed class Terrain : NativeComponent
{
    internal Terrain(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.TERRAIN, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(TerrainSelector.GET_ENABLED).Flag; set => Invoke(TerrainSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "vertices")]
    public int Columns => Invoke(TerrainSelector.GET_COLUMNS).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "vertices")]
    public int Rows => Invoke(TerrainSelector.GET_ROWS).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m", Coordinate = "terrain_local")]
    public float CellSize => Invoke(TerrainSelector.GET_CELL_SIZE).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m", Coordinate = "terrain_local")]
    public float MaxHeight => Invoke(TerrainSelector.GET_MAX_HEIGHT).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "terrain_local", ParameterUnits = new[] { "x=m", "z=m" }, ParameterCoordinates = new[] { "x=terrain_local", "z=terrain_local" }, Summary = "Clamps local coordinates to the authored grid and interpolates its two triangles; holes still return height.")]
    public float GetHeightLocal(float x, float z) => Invoke(TerrainSelector.GET_HEIGHT_LOCAL, values: [x, z]).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "unit_vector", Coordinate = "terrain_local")]
    public Vector3 GetNormalLocal(float x, float z) => Invoke(TerrainSelector.GET_NORMAL_LOCAL, values: [x, z]).Vector3;
    /// @return 最上の worldXZ 鉛直交点。穴・範囲外・非可逆姿勢では false と default。caller の queryY を推測しない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", ParameterUnits = new[] { "worldX=m", "worldZ=m" }, ParameterCoordinates = new[] { "worldX=world", "worldZ=world" }, Failure = "false_and_default_for_hole_outside_or_singular_transform; malformed_lifetime_scope_throws", Summary = "Returns the highest vertical world-XZ triangle intersection and inverse-transpose world normal; Physics initialization is not required.")]
    public bool TrySampleWorld(float worldX, float worldZ, out TerrainSurfaceSample sample)
    {
        NativeServiceResult result = Invoke(TerrainSelector.TRY_SAMPLE_WORLD, values: [worldX, worldZ]);
        sample = default;
        if (!result.Flag) { if (result.ValueCount != 0) throw new InvalidOperationException("Invalid Terrain miss response."); return false; }
        if (result.ValueCount != 6) throw new InvalidOperationException("Invalid Terrain surface response.");
        sample = new(new(result.Value(0), result.Value(1), result.Value(2)), new(result.Value(3), result.Value(4), result.Value(5)));
        return true;
    }
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "height=m" }, ParameterCoordinates = new[] { "height=terrain_local_y" }, Summary = "Updates a grid vertex and requests renderer/collider rebuild; indices and authored height range clamp as native Terrain does.")]
    public bool SetHeightAtGrid(int x, int z, float height) => Invoke(TerrainSelector.SET_HEIGHT_AT_GRID, Grid(x, z), [height]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "layers")]
    public int LayerCount => Invoke(TerrainSelector.GET_LAYER_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "weight_0_to_1")]
    public float GetLayerWeightAtGrid(int x, int z, int layer) => Invoke(TerrainSelector.GET_LAYER_WEIGHT_AT_GRID, Grid(x, z), text: [layer.ToString(CultureInfo.InvariantCulture)]).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "weight=weight_0_to_1" })]
    public bool PaintLayerAtGrid(int x, int z, int layer, float weight) => Invoke(TerrainSelector.PAINT_LAYER_AT_GRID, Grid(x, z), [weight], [layer.ToString(CultureInfo.InvariantCulture)]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public bool IsHoleCell(int x, int z) => Invoke(TerrainSelector.IS_HOLE_CELL, Grid(x, z)).Flag;
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Changes triangle presence and requests renderer/collider rebuild only when the cell changes.")]
    public bool SetHoleCell(int x, int z, bool hole) => Invoke(TerrainSelector.SET_HOLE_CELL, Grid(x, z), [hole ? 1 : 0]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Summary = "Assigns a real Material GUID; empty clears the layer reference, index==LayerCount appends within native terrain layer capacity.")]
    public bool SetLayerMaterial(int layer, MaterialAssetRef material) => Invoke(TerrainSelector.SET_LAYER_MATERIAL, layer, text: [material.Reference ?? string.Empty]).Flag;

    /// @return Nearest floor below reference; false returns default sample and does not require a Physics collider.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", ParameterUnits = new[] { "reference=m", "maxDistance=m" }, ParameterCoordinates = new[] { "reference=world" }, Failure = "false_and_default_for_miss_or_invalid_numeric_arguments; malformed_lifetime_scope_throws")]
    public bool TrySampleFloorWorld(Vector3 reference, float maxDistance, out TerrainSurfaceSample sample)
        => TrySampleDirectionalWorld(TerrainSelector.TRY_SAMPLE_FLOOR_WORLD, reference, maxDistance, out sample);
    /// @return Nearest ceiling above reference; false returns default sample.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", ParameterUnits = new[] { "reference=m", "maxDistance=m" }, ParameterCoordinates = new[] { "reference=world" }, Failure = "false_and_default_for_miss_or_invalid_numeric_arguments; malformed_lifetime_scope_throws")]
    public bool TrySampleCeilingWorld(Vector3 reference, float maxDistance, out TerrainSurfaceSample sample)
        => TrySampleDirectionalWorld(TerrainSelector.TRY_SAMPLE_CEILING_WORLD, reference, maxDistance, out sample);
    bool TrySampleDirectionalWorld(TerrainSelector selector, Vector3 reference, float maxDistance, out TerrainSurfaceSample sample)
    {
        Scope();
        sample = default;
        if (!reference.IsFinite || !float.IsFinite(maxDistance) || maxDistance < 0) return false;
        NativeServiceResult result = Invoke(selector, values: [reference.X, reference.Y, reference.Z, maxDistance]);
        if (!result.Flag) { if (result.ValueCount != 0) throw new InvalidOperationException("Invalid Terrain miss response."); return false; }
        if (result.ValueCount != 6) throw new InvalidOperationException("Invalid Terrain surface response.");
        sample = new(new(result.Value(0), result.Value(1), result.Value(2)), new(result.Value(3), result.Value(4), result.Value(5)));
        return true;
    }
    static long Grid(int x, int z) => unchecked((long)(((ulong)(uint)z << 32) | (uint)x));
}

/// @brief Authorable water-contact visual impulse kind.
public enum WaterInteractionKind { SURFACE_FOAM = 0, BUBBLES = 1, SEDIMENT = 2 }

public sealed class Water : NativeComponent
{
    internal Water(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.WATER, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(WaterSelector.GET_ENABLED).Flag; set => Invoke(WaterSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "dimensionless", Summary = "Nonnegative scale on assigned material waves; finite negative input clamps to zero.")]
    public float WaveAmplitudeScale { get => Invoke(WaterSelector.GET_WAVE_AMPLITUDE_SCALE).Scalar; set => Invoke(WaterSelector.SET_WAVE_AMPLITUDE_SCALE, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool GerstnerEnabled { get => Invoke(WaterSelector.GET_GERSTNER_ENABLED).Flag; set => Invoke(WaterSelector.SET_GERSTNER_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool BuoyancyEnabled { get => Invoke(WaterSelector.GET_BUOYANCY_ENABLED).Flag; set => Invoke(WaterSelector.SET_BUOYANCY_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m/s", Coordinate = "world_xz")]
    public Vector2 Current => Invoke(WaterSelector.GET_CURRENT).Vector2;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "world_y", ParameterUnits = new[] { "worldX=m", "worldZ=m", "time=s" }, ParameterCoordinates = new[] { "worldX=world", "worldZ=world" })]
    public float GetSurfaceHeightWorld(float worldX, float worldZ, float time) => Invoke(WaterSelector.GET_SURFACE_HEIGHT_WORLD, values: [worldX, worldZ, time]).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Summary = "Returns wave displacement from baseline at local-XZ transformed into world phase; it is not absolute local height.")]
    public float GetSurfaceDisplacementLocal(float localX, float localZ, float time) => Invoke(WaterSelector.GET_SURFACE_DISPLACEMENT_LOCAL, values: [localX, localZ, time]).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "worldPosition=m", "strength=0_to_1" }, ParameterCoordinates = new[] { "worldPosition=world" })]
    public void AddRipple(Vector3 worldPosition, float strength = 0.5f) => Invoke(WaterSelector.ADD_RIPPLE, values: [worldPosition.X, worldPosition.Y, worldPosition.Z, strength]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "worldPosition=m", "intensity=0_to_1" }, ParameterCoordinates = new[] { "worldPosition=world" })]
    public void Splash(Vector3 worldPosition, float intensity = 0.5f) => Invoke(WaterSelector.SPLASH, values: [worldPosition.X, worldPosition.Y, worldPosition.Z, intensity]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "worldPosition=m", "worldVelocity=m/s", "radius=m", "strength=0_to_1", "lifetime=s" }, ParameterCoordinates = new[] { "worldPosition=world", "worldVelocity=world" }, Summary = "Queues foam, bubbles or a sediment plume for serial Cleanup. Returns false outside the allowed water, when disabled, or at the bounded queue capacity; runtime effects are not saved.", Failure = "invalid_kind_or_numeric_arguments_fail_without_changes")]
    public bool EmitInteraction(WaterInteractionKind kind, Vector3 worldPosition, Vector3 worldVelocity,
        float radius = 0.25f, float strength = 0.5f, float lifetime = 2.0f)
        => Invoke(WaterSelector.EMIT_INTERACTION, (int)kind, values: [worldPosition.X, worldPosition.Y, worldPosition.Z,
            worldVelocity.X, worldVelocity.Y, worldVelocity.Z, radius, strength, lifetime]).Flag;
}

public sealed class VFX : NativeComponent
{
    internal VFX(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.VFX, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(VFXSelector.GET_ENABLED).Flag; set => Invoke(VFXSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "dimensionless")]
    public float Speed { get => Invoke(VFXSelector.GET_SPEED).Scalar; set => Invoke(VFXSelector.SET_SPEED, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(VFXSelector.GET_IS_PLAYING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public float Time => Invoke(VFXSelector.GET_TIME).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s", Summary = "Explicit duration when positive, otherwise descendant-derived resolved duration.")]
    public float Duration => Invoke(VFXSelector.GET_DURATION).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Play(bool restart = true) => Invoke(VFXSelector.PLAY, restart ? 1 : 0);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Pause() => Invoke(VFXSelector.PAUSE);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Resume() => Invoke(VFXSelector.RESUME);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Stop() => Invoke(VFXSelector.STOP);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "empty_name_throws; missing_or_expired_row_scope_throws")]
    public void Trigger(string name) { ArgumentException.ThrowIfNullOrEmpty(name); Invoke(VFXSelector.TRIGGER, text: [name]); }
}

public sealed class SequencePlayer : NativeComponent
{
    internal SequencePlayer(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.SEQUENCE, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(SequencePlayerSelector.GET_ENABLED).Flag; set => Invoke(SequencePlayerSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "dimensionless", Summary = "Finite signed speed; native sequence wrap/time policy determines reverse playback.")]
    public float Speed { get => Invoke(SequencePlayerSelector.GET_SPEED).Scalar; set => Invoke(SequencePlayerSelector.SET_SPEED, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(SequencePlayerSelector.GET_IS_PLAYING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPaused => Invoke(SequencePlayerSelector.GET_IS_PAUSED).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public double Time => double.Parse(Invoke(SequencePlayerSelector.GET_TIME).String, CultureInfo.InvariantCulture);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s", Failure = "assigned_but_unloaded_sequence_throws; no_assignment_returns_zero", Summary = "Reads the loaded sequence or current authoring sequence duration; readonly query never imports or pins an asset.")]
    public double Duration => double.Parse(Invoke(SequencePlayerSelector.GET_DURATION).String, CultureInfo.InvariantCulture);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Queues Play for SequenceSystem to capture target snapshots.")]
    public void Play() => Invoke(SequencePlayerSelector.PLAY);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Queues Stop for SequenceSystem to restore target snapshots.")]
    public void Stop() => Invoke(SequencePlayerSelector.STOP);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Pause() => Invoke(SequencePlayerSelector.PAUSE);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Resume() => Invoke(SequencePlayerSelector.RESUME);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "seconds=s" }, Summary = "Queues a finite double-precision seek, clamping negative input to zero.")]
    public void Seek(double seconds)
    {
        if (!double.IsFinite(seconds)) throw new ArgumentOutOfRangeException(nameof(seconds));
        Invoke(SequencePlayerSelector.SEEK, text: [seconds.ToString("R", CultureInfo.InvariantCulture)]);
    }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Summary = "Assigns an exact current Scene object to a sequence binding; null explicitly clears this key.")]
    public void Bind(string key, GameObject? target)
    {
        ArgumentException.ThrowIfNullOrEmpty(key);
        Invoke(SequencePlayerSelector.BIND, text: [key], related: target);
    }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void ClearBindings() => Invoke(SequencePlayerSelector.CLEAR_BINDINGS);
}
