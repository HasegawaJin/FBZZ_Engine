/// @file    WorldFamilies.cs
/// @brief   Terrain/Water/VFX/Sequence の実行時 facade と明示座標・callback 契約。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
using System.Globalization;
namespace Fbzz;

/// @brief Terrain 表面の 1 点の標本 (位置と法線)。
public readonly struct TerrainSurfaceSample
{
    /// @brief 位置と法線から作る。
    /// @param position ワールド座標 [m]。
    /// @param normal ワールドの単位法線。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
    public TerrainSurfaceSample(Vector3 position, Vector3 normal) { Position = position; Normal = normal; }
    /// @brief 表面上の点。ワールド座標 [m]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m", Coordinate = "world")]
    public Vector3 Position { get; }
    /// @brief 表面の単位法線。ワールド座標。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "unit_vector", Coordinate = "world")]
    public Vector3 Normal { get; }
}

/// @brief 高さマップ地形の型付き facade。座標は Terrain のローカル座標 (特記が無い限り) で、格子の添字は頂点を指す。
public sealed class Terrain : NativeComponent
{
    internal Terrain(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.TERRAIN, lifetimeToken) { }
    /// @brief Terrain が有効か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(TerrainSelector.GET_ENABLED).Flag; set => Invoke(TerrainSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 格子の列方向の頂点数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "vertices")]
    public int Columns => Invoke(TerrainSelector.GET_COLUMNS).Int32;
    /// @brief 格子の行方向の頂点数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "vertices")]
    public int Rows => Invoke(TerrainSelector.GET_ROWS).Int32;
    /// @brief 格子 1 マスの一辺 [m] (Terrain のローカル)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m", Coordinate = "terrain_local")]
    public float CellSize => Invoke(TerrainSelector.GET_CELL_SIZE).Scalar;
    /// @brief 高さの最大値 [m] (Terrain のローカル)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m", Coordinate = "terrain_local")]
    public float MaxHeight => Invoke(TerrainSelector.GET_MAX_HEIGHT).Scalar;
    /// @brief ローカル座標 (x, z) の高さを、格子の 2 つの三角形で補間して返す。範囲外の座標は格子の端に丸められ、穴のセルでも高さを返す。
    /// @param x ローカルの X 座標 [m]。
    /// @param z ローカルの Z 座標 [m]。
    /// @return ローカルの高さ [m]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "terrain_local", ParameterUnits = new[] { "x=m", "z=m" }, ParameterCoordinates = new[] { "x=terrain_local", "z=terrain_local" }, Summary = "Clamps local coordinates to the authored grid and interpolates its two triangles; holes still return height.")]
    public float GetHeightLocal(float x, float z) => Invoke(TerrainSelector.GET_HEIGHT_LOCAL, values: [x, z]).Scalar;
    /// @brief ローカル座標 (x, z) の単位法線を返す。
    /// @param x ローカルの X 座標 [m]。
    /// @param z ローカルの Z 座標 [m]。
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
    /// @brief 格子の頂点の高さを変更し、描画と Collider の再構築を要求する。添字と高さはネイティブの Terrain と同じく範囲に丸められる。Play の FixedUpdate 内のみ。
    /// @param x 列の添字。
    /// @param z 行の添字。
    /// @param height 高さ [m] (Terrain のローカル Y)。
    /// @return 反映できたら true。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "height=m" }, ParameterCoordinates = new[] { "height=terrain_local_y" }, Summary = "Updates a grid vertex and requests renderer/collider rebuild; indices and authored height range clamp as native Terrain does.")]
    public bool SetHeightAtGrid(int x, int z, float height) => Invoke(TerrainSelector.SET_HEIGHT_AT_GRID, Grid(x, z), [height]).Flag;
    /// @brief ペイントレイヤーの数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "layers")]
    public int LayerCount => Invoke(TerrainSelector.GET_LAYER_COUNT).Int32;
    /// @brief 格子の頂点でのレイヤーの重み (0 〜 1) を返す。
    /// @param x 列の添字。
    /// @param z 行の添字。
    /// @param layer レイヤー番号。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "weight_0_to_1")]
    public float GetLayerWeightAtGrid(int x, int z, int layer) => Invoke(TerrainSelector.GET_LAYER_WEIGHT_AT_GRID, Grid(x, z), text: [layer.ToString(CultureInfo.InvariantCulture)]).Scalar;
    /// @brief 格子の頂点にレイヤーの重みをペイントする。
    /// @param x 列の添字。
    /// @param z 行の添字。
    /// @param layer レイヤー番号。
    /// @param weight 重み (0 〜 1)。
    /// @return 反映できたら true。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "weight=weight_0_to_1" })]
    public bool PaintLayerAtGrid(int x, int z, int layer, float weight) => Invoke(TerrainSelector.PAINT_LAYER_AT_GRID, Grid(x, z), [weight], [layer.ToString(CultureInfo.InvariantCulture)]).Flag;
    /// @brief 格子のセルが穴 (三角形が無い) か。
    /// @param x 列の添字。
    /// @param z 行の添字。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public bool IsHoleCell(int x, int z) => Invoke(TerrainSelector.IS_HOLE_CELL, Grid(x, z)).Flag;
    /// @brief セルを穴にする・戻す。セルの状態が変わったときだけ、描画と Collider の再構築を要求する。Play の FixedUpdate 内のみ。
    /// @param x 列の添字。
    /// @param z 行の添字。
    /// @param hole true で穴にする。
    /// @return 反映できたら true。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Changes triangle presence and requests renderer/collider rebuild only when the cell changes.")]
    public bool SetHoleCell(int x, int z, bool hole) => Invoke(TerrainSelector.SET_HOLE_CELL, Grid(x, z), [hole ? 1 : 0]).Flag;
    /// @brief レイヤーにマテリアルを割り当てる。空の参照なら解除する。layer が LayerCount と等しければ、ネイティブのレイヤー数の上限内で末尾に追加する。
    /// @param layer レイヤー番号。
    /// @param material 実在するマテリアルの参照。
    /// @return 割り当てられたら true。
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

/// @brief 水面の型付き facade。波の振幅・浮力・流れの読み取りと、波紋や水しぶきの発生を扱う。
public sealed class Water : NativeComponent
{
    internal Water(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.WATER, lifetimeToken) { }
    /// @brief 水面が有効か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(WaterSelector.GET_ENABLED).Flag; set => Invoke(WaterSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 割り当てたマテリアルの波の振幅に掛ける倍率 (無次元)。負値は 0 に丸められる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "dimensionless", Summary = "Nonnegative scale on assigned material waves; finite negative input clamps to zero.")]
    public float WaveAmplitudeScale { get => Invoke(WaterSelector.GET_WAVE_AMPLITUDE_SCALE).Scalar; set => Invoke(WaterSelector.SET_WAVE_AMPLITUDE_SCALE, values: [value]); }
    /// @brief Gerstner 波 (進行波の重ね合わせ) を使うか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool GerstnerEnabled { get => Invoke(WaterSelector.GET_GERSTNER_ENABLED).Flag; set => Invoke(WaterSelector.SET_GERSTNER_ENABLED, value ? 1 : 0); }
    /// @brief 水面が浮力を与えるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool BuoyancyEnabled { get => Invoke(WaterSelector.GET_BUOYANCY_ENABLED).Flag; set => Invoke(WaterSelector.SET_BUOYANCY_ENABLED, value ? 1 : 0); }
    /// @brief 水の流れ。ワールドの XZ 平面の速度 [m/s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m/s", Coordinate = "world_xz")]
    public Vector2 Current => Invoke(WaterSelector.GET_CURRENT).Vector2;
    /// @brief ワールド座標 (x, z) での水面の高さを、時刻 time の波で返す。
    /// @param worldX ワールドの X 座標 [m]。
    /// @param worldZ ワールドの Z 座標 [m]。
    /// @param time 波を評価する時刻 [s]。
    /// @return ワールドの Y 座標 [m]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "world_y", ParameterUnits = new[] { "worldX=m", "worldZ=m", "time=s" }, ParameterCoordinates = new[] { "worldX=world", "worldZ=world" })]
    public float GetSurfaceHeightWorld(float worldX, float worldZ, float time) => Invoke(WaterSelector.GET_SURFACE_HEIGHT_WORLD, values: [worldX, worldZ, time]).Scalar;
    /// @brief ローカル XZ をワールドの位相へ変換したときの、基準面からの波の変位を返す。ローカルの絶対的な高さではない。
    /// @param localX ローカルの X 座標 [m]。
    /// @param localZ ローカルの Z 座標 [m]。
    /// @param time 波を評価する時刻 [s]。
    /// @return 変位 [m]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Summary = "Returns wave displacement from baseline at local-XZ transformed into world phase; it is not absolute local height.")]
    public float GetSurfaceDisplacementLocal(float localX, float localZ, float time) => Invoke(WaterSelector.GET_SURFACE_DISPLACEMENT_LOCAL, values: [localX, localZ, time]).Scalar;
    /// @brief 水面に波紋を加える。Play 中のみ。
    /// @param worldPosition 波紋の中心。ワールド座標 [m]。
    /// @param strength 強さ (0 〜 1)。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "worldPosition=m", "strength=0_to_1" }, ParameterCoordinates = new[] { "worldPosition=world" })]
    public void AddRipple(Vector3 worldPosition, float strength = 0.5f) => Invoke(WaterSelector.ADD_RIPPLE, values: [worldPosition.X, worldPosition.Y, worldPosition.Z, strength]);
    /// @brief 水しぶきを起こす。Play 中のみ。
    /// @param worldPosition 位置。ワールド座標 [m]。
    /// @param intensity 強さ (0 〜 1)。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "worldPosition=m", "intensity=0_to_1" }, ParameterCoordinates = new[] { "worldPosition=world" })]
    public void Splash(Vector3 worldPosition, float intensity = 0.5f) => Invoke(WaterSelector.SPLASH, values: [worldPosition.X, worldPosition.Y, worldPosition.Z, intensity]);
    /// @brief 水との接触による泡・しぶき・泥の演出を発生させる。実行時の効果は保存されない。Play 中のみ。
    /// @param kind 演出の種類。
    /// @param worldPosition 位置。ワールド座標 [m]。
    /// @param worldVelocity 速度。ワールド座標 [m/s]。
    /// @param radius 半径 [m]。
    /// @param strength 強さ (0 〜 1)。
    /// @param lifetime 持続時間 [s]。
    /// @return 水の範囲外、無効、または発生数が上限のときは false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "worldPosition=m", "worldVelocity=m/s", "radius=m", "strength=0_to_1", "lifetime=s" }, ParameterCoordinates = new[] { "worldPosition=world", "worldVelocity=world" }, Summary = "Queues foam, bubbles or a sediment plume for serial Cleanup. Returns false outside the allowed water, when disabled, or at the bounded queue capacity; runtime effects are not saved.", Failure = "invalid_kind_or_numeric_arguments_fail_without_changes")]
    public bool EmitInteraction(WaterInteractionKind kind, Vector3 worldPosition, Vector3 worldVelocity,
        float radius = 0.25f, float strength = 0.5f, float lifetime = 2.0f)
        => Invoke(WaterSelector.EMIT_INTERACTION, (int)kind, values: [worldPosition.X, worldPosition.Y, worldPosition.Z,
            worldVelocity.X, worldVelocity.Y, worldVelocity.Z, radius, strength, lifetime]).Flag;
}

/// @brief VFX (複数のエフェクトをまとめて再生する Component) の型付き facade。
public sealed class VFX : NativeComponent
{
    internal VFX(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.VFX, lifetimeToken) { }
    /// @brief VFX が有効か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(VFXSelector.GET_ENABLED).Flag; set => Invoke(VFXSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 再生速度の倍率 (無次元)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "dimensionless")]
    public float Speed { get => Invoke(VFXSelector.GET_SPEED).Scalar; set => Invoke(VFXSelector.SET_SPEED, values: [value]); }
    /// @brief 再生中か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(VFXSelector.GET_IS_PLAYING).Flag;
    /// @brief 再生の経過時間 [s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public float Time => Invoke(VFXSelector.GET_TIME).Scalar;
    /// @brief 再生の長さ [s]。明示した長さが正ならそれ、そうでなければ子孫から求めた長さ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s", Summary = "Explicit duration when positive, otherwise descendant-derived resolved duration.")]
    public float Duration => Invoke(VFXSelector.GET_DURATION).Scalar;
    /// @brief 再生する。Play 中のみ。
    /// @param restart true なら最初から再生し直す。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Play(bool restart = true) => Invoke(VFXSelector.PLAY, restart ? 1 : 0);
    /// @brief 一時停止する。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Pause() => Invoke(VFXSelector.PAUSE);
    /// @brief 一時停止を解除して続きから再生する。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Resume() => Invoke(VFXSelector.RESUME);
    /// @brief 停止する。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Stop() => Invoke(VFXSelector.STOP);
    /// @brief 名前付きのトリガーを発火する。Play 中のみ。
    /// @param name トリガー名。空文字は例外。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "empty_name_throws; missing_or_expired_row_scope_throws")]
    public void Trigger(string name) { ArgumentException.ThrowIfNullOrEmpty(name); Invoke(VFXSelector.TRIGGER, text: [name]); }
}

/// @brief シーケンス (時間軸に沿った演出) の再生 Component の型付き facade。
public sealed class SequencePlayer : NativeComponent
{
    internal SequencePlayer(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.SEQUENCE, lifetimeToken) { }
    /// @brief SequencePlayer が有効か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(SequencePlayerSelector.GET_ENABLED).Flag; set => Invoke(SequencePlayerSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 再生速度の倍率 (無次元)。有限な符号付きで、逆再生の扱いはシーケンスの wrap と時間の方針に従う。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "dimensionless", Summary = "Finite signed speed; native sequence wrap/time policy determines reverse playback.")]
    public float Speed { get => Invoke(SequencePlayerSelector.GET_SPEED).Scalar; set => Invoke(SequencePlayerSelector.SET_SPEED, values: [value]); }
    /// @brief 再生中か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(SequencePlayerSelector.GET_IS_PLAYING).Flag;
    /// @brief 一時停止中か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPaused => Invoke(SequencePlayerSelector.GET_IS_PAUSED).Flag;
    /// @brief 再生の経過時間 [s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public double Time => double.Parse(Invoke(SequencePlayerSelector.GET_TIME).String, CultureInfo.InvariantCulture);
    /// @brief シーケンスの長さ [s]。割り当てられているが未読み込みなら例外で、割り当てが無ければ 0。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s", Failure = "assigned_but_unloaded_sequence_throws; no_assignment_returns_zero", Summary = "Reads the loaded sequence or current authoring sequence duration; readonly query never imports or pins an asset.")]
    public double Duration => double.Parse(Invoke(SequencePlayerSelector.GET_DURATION).String, CultureInfo.InvariantCulture);
    /// @brief 再生を要求する。SequenceSystem が対象の状態を記録してから始める。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Queues Play for SequenceSystem to capture target snapshots.")]
    public void Play() => Invoke(SequencePlayerSelector.PLAY);
    /// @brief 停止を要求する。SequenceSystem が対象の状態を元へ戻す。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Queues Stop for SequenceSystem to restore target snapshots.")]
    public void Stop() => Invoke(SequencePlayerSelector.STOP);
    /// @brief 一時停止する。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Pause() => Invoke(SequencePlayerSelector.PAUSE);
    /// @brief 一時停止を解除する。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Resume() => Invoke(SequencePlayerSelector.RESUME);
    /// @brief 再生位置の移動を要求する。Play 中のみ。
    /// @param seconds 移動先の時刻 [s]。有限であること。負値は 0 に丸められる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "seconds=s" }, Summary = "Queues a finite double-precision seek, clamping negative input to zero.")]
    public void Seek(double seconds)
    {
        if (!double.IsFinite(seconds)) throw new ArgumentOutOfRangeException(nameof(seconds));
        Invoke(SequencePlayerSelector.SEEK, text: [seconds.ToString("R", CultureInfo.InvariantCulture)]);
    }
    /// @brief シーケンスの名前付きバインドに、現在のシーンのオブジェクトを割り当てる。
    /// @param key バインドの名前。空文字は例外。
    /// @param target 割り当てるオブジェクト。null ならこのキーの割り当てを解除する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Summary = "Assigns an exact current Scene object to a sequence binding; null explicitly clears this key.")]
    public void Bind(string key, GameObject? target)
    {
        ArgumentException.ThrowIfNullOrEmpty(key);
        Invoke(SequencePlayerSelector.BIND, text: [key], related: target);
    }
    /// @brief すべてのバインドを解除する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void ClearBindings() => Invoke(SequencePlayerSelector.CLEAR_BINDINGS);
}
