/// @file    RuntimeServices.cs
/// @brief   所有カーソル要求・終了 intent・実 Scene 遷移と Light/Particle の型付き API。
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;

namespace Fbzz;

/// @brief カーソルの移動制限。NONE は制限なし、CONFINED はウィンドウ内に閉じ込める、LOCKED は固定して非表示にする。
public enum CursorLockMode { NONE = 0, CONFINED = 1, LOCKED = 2 }
/// @brief ゲーム入力を所有するのがどちらか。HOST はホスト (Editor など)、GAME はゲーム。
public enum CursorInputOwner { HOST = 0, GAME = 1 }
/// @brief ゲームのカーソル要求が適用されていない理由。NONE は適用中。NOT_PLAYING は Play していない、RELEASED はホストが解放した、WINDOW_INACTIVE はウィンドウが非アクティブ、GAME_VIEW_UNFOCUSED はゲームビューにフォーカスが無い、PAUSED は一時停止中、HOST_OVERRIDE はホストが上書き、TARGET_UNAVAILABLE は対象が使えない、WINDOW_MOVING はウィンドウ移動中。
public enum CursorSuspendReason {
    NONE = 0, NOT_PLAYING, RELEASED, WINDOW_INACTIVE, GAME_VIEW_UNFOCUSED,
    PAUSED, HOST_OVERRIDE, TARGET_UNAVAILABLE, WINDOW_MOVING
}
/// @brief カーソルの形。DEFAULT は標準、CLICKABLE は押せる対象、GRAB は掴む、TEXT は文字入力、AIM は照準、BUSY は処理待ち。
public enum CursorShape { DEFAULT = 0, CLICKABLE = 1, GRAB = 2, TEXT = 3, AIM = 4, BUSY = 5 }
/// @brief カーソル要求の優先度の目安。値が大きいほど優先され、同じ値なら後から登録した要求が勝つ。
public enum CursorPriority { CAMERA = 0, GAMEPLAY = 100, UI = 200, MODAL = 300 }
/// @brief ライトの種類。DIRECTIONAL は平行光源、POINT は点光源、SPOT はスポット、AREA は面光源、SPHERE は球状、TUBE は管状。
public enum LightType { DIRECTIONAL = 0, POINT = 1, SPOT = 2, AREA = 3, SPHERE = 4, TUBE = 5 }

internal static class RuntimeServiceCall
{
    internal static NativeServiceResult Invoke(ScriptBinding owner, uint service, uint method, bool readOnly,
        long integer = 0, ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(owner);
        return scope.Bridge.InvokeService(scope, owner.GameObject.ObjectId, service, method, integer, values, text, null, readOnly);
    }
    /// @brief 契約 (ManagedServiceSelectors.inl) が宣言する selector を名前で呼ぶ。サービス番号・素の番号・読み取りかは selector の型と値から決まる。
    internal static NativeServiceResult Invoke<TSelector>(ScriptBinding owner, TSelector selector, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default) where TSelector : unmanaged, Enum
    {
        ManagedServiceSelectors.Describe(selector, out uint service, out uint number, out bool read);
        return Invoke(owner, service, number, read, integer, values, text);
    }
}

/// @brief アプリケーションの実行状態の読み取りと終了要求。
public sealed class ScriptApplication
{
    internal ScriptApplication(ScriptBinding owner) { m_owner = owner; }
    readonly ScriptBinding m_owner;
    /// @note Play 状態と独立。Editor 内の Play でも true。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Summary = "Reads whether the current native host is the Editor, including Editor Play sessions.")]
    public bool IsEditor => RuntimeServiceCall.Invoke(m_owner, ApplicationSelector.GET_IS_EDITOR).Flag;
    /// @note native host の構成。ゲーム DLL の条件付きコンパイルとは独立。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Summary = "True for native hosts built with assertions enabled (Debug or Development); independent of game assembly symbols.")]
    public bool IsDevelopmentBuild => RuntimeServiceCall.Invoke(m_owner, ApplicationSelector.GET_IS_DEVELOPMENT_BUILD).Flag;
    /// @brief Play セッションの最中か。一時停止中も true。
    [ApiContract(Read = "read", Summary = "Reads the current Play session state; Pause remains in Play.")]
    public bool IsPlaying => RuntimeServiceCall.Invoke(m_owner, ApplicationSelector.GET_IS_PLAYING).Flag;
    /// @brief アプリケーションのメインループが動作中か (終了要求が出ていないか)。
    [ApiContract(Read = "read")]
    public bool IsRunning => RuntimeServiceCall.Invoke(m_owner, ApplicationSelector.GET_IS_RUNNING).Flag;
    /// @note 実 window の client 幅。Game View viewport と別で、window 未作成は 0。
    [ApiContract(Read = "read", Units = "pixels", Summary = "Reads actual window client width in pixels; zero before window creation, distinct from game viewport width.")]
    public int WindowWidth => RuntimeServiceCall.Invoke(m_owner, ApplicationSelector.GET_WINDOW_WIDTH).Int32;
    /// @brief ウィンドウのクライアント領域の実際の高さ [pixel]。ゲームビューの高さとは別で、ウィンドウ作成前は 0。
    [ApiContract(Read = "read", Units = "pixels", Summary = "Reads actual window client height in pixels; zero before window creation, distinct from game viewport height.")]
    public int WindowHeight => RuntimeServiceCall.Invoke(m_owner, ApplicationSelector.GET_WINDOW_HEIGHT).Int32;
    /// @note callback 中に Scene を破棄しない。Editor は次 frame に Play を停止、Standalone は終了要求を保持する。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "edit_or_connect_scope_throws", Summary = "Requests deferred Play stop in Editor or application exit in standalone; never closes the Editor window.")]
    public void Quit() => RuntimeServiceCall.Invoke(m_owner, ApplicationSelector.QUIT);
}

/// @brief カーソルの表示・移動制限・形の読み取りと、ゲームからの要求の登録。要求は Push で登録し、優先度の高い要求が勝つ。
public sealed class ScriptCursor
{
    internal ScriptCursor(ScriptBinding owner) { m_owner = owner; }
    readonly ScriptBinding m_owner;
    [ApiContract(Read = "read")]
    /// @note Compatibility alias for RequestedVisible; this is game intent, not effective OS visibility.
    public bool Visible => RuntimeServiceCall.Invoke(m_owner, CursorSelector.GET_REQUESTED_VISIBLE).Flag;
    [ApiContract(Read = "read")]
    /// @note Compatibility alias for RequestedLockMode.
    public CursorLockMode LockMode => (CursorLockMode)RuntimeServiceCall.Invoke(m_owner, CursorSelector.GET_REQUESTED_LOCK_MODE).Int32;
    /// @brief ゲームが要求している表示状態。LOCKED のときは実際の表示 (EffectiveVisible) が false でも true のままになる。
    [ApiContract(Read = "read", Summary = "Winning requested visibility; Locked can make EffectiveVisible false while this remains true.")]
    public bool RequestedVisible => Visible;
    /// @brief ゲームが要求している移動制限。ホストが解放しても設定は残る。
    [ApiContract(Read = "read", Summary = "Winning movement restriction requested by the game; host release preserves this setting.")]
    public CursorLockMode RequestedLockMode => LockMode;
    /// @see https://docs.unity3d.com/ScriptReference/Cursor-lockState.html Locked implies effective hidden visibility.
    [ApiContract(Read = "read", Summary = "Host-applied visibility, including lock, focus and Editor release constraints.")]
    public bool EffectiveVisible => RuntimeServiceCall.Invoke(m_owner, CursorSelector.GET_EFFECTIVE_VISIBLE).Flag;
    /// @brief ホストが実際に適用している移動制限。
    [ApiContract(Read = "read")]
    public CursorLockMode EffectiveLockMode => (CursorLockMode)RuntimeServiceCall.Invoke(m_owner, CursorSelector.GET_EFFECTIVE_LOCK_MODE).Int32;
    /// @brief ゲームの入力を所有するのがホストかゲームか。ポインターの表示や移動とは独立。
    [ApiContract(Read = "read", Summary = "Game or host owns gameplay input; independent of pointer visibility and movement.")]
    public CursorInputOwner InputOwner => (CursorInputOwner)RuntimeServiceCall.Invoke(m_owner, CursorSelector.GET_INPUT_OWNER).Int32;
    /// @brief ゲームの要求が適用されていない理由。適用中なら NONE。
    [ApiContract(Read = "read")]
    public CursorSuspendReason SuspendedReason => (CursorSuspendReason)RuntimeServiceCall.Invoke(m_owner, CursorSelector.GET_SUSPENDED_REASON).Int32;
    /// @brief ゲームのウィンドウがアクティブか。
    [ApiContract(Read = "read")]
    public bool WindowActive => RuntimeServiceCall.Invoke(m_owner, CursorSelector.GET_WINDOW_ACTIVE).Flag;
    /// @brief 現在のカーソルの形。
    [ApiContract(Read = "read")]
    public CursorShape Shape => (CursorShape)RuntimeServiceCall.Invoke(m_owner, CursorSelector.GET_SHAPE).Int32;
    /// @note 同じ priority なら後勝ち。disable/fault/destroy/reload/Scene 変更で native owner cleanup が解除する。
    [ApiContract(RunModes = new[] { "Play" }, Call = "subscription", Summary = "Registers a Play cursor request owned by this Script lifetime; Connect may register it. Equal priority uses last-pushed order.", Failure = "edit_or_inactive_owner_or_invalid_policy_throws")]
    public CursorRequest Push(CursorLockMode lockMode, bool visible, int priority = (int)CursorPriority.GAMEPLAY)
    {
        ValidateMode(lockMode);
        NativeServiceResult result = RuntimeServiceCall.Invoke(m_owner, CursorSelector.PUSH_REQUEST, checked((long)m_owner.OwnerId), values: [(float)lockMode, visible ? 1f : 0f], text: [priority.ToString(System.Globalization.CultureInfo.InvariantCulture)]);
        if (result.Integer <= 0) throw new InvalidOperationException("Cursor request returned an invalid lifetime token.");
        return new(m_owner, result.Integer);
    }
    internal static void ValidateMode(CursorLockMode mode)
    { if ((uint)mode > 2) throw new ArgumentOutOfRangeException(nameof(mode)); }
}

/// @note 非所有 request handle。Dispose は現在の同期 callback 内で行い、finalizer から Engine を呼ばない。
public sealed class CursorRequest : IDisposable
{
    internal CursorRequest(ScriptBinding owner, long token) { m_owner = owner; m_token = token; }
    readonly ScriptBinding m_owner;
    long m_token;
    bool HasCurrentOwner()
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        return m_owner.Active && m_owner.Generation == scope.Generation && m_owner.GameObject.SceneLifetime == scope.SceneLifetime;
    }
    /// @brief この要求がまだ有効か。解放済み、所有者の失効、別シーンでは false。
    [ApiContract(Read = "read", Failure = "false_for_released_or_expired_owner; invalid_callback_scope_throws")]
    public bool IsActive => m_token != 0 && HasCurrentOwner() && Invoke(CursorSelector.IS_REQUEST_ACTIVE).Flag;
    /// @return 失効していれば false。順序と priority は保持して policy だけ変更する。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_released_or_expired_request; edit_or_connect_scope_throws")]
    public bool Set(CursorLockMode lockMode, bool visible)
    {
        ScriptCursor.ValidateMode(lockMode);
        return m_token != 0 && HasCurrentOwner() && Invoke(CursorSelector.UPDATE_REQUEST, [(float)lockMode, visible ? 1f : 0f]).Flag;
    }
    /// @brief 要求を解放する。Play 中のみ。
    /// @return 解放できたら true。解放済みや失効していれば false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_released_or_expired_request; invalid_callback_scope_throws")]
    public bool Release()
    {
        if (m_token == 0) return false;
        bool released = HasCurrentOwner() && Invoke(CursorSelector.RELEASE_REQUEST).Flag;
        m_token = 0;
        return released;
    }
    /// @brief Release と同じ。Play 中の同期 callback 内で呼ぶ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Dispose() => Release();
    NativeServiceResult Invoke(CursorSelector selector, ReadOnlySpan<float> values = default)
        => RuntimeServiceCall.Invoke(m_owner, selector, m_token, values,
            [m_owner.OwnerId.ToString(System.Globalization.CultureInfo.InvariantCulture)]);
}

/// @brief Scene サービスのうち、Terrain の問い合わせとシーン読み込みの拡張。
public sealed partial class ScriptScene
{
    /// @return Nearest upward-facing floor below reference across active Terrain. False returns default outputs.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", ParameterUnits = new[] { "reference=m", "maxDistance=m" }, ParameterCoordinates = new[] { "reference=world" }, Failure = "false_and_default_for_miss_or_invalid_numeric_arguments; invalid_scope_throws", Summary = "Finds the nearest upward-facing floor below reference Y, including cave floors, without Physics initialization.")]
    public bool TryGetTerrainFloorAt(Vector3 reference, float maxDistance, out Vector3 position, out Vector3 normal)
        => TryGetTerrainSurface(SceneSelector.TRY_GET_TERRAIN_FLOOR_AT, reference, maxDistance, out position, out normal);
    /// @return Nearest downward-facing ceiling above reference across active Terrain. False returns default outputs.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", ParameterUnits = new[] { "reference=m", "maxDistance=m" }, ParameterCoordinates = new[] { "reference=world" }, Failure = "false_and_default_for_miss_or_invalid_numeric_arguments; invalid_scope_throws", Summary = "Finds the nearest downward-facing ceiling above reference Y, including cave roofs, without Physics initialization.")]
    public bool TryGetTerrainCeilingAt(Vector3 reference, float maxDistance, out Vector3 position, out Vector3 normal)
        => TryGetTerrainSurface(SceneSelector.TRY_GET_TERRAIN_CEILING_AT, reference, maxDistance, out position, out normal);
    bool TryGetTerrainSurface(SceneSelector selector, Vector3 reference, float maxDistance, out Vector3 position, out Vector3 normal)
    {
        ScriptApiRuntime.RequireScope(m_owner);
        position = normal = default;
        if (!reference.IsFinite || !float.IsFinite(maxDistance) || maxDistance < 0) return false;
        NativeServiceResult result = RuntimeServiceCall.Invoke(m_owner, selector,
            values: [reference.X, reference.Y, reference.Z, maxDistance]);
        if (!result.Flag) { if (result.ValueCount != 0) throw new InvalidOperationException("Invalid Terrain miss response."); return false; }
        if (result.ValueCount != 6) throw new InvalidOperationException("Invalid Terrain surface response.");
        position = new(result.Value(0), result.Value(1), result.Value(2));
        normal = new(result.Value(3), result.Value(4), result.Value(5));
        return true;
    }
    /// @note 実 SceneManager の登録名。外部 Scene を bind している間は空。
    [ApiContract(Read = "read", Summary = "Reads the active registered SceneManager name; external scene bindings return empty.")]
    public string RegisteredName => RuntimeServiceCall.Invoke(m_owner, SceneSelector.GET_REGISTERED_NAME).String;
    /// @return queue 受付なら true、未登録名なら false。factory 完了とは区別する。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_unknown_registered_name; edit_or_connect_scope_or_unbound_manager_throws", Summary = "Queues a registered scene for the next frame; the current callback retains its current scene.")]
    public bool TryLoadRegistered(string name)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        if (name.Contains('\0')) throw new ArgumentException("Scene names cannot contain NUL.", nameof(name));
        return RuntimeServiceCall.Invoke(m_owner, SceneSelector.TRY_LOAD_REGISTERED, text: [name]).Flag;
    }
}

/// @brief Light Component の型付き facade。
public sealed class Light : NativeComponent
{
    internal Light(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.LIGHT, lifetimeToken) { }
    /// @note native LightComponent の型別 authoring 単位。lux / lumen への変換を行わない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Write = "live", Units = "native_type_relative_intensity")]
    public float Intensity
    {
        get => Invoke(LightSelector.GET_INTENSITY).Scalar;
        set
        {
            Nonnegative(value);
            Invoke(LightSelector.SET_INTENSITY, values: [value]);
        }
    }
    /// @brief ライトの色。線形 RGB で、各成分は有限かつ非負。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Write = "live", Units = "linear_rgb")]
    public Vector3 Color
    {
        get => Invoke(LightSelector.GET_COLOR).Vector3;
        set
        {
            if (!value.IsFinite || value.X < 0 || value.Y < 0 || value.Z < 0)
                throw new ArgumentOutOfRangeException(nameof(value));
            Invoke(LightSelector.SET_COLOR, values: [value.X, value.Y, value.Z]);
        }
    }
    /// @brief ライトの種類。範囲外の値は ArgumentOutOfRangeException。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Write = "live")]
    public LightType Type
    {
        get => (LightType)Invoke(LightSelector.GET_TYPE).Int32;
        set
        {
            if ((uint)value > 5)
                throw new ArgumentOutOfRangeException(nameof(value));
            Invoke(LightSelector.SET_TYPE, (long)value);
        }
    }
    /// @brief ライトの届く距離 [m]。有限かつ非負。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Write = "live", Units = "m")]
    public float Range
    {
        get => Invoke(LightSelector.GET_RANGE).Scalar;
        set
        {
            Nonnegative(value);
            Invoke(LightSelector.SET_RANGE, values: [value]);
        }
    }
    /// @brief スポットライトの内側の角度 [deg]。SetSpotAngles で変更する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Units = "degrees")]
    public float InnerCone => Invoke(LightSelector.GET_INNER_CONE).Scalar;
    /// @brief スポットライトの外側の角度 [deg]。SetSpotAngles で変更する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Units = "degrees")]
    public float OuterCone => Invoke(LightSelector.GET_OUTER_CONE).Scalar;
    /// @brief ライトが有効か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Write = "live")]
    public bool Enabled { get => Invoke(LightSelector.GET_ENABLED).Flag; set => Invoke(LightSelector.SET_ENABLED, value ? 1 : 0); }
    /// @note 有限な 0 &lt;= inner &lt;= outer &lt;= 180 の全件検証後に変更する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "inner=degrees", "outer=degrees" })]
    public void SetSpotAngles(float inner, float outer)
    {
        if (!float.IsFinite(inner) || !float.IsFinite(outer) || inner < 0 || inner > outer || outer > 180)
            throw new ArgumentOutOfRangeException(nameof(inner));
        Invoke(LightSelector.SET_SPOT_ANGLES, values: [inner, outer]);
    }
    static void Nonnegative(float value)
    {
        if (!float.IsFinite(value) || value < 0)
            throw new ArgumentOutOfRangeException(nameof(value));
    }
}

/// @brief ParticleSystem Component の再生・発生量の基本操作。形状や衝突などの設定は ParticleServices.cs にある。
public sealed partial class ParticleSystem : NativeComponent
{
    internal ParticleSystem(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.PARTICLE_SYSTEM, lifetimeToken) { }
    /// @brief Component が有効か。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, ReadRunModes = new[] { "Edit", "Play" }, WriteRunModes = new[] { "Play" }, Read = "read", Write = "live", Summary = "Component enabled state, independent of playback. Changes require Play.")]
    public bool Enabled { get => Invoke(ParticleSelector.GET_ENABLED).Flag; set => Invoke(ParticleSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief パーティクルが再生中か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read")]
    public bool IsPlaying => Invoke(ParticleSelector.GET_IS_PLAYING).Flag;
    /// @note GPU simulation は CPU 粒子列を持たないため 0。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Units = "particles", Summary = "Live CPU particle count; GPU simulation reports zero.")]
    public int ParticleCount => Invoke(ParticleSelector.GET_PARTICLE_COUNT).Int32;
    /// @brief 1 秒あたりの粒子の発生数 [個/s]。有限かつ非負。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, ReadRunModes = new[] { "Edit", "Play" }, WriteRunModes = new[] { "Play" }, Read = "read", Write = "live", Units = "particles/s")]
    public float EmissionRate
    {
        get => Invoke(ParticleSelector.GET_EMISSION_RATE).Scalar;
        set
        {
            Nonnegative(value);
            Invoke(ParticleSelector.SET_EMISSION_RATE, values: [value]);
        }
    }
    /// @brief 粒子の寿命 [s]。0.01 未満は ArgumentOutOfRangeException。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, ReadRunModes = new[] { "Edit", "Play" }, WriteRunModes = new[] { "Play" }, Read = "read", Write = "live", Units = "s")]
    public float Lifetime
    {
        get => Invoke(ParticleSelector.GET_LIFETIME).Scalar;
        set
        {
            if (!float.IsFinite(value) || value < 0.01f)
                throw new ArgumentOutOfRangeException(nameof(value));
            Invoke(ParticleSelector.SET_LIFETIME, values: [value]);
        }
    }
    /// @brief 再生の経過時間 [s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Units = "s")]
    public float PlaybackTime => Invoke(ParticleSelector.GET_PLAYBACK_TIME).Scalar;
    /// @brief 再生を始める。Play 中のみ。
    /// @param restart true なら既存の粒子と再生状態をリセットしてから始める。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Starts playback in Play; restart resets existing particles and playback state.")]
    public void Play(bool restart = true) => Invoke(ParticleSelector.PLAY, restart ? 1 : 0);
    /// @brief 発生を止める。Play 中のみ。
    /// @param clear true なら既存の粒子も消す。false なら寿命が尽きるまで残る。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Stops emission in Play; clear=false keeps existing particles alive.")]
    public void Stop(bool clear = false) => Invoke(ParticleSelector.STOP, clear ? 1 : 0);
    /// @brief 指定した数の粒子を一度に発生させる。Play 中のみ。
    /// @param count 発生させる粒子の数。負値は ArgumentOutOfRangeException。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "count=particles" }, Failure = "negative_count_or_pending_count_overflow_throws_without_changes")]
    public void Burst(int count)
    {
        if (count < 0)
            throw new ArgumentOutOfRangeException(nameof(count));
        Invoke(ParticleSelector.BURST, count);
    }
    /// @brief 既存の粒子と発生の蓄積を消す。再生の有効状態は変えない。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Clears existing particles and accumulation in Play without changing playback enabled state.")]
    public void Clear() => Invoke(ParticleSelector.CLEAR);
    static void Nonnegative(float value)
    {
        if (!float.IsFinite(value) || value < 0)
            throw new ArgumentOutOfRangeException(nameof(value));
    }
}
