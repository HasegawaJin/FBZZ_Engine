/// @file    AssetLeases.cs
/// @brief   実Scriptが所有するasync利用権と、別所有のSceneManager先読み状態。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
using System.Collections.Generic;
using System.Globalization;
namespace Fbzz;

/// @brief 非同期のアセット読み込みの現在の状態をまとめた読み取り用の値。
public readonly struct AssetLoadStatus
{
    /// @brief AssetLoadStatus を作る。
    /// @param state 読み込みの段階。定義外の値は例外になる。
    /// @param error 失敗の理由。定義外の値は例外になる。
    /// @param publishedRevision 公開済みのリビジョン番号。
    /// @param updateFailed 更新に失敗したか。
    /// @param residentQuality 常駐している品質 (0 から 255)。
    /// @param desiredQuality 要求している品質 (0 から 255)。
    /// @param residentBytes 常駐しているバイト数。
    /// @param diagnostic 診断メッセージ。null は例外になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "unknown_state_error_or_quality_throws; null_diagnostic_throws")]
    public AssetLoadStatus(AssetLoadState state, AssetLoadError error, uint publishedRevision, bool updateFailed,
        int residentQuality, int desiredQuality, ulong residentBytes, string diagnostic)
    {
        if ((uint)state > 8 || (uint)error > 8 || (uint)residentQuality > 255 || (uint)desiredQuality > 255)
            throw new ArgumentOutOfRangeException(nameof(state));
        ArgumentNullException.ThrowIfNull(diagnostic);
        State = state; Error = error; PublishedRevision = publishedRevision; UpdateFailed = updateFailed;
        ResidentQuality = residentQuality; DesiredQuality = desiredQuality; ResidentBytes = residentBytes; Diagnostic = diagnostic;
    }
    /// @brief 読み込みの段階。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public AssetLoadState State { get; }
    /// @brief 失敗したときの理由。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public AssetLoadError Error { get; }
    /// @brief 公開済みのアセットのリビジョン番号。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public uint PublishedRevision { get; }
    /// @brief 更新に失敗したか。READY と同時に true になることがあり、その場合は以前に公開したアセットを引き続き使える。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public bool UpdateFailed { get; }
    /// @brief 常駐している品質 (0 から 255)。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int ResidentQuality { get; }
    /// @brief 要求している品質 (0 から 255)。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int DesiredQuality { get; }
    /// @brief 常駐しているアセットのバイト数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "bytes")]
    public ulong ResidentBytes { get; }
    /// @brief 診断メッセージ。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public string Diagnostic { get; }
}
/// @brief 非同期に読み込んだアセットを保持するハンドル。保存されない。所有する Script の無効化・失敗・破棄・リロードで、ネイティブ側の保持が解放され、ハンドルも失効する。
/// @note 非保存handle。disable/fault/requirementsBlocked/destroy/reloadでnative解放とmanaged失効を行う。completion callbackは持たない。
public sealed class AssetLease : IDisposable
{
    readonly ScriptBinding m_owner;
    readonly ulong m_token, m_generation, m_instance, m_object, m_scene;
    bool m_released;
    internal AssetLease(ScriptBinding owner, ulong token)
    { m_owner = owner; m_token = token; m_generation = owner.Generation; m_instance = owner.InstanceId; m_object = owner.GameObject.ObjectId; m_scene = owner.GameObject.SceneLifetime; }
    NativeServiceResult Call(AssetsSelector selector, ReadOnlySpan<string> text = default)
    {
        ScriptExecutionScope scope = ScriptAssets.OwnerScope(m_owner);
        if (scope.Generation != m_generation || scope.InstanceId != m_instance || scope.SceneLifetime != m_scene || m_owner.GameObject.ObjectId != m_object)
            throw new InvalidOperationException("Asset lease owner generation or Scene has expired.");
        return ScriptAssets.Invoke(scope, m_object, selector, unchecked((long)m_token), [], text);
    }
    /// @brief 解放済み、または所有する Script が無効になっているか。ネイティブへの問い合わせはしない。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Summary = "Reports local release or retired Script binding; performs no native query.")]
    public bool IsReleased => m_released || !m_owner.Active;
    /// @brief 読み込みの現在の状態。解放済みなら段階が NONE の値を返す。Play 中だけ読める。
    [ApiContract(RunModes = new[] { "Play" }, Read = "read", Failure = "released_or_retired_returns_none; malformed_reply_or_wrong_scope_throws", Summary = "Reads the actual async lease. UpdateFailed can coexist with READY while the previously published asset remains usable.")]
    public AssetLoadStatus Status => IsReleased ? new(AssetLoadState.NONE, AssetLoadError.NONE, 0, false, 0, 0, 0, "released") : ParseStatus(Call(AssetsSelector.GET_LEASE_STATUS));
    /// @brief 読み込みが完了し、使える状態か。Play 中だけ読める。
    [ApiContract(RunModes = new[] { "Play" }, Read = "read")]
    public bool IsReady => !IsReleased && Status.State == AssetLoadState.READY;
    /// @brief 読み込みが失敗したか。Play 中だけ読める。
    [ApiContract(RunModes = new[] { "Play" }, Read = "read")]
    public bool IsFailed => !IsReleased && Status.State == AssetLoadState.FAILED;
    /// @brief 失敗した読み込みをやり直す。Play 中だけ呼べる。
    /// @return 受け付けられれば true。解放済みなら false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "released_returns_false; wrong_scope_throws")]
    public bool Retry() => !IsReleased && Call(AssetsSelector.RETRY_LEASE).Flag;
    /// @brief 要求する品質を変更する。Play 中だけ呼べる。
    /// @param quality 品質 (0 から 255)。範囲外や解放済みのハンドルは何も変えずに例外になる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "quality=quality_0_to_255" }, Failure = "released_or_invalid_quality_throws_without_changes")]
    public void SetQuality(int quality)
    {
        if ((uint)quality > 255) throw new ArgumentOutOfRangeException(nameof(quality));
        if (IsReleased) throw new ObjectDisposedException(nameof(AssetLease));
        Call(AssetsSelector.SET_LEASE_QUALITY, [quality.ToString(CultureInfo.InvariantCulture)]);
    }
    /// @brief アセットの保持を解放する。Play 中だけ呼べる。
    /// @return 既解放/世代退役はfalse。自動解放後のOnDestroyでもnative authorityを要求しない。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "released_or_retired_returns_false_without_native_call; active_lease_requires_own_live_callback")]
    public bool Release()
    {
        if (IsReleased) { m_released = true; return false; }
        bool released = Call(AssetsSelector.RELEASE_LEASE).Flag;
        Invalidate();
        return released;
    }
    /// @brief Release と同じ。自動解放の後に OnDestroy から呼んでも問題ない。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "idempotent_after_auto_cleanup_in_OnDestroy; active_lease_requires_own_live_callback")]
    public void Dispose() => Release();
    internal void Invalidate() { m_released = true; m_owner.Assets.Remove(this); }
    internal static uint Unsigned(string? text)
    { ulong value = Wide(text); return value <= uint.MaxValue ? (uint)value : throw new InvalidOperationException("Asset count exceeds UInt32."); }
    static ulong Wide(string? text)
    {
        if (string.IsNullOrEmpty(text) || (text.Length > 1 && text[0] == '0') || !ulong.TryParse(text, NumberStyles.None, CultureInfo.InvariantCulture, out ulong value))
            throw new InvalidOperationException("Invalid canonical asset unsigned count.");
        return value;
    }
    static int Integral(float value, int maximum)
    {
        if (!float.IsFinite(value) || value < 0 || value > maximum || value != MathF.Truncate(value))
            throw new InvalidOperationException("Invalid asset state, error, boolean or quality.");
        return (int)value;
    }
    internal static AssetLoadStatus ParseStatus(NativeServiceResult result)
    {
        if (result.ValueCount != 5 || result.Text is null || result.Text.Length != 2 || result.Text[1] is null || result.GameObject is not null
            || result.Integer < 0 || (ulong)result.Integer > uint.MaxValue) throw new InvalidOperationException("Invalid asset status reply.");
        return new((AssetLoadState)Integral(result.Value(0), 8), (AssetLoadError)Integral(result.Value(1), 8), (uint)result.Integer,
            Integral(result.Value(2), 1) != 0, Integral(result.Value(3), 255), Integral(result.Value(4), 255), Wide(result.Text[0]), result.Text[1]);
    }
}
/// @brief Script からアセットの非同期読み込みと、シーンの先読みを要求する入口。
public sealed class ScriptAssets
{
    readonly ScriptBinding m_owner;
    readonly HashSet<AssetLease> m_owned = [];
    internal ScriptAssets(ScriptBinding owner) { m_owner = owner; }
    internal static ScriptExecutionScope OwnerScope(ScriptBinding owner)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(owner);
        if (scope.InstanceId != owner.InstanceId || scope.OwnerId != owner.OwnerId)
            throw new InvalidOperationException("Asset requests and leases belong to the actual calling Script.");
        return scope;
    }
    /// @brief テクスチャの非同期読み込みを要求し、呼び出した Script が所有するハンドルを返す。同期的には読み込まない。Play 中だけ呼べる。
    /// @param reference テクスチャアセットの参照。空の参照は例外になる。
    /// @param prefetch true なら先読みとして要求する。
    /// @return ハンドル。アセットが無い・種類が違う・受け付けられないときは null。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "missing_wrong_type_or_unadmitted_returns_null; wrong_caller_scope_or_empty_reference_throws", Summary = "Acquires a real async Texture lease owned by the exact calling Script; does not synchronously load.")]
    public AssetLease? Request(TextureAssetRef reference, bool prefetch = false) => Request(reference.Reference, 0, prefetch);
    /// @brief マテリアルの非同期読み込みを要求し、呼び出した Script が所有するハンドルを返す。Play 中だけ呼べる。
    /// @param reference マテリアルアセットの参照。空の参照は例外になる。
    /// @param prefetch true なら先読みとして要求する。
    /// @return ハンドル。アセットが無い・種類が違う・受け付けられないときは null。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "missing_wrong_type_or_unadmitted_returns_null; wrong_caller_scope_or_empty_reference_throws")]
    public AssetLease? Request(MaterialAssetRef reference, bool prefetch = false) => Request(reference.Reference, 1, prefetch);
    /// @brief モデルの非同期読み込みを要求し、呼び出した Script が所有するハンドルを返す。Play 中だけ呼べる。
    /// @param guidReference モデルアセットの GUID (guid: 形式でもよい)。ファイルパスは拒否される。
    /// @param prefetch true なら先読みとして要求する。
    /// @return ハンドル。アセットが無い・種類が違う・受け付けられないときは null。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterHelp = new[] { "guidReference=Model asset GUID or guid: reference; file paths are rejected." }, Failure = "missing_wrong_type_or_unadmitted_returns_null; invalid_GUID_or_scope_throws")]
    public AssetLease? RequestModel(string guidReference, bool prefetch = false) => Request(AssetReferenceGuid.Canonical(guidReference), 2, prefetch);
    AssetLease? Request(string reference, int kind, bool prefetch)
    {
        ScriptExecutionScope scope = OwnerScope(m_owner);
        if (string.IsNullOrWhiteSpace(reference) || !reference.StartsWith("guid:", StringComparison.Ordinal) || reference.Contains('\0')) throw new ArgumentException("An asset GUID reference is required.", nameof(reference));
        NativeServiceResult result = Invoke(scope, m_owner.GameObject.ObjectId, AssetsSelector.REQUEST_LEASE, kind, [prefetch ? 1 : 0], [reference]);
        if (result.ValueCount != 0 || result.Text is null || result.Text.Length != 0 || result.GameObject is not null) throw new InvalidOperationException("Invalid asset request reply.");
        if (result.Integer == 0) return null;
        AssetLease lease = new(m_owner, unchecked((ulong)result.Integer)); m_owned.Add(lease); return lease;
    }
    /// @brief 登録済みのシーンファイルの先読みを SceneManager に要求する。シーンは切り替えない。先読みしたデータは取消し・停止・終了まで SceneManager が保持する。Play 中だけ呼べる。
    /// @param name シーン名。null や空文字は例外になる。
    /// @return 要求できれば true。未知のシーンやファイルではないシーンは false。
    /// @note この先読みbundleはSceneManagerが所有する。Script leaseの破棄では他者と共有するbundleを取消しない。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "unknown_or_nonfile_scene_returns_false; unbound_manager_or_wrong_scope_throws", Summary = "Requests real registered-file SceneManager prefetch; never switches scenes. SceneManager owns the shared bundle until cancellation, Stop or shutdown.")]
    public bool PrefetchScene(string name) { ArgumentException.ThrowIfNullOrEmpty(name); return Invoke(AssetsSelector.PREFETCH_SCENE, name).Flag; }
    /// @brief シーンの先読みの進み具合を返す。READY と FAILED になったものの割合。Play 中だけ呼べる。
    /// @param name シーン名。null や空文字は例外になる。
    /// @return 0 から 1 の割合。未知のシーンや空のものは 0。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Units = "fraction_0_to_1", Summary = "Returns the native SceneManager READY plus FAILED fraction; unknown or empty bundles report zero.")]
    public float GetScenePrefetchProgress(string name)
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        NativeServiceResult result = Invoke(AssetsSelector.GET_SCENE_PREFETCH_PROGRESS, name);
        if (result.ValueCount != 1 || result.Text is null || result.Text.Length != 0 || result.GameObject is not null
            || !float.IsFinite(result.Value(0)) || result.Value(0) < 0 || result.Value(0) > 1)
            throw new InvalidOperationException("Invalid Scene prefetch progress reply.");
        return result.Value(0);
    }
    NativeServiceResult Invoke(AssetsSelector selector, string name)
    {
        ScriptExecutionScope scope = OwnerScope(m_owner);
        return Invoke(scope, m_owner.GameObject.ObjectId, selector, 0, [], [name]);
    }
    /// @brief 契約 (ManagedServiceSelectors.inl) の selector を名前で呼ぶ。サービス番号・素の番号・読み取りかは selector から決まる。
    internal static NativeServiceResult Invoke(ScriptExecutionScope scope, ulong objectId, AssetsSelector selector, long integer,
        ReadOnlySpan<float> values, ReadOnlySpan<string> text)
    {
        ManagedServiceSelectors.Describe(selector, out uint service, out uint number, out bool read);
        return scope.Bridge.InvokeService(scope, objectId, service, number, integer, values, text, null, read);
    }
    internal void Remove(AssetLease value) => m_owned.Remove(value);
    internal void InvalidateOwned()
    { foreach (AssetLease lease in new List<AssetLease>(m_owned)) lease.Invalidate(); m_owned.Clear(); }
}
