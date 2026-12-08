/// @file    InstancedMeshes.cs
/// @brief   Typed shared tree/detail assets and stable-ID Play-local instance changes.
/// @author  Hasegawa Jin
/// @date    2026-10-10
namespace Fbzz;

/// @brief インスタンス配置を保存した DataAsset への参照。GUID で指す。
public readonly struct InstanceSetAssetRef : IAssetReference
{
    readonly string? m_reference;
    /// @brief GUID から参照を作る。
    /// @param guid アセットの GUID。空文字やパス形式の値は ArgumentException になる。
    [ApiContract(Purity=ApiPurity.MANAGED,Call="any",Failure="empty_or_path_like_GUID_throws_ArgumentException")]
    public InstanceSetAssetRef(string guid) { m_reference=AssetReferenceGuid.Canonical(guid); }
    /// @brief 正規化した GUID。未設定なら空文字。
    [ApiContract(Purity=ApiPurity.MANAGED,Read="any")]
    public string Reference => m_reference ?? "";
    /// @brief 参照が未設定か。
    [ApiContract(Purity=ApiPurity.MANAGED,Read="any")]
    public bool IsEmpty => Reference.Length==0;
    string IAssetReference.AssetKind => "dataAsset";
}
/// @brief 同じメッシュを多数のインスタンスで描く InstancedMeshes の型付き facade。個別の変更は Play 中だけで、共有アセットと Edit のシーンは書き換えない。
public sealed class InstancedMeshes : RenderComponent
{
    internal InstancedMeshes(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.INSTANCED_MESH, token) { }
    /// @brief インスタンス描画が有効か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(InstancedMeshSelector.GET_ENABLED).Flag; set => Write(InstancedMeshSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief インスタンスが影を落とすか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool CastShadows { get => Read(InstancedMeshSelector.GET_CAST_SHADOWS).Flag; set => Write(InstancedMeshSelector.SET_CAST_SHADOWS, value ? 1 : 0); }
    /// @brief 現在のインスタンス数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int InstanceCount => Read(InstancedMeshSelector.GET_INSTANCE_COUNT).Int32;
    /// @brief 共有しているインスタンス配置アセットの参照。未設定なら空の参照。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public InstanceSetAssetRef SharedInstances
    {
        get
        {
            string reference = Read(InstancedMeshSelector.GET_SHARED_INSTANCES).String;
            return reference.Length == 0 ? default : new(reference);
        }
    }
    /// @brief 共有するインスタンス配置アセットを差し替える。
    /// @param asset 差し替え先のアセット。
    /// @return 差し替えられれば true。アセットが無い・型が違う・内容が不正なときは変更せず false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_wrong_type_or_invalid_asset_without_changes")]
    public bool TrySetSharedInstances(InstanceSetAssetRef asset) => Write(InstancedMeshSelector.TRY_SET_SHARED_INSTANCES, text: [asset.Reference]).Flag;
    /// @brief 指定したインスタンスの姿勢を設定する。Play 中だけ呼べる。
    /// @param instanceId 対象のインスタンスの ID。正の Int32 の範囲外は例外になる。
    /// @param position 所有オブジェクトのローカル座標の位置 [m]。
    /// @param eulerRadians オイラー角 [rad]。
    /// @param scale 拡縮の倍率。
    /// @return 設定できれば true。ID が無い、またはスケールが 0 なら false。非有限値は例外になる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_missing_ID_or_zero_scale;_nonfinite_or_ID_outside_positive_Int32_throws_without_changes", Coordinate = "owner_local", ParameterUnits = new[] { "position=m", "eulerRadians=rad", "scale=ratio" })]
    public bool SetTransform(uint instanceId, Vector3 position, Vector3 eulerRadians, Vector3 scale)
        => Write(InstancedMeshSelector.SET_TRANSFORM, instanceId,
            [position.X, position.Y, position.Z, eulerRadians.X, eulerRadians.Y, eulerRadians.Z, scale.X, scale.Y, scale.Z]).Flag;
    /// @brief 指定したインスタンスを取り除く。取り除いた ID は再利用されない。Play 中だけ呼べる。
    /// @param instanceId 対象のインスタンスの ID。正の Int32 の範囲外は例外になる。
    /// @return 取り除けば true。ID が無ければ false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_missing_ID;_ID_outside_positive_Int32_throws;_removed_ID_is_not_reused")]
    public bool Remove(uint instanceId) => Write(InstancedMeshSelector.REMOVE, instanceId).Flag;
    /// @brief インスタンスを追加する。Play 中だけ呼べる。
    /// @param position 所有オブジェクトのローカル座標の位置 [m]。
    /// @param eulerRadians オイラー角 [rad]。
    /// @param scale 拡縮の倍率。
    /// @return 追加したインスタンスの ID。スケールが 0、アセットが無い、または容量が足りないときは 0。非有限値は例外になる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "zero_for_zero_scale_asset_or_capacity;_nonfinite_throws", Coordinate = "owner_local", ParameterUnits = new[] { "position=m", "eulerRadians=rad", "scale=ratio" })]
    public uint Add(Vector3 position, Vector3 eulerRadians, Vector3 scale)
        => checked((uint)Write(InstancedMeshSelector.ADD, values:
            [position.X, position.Y, position.Z, eulerRadians.X, eulerRadians.Y, eulerRadians.Z, scale.X, scale.Y, scale.Z]).Integer);
    /// @brief Play 中に行った追加・削除・姿勢の変更を捨て、配置アセットの内容へ戻す。共有アセットと Edit のシーンは書き換えない。Play 中だけ呼べる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Restore authored placements without modifying the shared asset or Edit scene.")]
    public void ResetOverrides() => Write(InstancedMeshSelector.RESET_OVERRIDES);
}
