/// @file    ParticleServices.cs
/// @brief   粒子の発生形状・動作設定・typed assets と実 GPU 縮退診断。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
namespace Fbzz;

/// @brief 粒子の発生形状。POINT は 1 点、SPHERE は球、CONE は円錐、BOX は直方体、MESH_SURFACE はモデルのメッシュ表面。
public enum ParticleEmitterShape { POINT = 0, SPHERE = 1, CONE = 2, BOX = 3, MESH_SURFACE = 4 }
/// @brief 粒子の描画ソート。NONE はしない、BACK_TO_FRONT はカメラから遠い順に描く。
public enum ParticleSortMode { NONE = 0, BACK_TO_FRONT = 1 }
/// @brief 要求する計算の場所。CPU か GPU。GPU を要求しても条件次第で CPU へ縮退する (ParticleGpuFallbackReason)。
public enum ParticleSimulationMode { CPU = 0, GPU = 1 }
/// @brief 発生後の粒子の位置と速度を保持する座標空間。WORLD はワールド、LOCAL はエミッターのローカル。
public enum ParticleSimulationSpace { WORLD = 0, LOCAL = 1 }
/// @brief 粒子の板の向きの決め方。BILLBOARD はカメラ向き、STRETCHED_BILLBOARD は速度方向へ引き伸ばす、HORIZONTAL_BILLBOARD は水平面上の板、VERTICAL_BILLBOARD は垂直な板。
public enum ParticleRenderMode { BILLBOARD = 0, STRETCHED_BILLBOARD = 1, HORIZONTAL_BILLBOARD = 2, VERTICAL_BILLBOARD = 3 }
/// @brief 粒子の衝突判定の方式。NONE は無し、PHYSICS は物理シーン、PLANE は水平面、DEPTH は深度バッファ。PHYSICS は CPU 計算になる。
public enum ParticleCollisionMode { NONE = 0, PHYSICS = 1, PLANE = 2, DEPTH = 3 }
/// @brief 衝突した粒子の反応。BOUNCE は跳ね返る、KILL は消える、STOP はその場で止まる。
public enum ParticleCollisionResponse { BOUNCE = 0, KILL = 1, STOP = 2 }
/// @brief GPU 計算を要求した粒子が CPU へ縮退している理由。数値は managed 側の契約なので、新しい理由は末尾へ追加される。
/// @see Engine 側の宣言: Projects/Engine/include/Engine/Asset/VFX/Particles/ParticleTypes.hpp
public enum ParticleGpuFallbackReason
{
    NONE = 0, NOT_REQUESTED = 1, LOCAL_SPACE = 2, COLLISION = 3, PREWARM = 4,
    FLIPBOOK_FRAME_BLENDING = 5, MOTION_VECTOR_FLIPBOOK = 6, TRAIL = 7, SUB_EMITTER = 8,
    SELF_SHADOW = 9, SPEED_MODULE = 10, RESERVED_VECTOR_FIELD = 11, LIGHT = 12
}
internal static class ParticleResult
{
    internal static void Count(NativeServiceResult result, int count)
    { if (result.ValueCount != count) throw new InvalidOperationException("Invalid native Particle settings response."); }
    internal static T Enum<T>(int value) where T : struct, System.Enum
    {
        T result = (T)System.Enum.ToObject(typeof(T), value);
        return System.Enum.IsDefined(result) ? result : throw new InvalidOperationException("Invalid native Particle enum response.");
    }
}
/// @brief 粒子の再生設定の読み取り結果。
public readonly struct ParticlePlaybackSettings
{
    internal ParticlePlaybackSettings(NativeServiceResult result)
    {
        ParticleResult.Count(result, 1);
        if (result.Integer < 0 || result.Integer > 3) throw new InvalidOperationException("Invalid native Particle playback flags.");
        Loop = (result.Integer & 1) != 0; ClearOnStop = (result.Integer & 2) != 0; Duration = result.Scalar;
    }
    /// @brief ループ再生するか。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public bool Loop { get; }
    /// @brief 停止時に生存中の粒子を消すか。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public bool ClearOnStop { get; }
    /// @brief 1 周期の長さ [s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "s")]
    public float Duration { get; }
}
/// @brief MESH_SURFACE 発生形状の設定の読み取り結果。
public readonly struct ParticleMeshShapeSettings
{
    internal ParticleMeshShapeSettings(NativeServiceResult result)
    {
        ParticleResult.Count(result, 3);
        if (result.Value(2) != 0 && result.Value(2) != 1) throw new InvalidOperationException("Invalid native Particle mesh flags.");
        Model = result.String.Length == 0 ? default : new ModelAssetRef(result.String); MeshIndex = result.Int32;
        Scale = result.Value(0); NormalVelocity = result.Value(1); FollowSkinnedAnimation = result.Value(2) != 0;
    }
    /// @brief 発生元のモデル。未設定なら既定値の参照。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public ModelAssetRef Model { get; }
    /// @brief 発生元にするメッシュ番号。負値ならモデルの全メッシュ。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int MeshIndex { get; }
    /// @brief 発生元メッシュに掛ける倍率 (無次元)。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "dimensionless")]
    public float Scale { get; }
    /// @brief 表面の法線方向へ与える初速 [m/s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m/s")]
    public float NormalVelocity { get; }
    /// @brief スキンアニメーション後の形状から発生させるか。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public bool FollowSkinnedAnimation { get; }
}
/// @brief 粒子の描画向きの設定の読み取り結果。
public readonly struct ParticleRenderSettings
{
    internal ParticleRenderSettings(NativeServiceResult result)
    { Mode = ParticleResult.Enum<ParticleRenderMode>(result.Int32); StretchScale = result.Scalar; }
    /// @brief 板の向きの決め方。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public ParticleRenderMode Mode { get; }
    /// @brief STRETCHED_BILLBOARD で速度に応じて引き伸ばす倍率 (無次元)。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "dimensionless")]
    public float StretchScale { get; }
}
/// @brief 粒子の衝突設定の読み取り結果。
public readonly struct ParticleCollisionSettings
{
    internal ParticleCollisionSettings(NativeServiceResult result)
    {
        ParticleResult.Count(result, 2);
        if (result.Integer < 0 || result.Integer > 0x203 || (result.Integer & 0xFC) != 0) throw new InvalidOperationException("Invalid native Particle collision flags.");
        Mode = ParticleResult.Enum<ParticleCollisionMode>((int)(result.Integer & 3));
        Response = ParticleResult.Enum<ParticleCollisionResponse>((int)(result.Integer >> 8)); Radius = result.Value(0); Bounciness = result.Value(1);
    }
    /// @brief 衝突判定の方式。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public ParticleCollisionMode Mode { get; }
    /// @brief 衝突したときの反応。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public ParticleCollisionResponse Response { get; }
    /// @brief 衝突判定に使う粒子の半径 [m]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m")]
    public float Radius { get; }
    /// @brief 反発係数。0 〜 1。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "0_to_1")]
    public float Bounciness { get; }
}
/// @brief 子エミッター (誕生・死亡・衝突時に発火する別エミッター) の設定の読み取り結果。
public readonly struct ParticleSubEmitterSettings
{
    internal ParticleSubEmitterSettings(NativeServiceResult result)
    {
        if (result.Text.Length != 3) throw new InvalidOperationException("Invalid native Particle sub-emitter settings response.");
        Birth = result.Text[0]; Death = result.Text[1]; Collision = result.Text[2]; BurstCount = result.Int32;
    }
    /// @brief 粒子の誕生時に発火するエミッターの名前。空文字なら無し。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public string Birth { get; }
    /// @brief 粒子の死亡時に発火するエミッターの名前。空文字なら無し。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public string Death { get; }
    /// @brief 粒子の衝突時に発火するエミッターの名前。空文字なら無し。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public string Collision { get; }
    /// @brief 発火ごとに放出する粒子数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "particles")]
    public int BurstCount { get; }
}
/// @brief 粒子に掛けるカール (渦状) ノイズ力の設定の読み取り結果。
public readonly struct ParticleNoiseSettings
{
    internal ParticleNoiseSettings(NativeServiceResult result)
    { ParticleResult.Count(result, 3); Strength = result.Value(0); Frequency = result.Value(1); Speed = result.Value(2); }
    /// @brief ノイズが与える速度の強さ [m/s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m/s")]
    public float Strength { get; }
    /// @brief ノイズの空間周波数 [1/m]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "1/m")]
    public float Frequency { get; }
    /// @brief ノイズの模様が流れる速さ [ノイズ座標/s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "noise_scroll/s")]
    public float Speed { get; }
}

/// @brief ParticleSystem Component の型付き操作。
public sealed partial class ParticleSystem
{
    /// @brief 粒子の発生位置。エミッターのローカル座標 [m]。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "m", Coordinate = "emitter_local")]
    public Vector3 EmitPosition { get => Invoke(ParticleSelector.GET_EMIT_POSITION).Vector3; set => Invoke(ParticleSelector.SET_EMIT_POSITION, values: [value.X, value.Y, value.Z]); }
    /// @brief 粒子の初速。エミッターのローカル座標 [m/s]。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "m/s", Coordinate = "emitter_local")]
    public Vector3 EmitVelocity { get => Invoke(ParticleSelector.GET_EMIT_VELOCITY).Vector3; set => Invoke(ParticleSelector.SET_EMIT_VELOCITY, values: [value.X, value.Y, value.Z]); }
    /// @brief 初速に加える各軸のばらつき [m/s]。負値は 0 に丸められる。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "m/s", Summary = "Isotropic per-axis initial velocity spread; finite negative input clamps to zero.")]
    public float VelocitySpread { get => Invoke(ParticleSelector.GET_VELOCITY_SPREAD).Scalar; set => Invoke(ParticleSelector.SET_VELOCITY_SPREAD, values: [value]); }
    /// @brief 粒子に掛かる加速度。ワールド座標 [m/s^2]。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "m/s^2", Coordinate = "world")]
    public Vector3 Gravity { get => Invoke(ParticleSelector.GET_GRAVITY).Vector3; set => Invoke(ParticleSelector.SET_GRAVITY, values: [value.X, value.Y, value.Z]); }
    /// @brief 粒子の開始色と終了色を取得する。
    /// @param start 誕生時の線形 RGBA。
    /// @param end 寿命末期の線形 RGBA。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", ParameterUnits = new[] { "start=linear_rgba", "end=linear_rgba" })]
    public void GetColors(out Vector4 start, out Vector4 end)
    {
        NativeServiceResult result = Invoke(ParticleSelector.GET_COLORS); ParticleResult.Count(result, 8);
        start = new(result.Value(0), result.Value(1), result.Value(2), result.Value(3)); end = new(result.Value(4), result.Value(5), result.Value(6), result.Value(7));
    }
    /// @brief 粒子の開始色と終了色を設定する。Play 中のみ。
    /// @param start 誕生時の線形 RGBA。
    /// @param end 寿命末期の線形 RGBA。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "start=linear_rgba", "end=linear_rgba" })]
    public void SetColor(Vector4 start, Vector4 end) => Invoke(ParticleSelector.SET_COLOR, values: [start.X, start.Y, start.Z, start.W, end.X, end.Y, end.Z, end.W]);
    /// @brief 粒子の開始サイズと終了サイズ [m] を (X=開始, Y=終了) で返す。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Summary = "Returns start and end native particle size.")]
    public Vector2 GetSize() => Invoke(ParticleSelector.GET_SIZE).Vector2;
    /// @brief 開始サイズと終了サイズをまとめて設定する。Play 中のみ。負値は 0 に丸められる。
    /// @param start 誕生時のサイズ [m]。
    /// @param end 寿命末期のサイズ [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "start=m", "end=m" }, Summary = "Changes start/end size together, clamping finite negative values to zero.")]
    public void SetSize(float start, float end) => Invoke(ParticleSelector.SET_SIZE, values: [start, end]);
    /// @brief 同時に存在できる粒子数の上限。代入すると 1 以上に丸められ、値が変わると GPU の記憶域を作り直す。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "particles", Summary = "Native capacity; assignment clamps to at least one and invalidates GPU storage when changed.")]
    public int MaxParticles { get => Invoke(ParticleSelector.GET_MAX_PARTICLES).Int32; set => Invoke(ParticleSelector.SET_MAX_PARTICLES, value); }
    /// @brief 再生設定 (ループ・停止時消去・周期の長さ) を取得する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public ParticlePlaybackSettings GetPlayback() => new(Invoke(ParticleSelector.GET_PLAYBACK));
    /// @brief ループ・周期の長さ・停止時消去をまとめて設定する。Play 中のみ。
    /// @param loop ループ再生するか。
    /// @param duration 1 周期の長さ [s]。負値は 0 に丸められる。
    /// @param clearOnStop 停止時に生存中の粒子を消すか。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, Summary = "Changes loop/duration/clear-on-stop together; finite negative duration clamps to zero.")]
    public void SetPlayback(bool loop, float duration, bool clearOnStop = false) => Invoke(ParticleSelector.SET_PLAYBACK, (loop ? 1 : 0) | (clearOnStop ? 2 : 0), [duration]);
    /// @brief 発生形状。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public ParticleEmitterShape Shape { get => RuntimeComponentValue.ReadEnum<ParticleEmitterShape>(Invoke(ParticleSelector.GET_SHAPE)); set => Invoke(ParticleSelector.SET_SHAPE, RuntimeComponentValue.EnumValue(value)); }
    /// @brief SPHERE 形状の半径 [m]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float SphereRadius => Invoke(ParticleSelector.GET_SPHERE_RADIUS).Scalar;
    /// @brief 発生形状を球にして半径を設定する。Play 中のみ。
    /// @param radius 球の半径 [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "radius=m" })]
    public void SetSphereShape(float radius) => Invoke(ParticleSelector.SET_SPHERE_SHAPE, values: [radius]);
    /// @brief CONE 形状の半径 [m] と初速を傾ける最大角 [deg] を (X=半径, Y=最大角) で返す。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Summary = "Returns cone radius in meters and opening angle in degrees.")]
    public Vector2 GetConeShape() => Invoke(ParticleSelector.GET_CONE_SHAPE).Vector2;
    /// @brief 発生形状を円錐にして寸法を設定する。Play 中のみ。
    /// @param radius 円錐の半径 [m]。
    /// @param angleDegrees 中心方向から初速を傾ける最大角 [deg]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "radius=m", "angleDegrees=degree" })]
    public void SetConeShape(float radius, float angleDegrees) => Invoke(ParticleSelector.SET_CONE_SHAPE, values: [radius, angleDegrees]);
    /// @brief BOX 形状の各軸の半辺長。エミッターのローカル座標 [m]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m", Coordinate = "emitter_local")]
    public Vector3 BoxExtents => Invoke(ParticleSelector.GET_BOX_EXTENTS).Vector3;
    /// @brief 発生形状を直方体にして半辺長を設定する。Play 中のみ。
    /// @param extents 各軸の半辺長。エミッターのローカル座標 [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "extents=m" }, ParameterCoordinates = new[] { "extents=emitter_local" })]
    public void SetBoxShape(Vector3 extents) => Invoke(ParticleSelector.SET_BOX_SHAPE, values: [extents.X, extents.Y, extents.Z]);
    /// @brief MESH_SURFACE 形状の設定を取得する。
    /// @note 割り当て済みのモデルが未登録なら例外になる。モデル未設定なら空の参照を返す。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Failure = "unregistered_assigned_model_throws; empty_path_returns_empty_model_reference")]
    public ParticleMeshShapeSettings GetMeshShape() => new(Invoke(ParticleSelector.GET_MESH_SHAPE));
    /// @brief 発生形状をメッシュ表面にする。Play 中のみ。モデルの GUID と指定メッシュを検証してから形状とキャッシュを変更する。
    /// @param model 発生元のモデル。空の参照を渡すとメッシュ指定を解除する。
    /// @param meshIndex 使うメッシュ番号。負値ならモデルの全メッシュ。
    /// @param scale メッシュに掛ける倍率 (無次元)。
    /// @param followSkinnedAnimation スキンアニメーション後の形状から発生させるか。
    /// @param normalVelocity 法線方向の初速 [m/s]。
    /// @return 設定できたら true。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "scale=dimensionless", "normalVelocity=m/s" }, Summary = "Validates a typed Model GUID and selected mesh before changing shape/cache. Negative mesh index selects all; empty Model clears the mesh source. Skinned following uses the same owner Animator.", Failure = "missing_wrong_type_or_unloadable_model_or_missing_mesh_returns_false_without_emitter_changes; invalid_numeric_scope_throws")]
    public bool SetMeshShape(ModelAssetRef model, int meshIndex = -1, float scale = 1, bool followSkinnedAnimation = false, float normalVelocity = 0)
        => Invoke(ParticleSelector.SET_MESH_SHAPE, meshIndex, [scale, normalVelocity, followSkinnedAnimation ? 1 : 0], [model.Reference]).Flag;
    /// @brief メッシュ表面の法線方向の初速 [m/s]。符号付きで、変更してもメッシュ形状のキャッシュは無効にならない。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "m/s", Summary = "Signed normal velocity; changing it does not invalidate the mesh shape cache.")]
    public float MeshShapeNormalVelocity { get => Invoke(ParticleSelector.GET_MESH_SHAPE_NORMAL_VELOCITY).Scalar; set => Invoke(ParticleSelector.SET_MESH_SHAPE_NORMAL_VELOCITY, values: [value]); }
    /// @brief 粒子の描画ソート方式。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public ParticleSortMode SortMode { get => RuntimeComponentValue.ReadEnum<ParticleSortMode>(Invoke(ParticleSelector.GET_SORT_MODE)); set => Invoke(ParticleSelector.SET_SORT_MODE, RuntimeComponentValue.EnumValue(value)); }
    /// @brief 要求する計算の場所 (CPU / GPU)。変更すると GPU 側の消去を要求する。実際に GPU で動いているかは IsGpuSimulated と縮退診断で調べる。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Summary = "Requested simulation path. Changing it requests GPU clear; actual eligibility uses IsGpuSimulated and fallback diagnostics.")]
    public ParticleSimulationMode SimulationMode { get => RuntimeComponentValue.ReadEnum<ParticleSimulationMode>(Invoke(ParticleSelector.GET_SIMULATION_MODE)); set => Invoke(ParticleSelector.SET_SIMULATION_MODE, RuntimeComponentValue.EnumValue(value)); }
    /// @brief 粒子の座標空間。LOCAL にすると要求する計算が CPU に固定される。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Summary = "Local space forces the requested simulation path to CPU through the existing native proxy.")]
    public ParticleSimulationSpace SimulationSpace { get => RuntimeComponentValue.ReadEnum<ParticleSimulationSpace>(Invoke(ParticleSelector.GET_SIMULATION_SPACE)); set => Invoke(ParticleSelector.SET_SIMULATION_SPACE, RuntimeComponentValue.EnumValue(value)); }
    /// @brief 描画向きと引き伸ばし倍率を取得する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public ParticleRenderSettings GetRenderSettings() => new(Invoke(ParticleSelector.GET_RENDER_SETTINGS));
    /// @brief 板の向きと引き伸ばし倍率をまとめて設定する。Play 中のみ。
    /// @param mode 板の向きの決め方。
    /// @param stretchScale 引き伸ばし倍率 (無次元)。負値は 0 に丸められる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Changes billboard orientation and stretch scale together; finite negative stretch clamps to zero.")]
    public void SetRenderMode(ParticleRenderMode mode, float stretchScale = 1) => Invoke(ParticleSelector.SET_RENDER_MODE, RuntimeComponentValue.EnumValue(mode), [stretchScale]);
    /// @brief 衝突設定を取得する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public ParticleCollisionSettings GetCollisionSettings() => new(Invoke(ParticleSelector.GET_COLLISION_SETTINGS));
    /// @brief 衝突の方式・反応・半径・反発係数をまとめて設定する。Play 中のみ。PHYSICS を選ぶと CPU 計算になる。
    /// @param mode 衝突判定の方式。
    /// @param response 衝突したときの反応。
    /// @param radius 粒子の半径 [m]。負値は丸められる。
    /// @param bounciness 反発係数 (0 〜 1 に丸められる)。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "radius=m", "bounciness=0_to_1" }, Summary = "Validates collision mode/response together, clamps radius/bounce, and forces CPU for Physics collisions.")]
    public void SetCollision(ParticleCollisionMode mode, ParticleCollisionResponse response, float radius = 0.05f, float bounciness = 0.5f)
        => Invoke(ParticleSelector.SET_COLLISION, RuntimeComponentValue.EnumValue(mode) | (RuntimeComponentValue.EnumValue(response) << 8), [radius, bounciness]);
    /// @brief 直近のフレームで起きた衝突の数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "collisions_this_frame")]
    public int CollisionCount => Invoke(ParticleSelector.GET_COLLISION_COUNT).Int32;
    /// @brief エミッターの移動距離あたりの放出数 [個/m]。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "particles/m")]
    public float RateOverDistance { get => Invoke(ParticleSelector.GET_RATE_OVER_DISTANCE).Scalar; set => Invoke(ParticleSelector.SET_RATE_OVER_DISTANCE, values: [value]); }
    /// @brief 再生開始時に、すでに経過時間を持つ粒子を用意するか。変更すると保留中の prewarm 状態をリセットする。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Summary = "Changes prewarm and resets native pending prewarm state.")]
    public bool Prewarm { get => Invoke(ParticleSelector.GET_PREWARM).Flag; set => Invoke(ParticleSelector.SET_PREWARM, value ? 1 : 0); }
    /// @brief 子エミッターの設定を取得する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public ParticleSubEmitterSettings GetSubEmitters() => new(Invoke(ParticleSelector.GET_SUB_EMITTERS));
    /// @note VFX が設定した subtree scope を保持する。手置き Emitter だけは既存 Scene 名前解決を使う。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Sets scoped owner names for birth/death/collision sub-emitters; empty names clear individual links. VFX subtree isolation is preserved; burst count clamps to at least one.")]
    public void SetSubEmitters(string birthEmitter, string deathEmitter, string collisionEmitter, int burstCount = 1)
        => Invoke(ParticleSelector.SET_SUB_EMITTERS, burstCount, text: [birthEmitter, deathEmitter, collisionEmitter]);
    /// @brief 流れ場との結合の強さ [1/s]。従来どおり速度減衰として働く。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "1/s", Summary = "Native flow coupling; this is the retained velocity-damping proxy behavior.")]
    public float FlowCoupling { get => Invoke(ParticleSelector.GET_FLOW_COUPLING).Scalar; set => Invoke(ParticleSelector.SET_FLOW_COUPLING, values: [value]); }
    /// @brief 速度の減衰係数を設定する。FlowCoupling への書き込みと同じ。Play 中のみ。
    /// @param damping 減衰係数 [1/s]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "damping=1/s" })]
    public void SetVelocityDamping(float damping) => Invoke(ParticleSelector.SET_FLOW_COUPLING, values: [damping]);
    /// @brief 粒子の初期回転速度の範囲 [rad/s] を (X=最小, Y=最大) で返す。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "rad/s")]
    public Vector2 GetAngularVelocity() => Invoke(ParticleSelector.GET_ANGULAR_VELOCITY).Vector2;
    /// @brief 粒子の初期回転速度の範囲を設定する。Play 中のみ。
    /// @param minValue 最小値 [rad/s]。
    /// @param maxValue 最大値 [rad/s]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "minValue=rad/s", "maxValue=rad/s" })]
    public void SetAngularVelocity(float minValue, float maxValue) => Invoke(ParticleSelector.SET_ANGULAR_VELOCITY, values: [minValue, maxValue]);
    /// @brief 先頭のローカル Curl 力を読み取る。Curl 力が無ければ追加せず、強さ 0 を返す。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Summary = "Reads the first local Curl force without adding one; an absent module has strength zero.")]
    public ParticleNoiseSettings GetNoise() => new(Invoke(ParticleSelector.GET_NOISE));
    /// @brief ローカル Curl ノイズ力を設定する。無ければ作成し、あれば再利用する。Play 中のみ。
    /// @param strength 強さ [m/s]。負値は 0 に丸められる。
    /// @param frequency 空間周波数 [1/m]。0.0001 未満は 0.0001 に丸められる。
    /// @param speed 模様が流れる速さ [ノイズ座標/s]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "strength=m/s", "frequency=1/m" }, Summary = "Reuses or creates the native local Curl module; strength clamps nonnegative and frequency to at least 0.0001.")]
    public void SetNoise(float strength, float frequency = 0.5f, float speed = 1) => Invoke(ParticleSelector.SET_NOISE, values: [strength, frequency, speed]);
    /// @brief FlowField から力を受けるか。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool ReceiveFlowFields { get => Invoke(ParticleSelector.GET_RECEIVE_FLOW_FIELDS).Flag; set => Invoke(ParticleSelector.SET_RECEIVE_FLOW_FIELDS, value ? 1 : 0); }
    /// @brief 受け取る FlowField のチャンネルを選ぶビットマスク。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "uint32_bitmask")]
    public uint FlowFieldChannels { get => checked((uint)Invoke(ParticleSelector.GET_FLOW_FIELD_CHANNELS).Integer); set => Invoke(ParticleSelector.SET_FLOW_FIELD_CHANNELS, value); }
    /// @brief 実際に GPU で計算されているか。ネイティブの ParticlePass と同じ判定で、最後に解決した Material 設定も含む。最初の Material 解決より前は暫定値のことがある。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Summary = "Uses the native ParticlePass eligibility predicate including the last resolved material settings; before initial material resolution these diagnostics may be provisional.")]
    public bool IsGpuSimulated => Invoke(ParticleSelector.GET_IS_GPU_SIMULATED).Flag;
    /// @brief GPU 要求が CPU へ縮退している理由。縮退していなければ NONE。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public ParticleGpuFallbackReason GpuFallbackReason => RuntimeComponentValue.ReadEnum<ParticleGpuFallbackReason>(Invoke(ParticleSelector.GET_GPU_FALLBACK_REASON));
    /// @brief 縮退の原因になっている設定項目の名前。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string GpuFallbackField => Invoke(ParticleSelector.GET_GPU_FALLBACK_FIELD).String;
    /// @brief 縮退の理由を説明する文字列。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string GpuFallbackDescription => Invoke(ParticleSelector.GET_GPU_FALLBACK_DESCRIPTION).String;
    /// @brief 割り当て済みの Material の参照。未割り当てなら既定値の参照で、描画にはネイティブ側の代替 Material が使われる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Summary = "Returns the assigned registered Material GUID without creating metadata; empty assignment uses native fallback material.")]
    public MaterialAssetRef Material { get { string reference = Invoke(ParticleSelector.GET_MATERIAL).String; return reference.Length == 0 ? default : new MaterialAssetRef(reference); } }
    /// @brief Material を割り当てる。Play 中のみ。実在する Material の GUID を検証してから割り当てる。
    /// @param material 割り当てる Material。空の参照なら代替 Material に戻す。
    /// @return 未登録・型違い・読み込み不可なら、割り当てを変えずに false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Assigns a validated real Material GUID; empty restores fallback. Existing native material resolution applies on the next draw.", Failure = "missing_wrong_type_or_unloadable_asset_returns_false_without_assignment_changes")]
    public bool TrySetMaterial(MaterialAssetRef material) => Invoke(ParticleSelector.TRY_SET_MATERIAL, text: [material.Reference]).Flag;
}
