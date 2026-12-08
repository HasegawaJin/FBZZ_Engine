/// @file    Material.cs
/// @brief   明示スロットへの型付き runtime override と共有 GUID 参照。
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;
using System.Globalization;

namespace Fbzz;
/// @brief マテリアルのブレンド方式。OPAQUE は不透明、ALPHA は通常のアルファ合成、ADDITIVE は加算合成、PREMULTIPLIED はプリマルチプライドアルファ合成。
public enum MaterialBlendMode { OPAQUE = 0, ALPHA = 1, ADDITIVE = 2, PREMULTIPLIED = 3 }

/// @brief オブジェクトのマテリアルを実行時に上書きする Material の型付き facade。スロットはサブメッシュ単位で、呼び出しごとに番号で指定する。共有のマテリアルアセットは書き換えず、スロットごとの上書き (override) として持つ。
/// @note Component birth を保持する。slot は各呼出し時の番号で、slot 自体の永続 handle は提供しない。
public sealed class Material : NativeComponent
{
    internal Material(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.MATERIAL, lifetimeToken) { }
    /// @brief マテリアルのスロット数 (サブメッシュ数)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Units = "submesh_slots")]
    public int SlotCount => Call(MaterialSelector.GET_SLOT_COUNT).Int32;
    /// @brief マテリアルの描画が有効か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "read", Write = "live")]
    public bool Enabled { get => Call(MaterialSelector.GET_ENABLED).Flag; set => Call(MaterialSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief スロットが描画対象か。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @return 描画されるなら true。スロット番号が範囲外のときは例外になる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "invalid_slot_or_expired_component_throws; no_slot_zero_fallback")]
    public bool IsSlotVisible(int slot) => Call(MaterialSelector.IS_SLOT_VISIBLE, Slot(slot)).Flag;
    /// @brief スロットを描画対象にするか切り替える。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param visible false で描画しない。範囲外のスロット番号は何も変えずに例外になる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "invalid_slot_or_expired_component_throws_without_changes")]
    public void SetSlotVisible(int slot, bool visible) => Call(MaterialSelector.SET_SLOT_VISIBLE, Slot(slot), [visible ? 1f : 0f]);
    /// @brief スロットのマテリアルが指定のプロパティを持つか。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @return 持っていれば true。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read")]
    public bool HasProperty(int slot, string property) => PropertyCall(MaterialSelector.HAS_PROPERTY, slot, property).Flag;
    /// @brief スロットのプロパティを float として読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った値。失敗時は 0。
    /// @return 読めれば true。プロパティが無い・型が違う・リフレクションが使えないときは false。
    /// @note TryGet は false で out を既定値へ設定する。TrySet の false は material を変更しない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_zero_out_for_missing_property_or_unavailable_reflection_or_type_mismatch")]
    public bool TryGetFloat(int slot, string property, out float value)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_FLOAT, slot, property); value = result.Flag ? result.Scalar : 0f; return result.Flag; }
    /// @brief スロットのプロパティを float で上書きする。共有のマテリアルアセットは書き換えない。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する値。
    /// @return 設定できれば true。エンジンがプロパティを受け付けなければ何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_native_property_rejection_without_changes; invalid_input_or_scope_throws")]
    public bool TrySetFloat(int slot, string property, float value) => PropertyCall(MaterialSelector.TRY_SET_FLOAT, slot, property, [value]).Flag;
    /// @brief スロットのプロパティを int として読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った値。失敗時は 0。
    /// @return 読めれば true。プロパティが無い・型が違う・リフレクションが使えないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_zero_out_for_missing_property_or_unavailable_reflection_or_type_mismatch")]
    public bool TryGetInt(int slot, string property, out int value)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_INT, slot, property); bool ok = result.Scalar == 1f; value = ok ? result.Int32 : 0; return ok; }
    /// @brief スロットのプロパティを int で上書きする。共有のマテリアルアセットは書き換えない。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する値。
    /// @return 設定できれば true。エンジンがプロパティを受け付けなければ何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_native_property_rejection_without_changes")]
    public bool TrySetInt(int slot, string property, int value) => PropertyCall(MaterialSelector.TRY_SET_INT, slot, property, text: [property, value.ToString(CultureInfo.InvariantCulture)]).Flag;
    /// @brief スロットのプロパティを uint として読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った値。失敗時は 0。
    /// @return 読めれば true。プロパティが無い・型が違う・リフレクションが使えないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_zero_out_for_missing_property_or_unavailable_reflection_or_type_mismatch")]
    public bool TryGetUInt(int slot, string property, out uint value)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_UINT, slot, property); bool ok = result.Scalar == 1f; value = ok ? checked((uint)result.Integer) : 0; return ok; }
    /// @brief スロットのプロパティを uint で上書きする。共有のマテリアルアセットは書き換えない。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する値。
    /// @return 設定できれば true。エンジンがプロパティを受け付けなければ何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_native_property_rejection_without_changes")]
    public bool TrySetUInt(int slot, string property, uint value) => PropertyCall(MaterialSelector.TRY_SET_UINT, slot, property, text: [property, value.ToString(CultureInfo.InvariantCulture)]).Flag;
    /// @brief スロットのプロパティを bool として読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った値。失敗時は false。
    /// @return 読めれば true。プロパティが無い・型が違う・リフレクションが使えないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_false_out_for_missing_property_or_unavailable_reflection_or_type_mismatch")]
    public bool TryGetBool(int slot, string property, out bool value)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_BOOL, slot, property); value = result.Flag && result.Scalar != 0f; return result.Flag; }
    /// @brief スロットのプロパティを bool で上書きする。共有のマテリアルアセットは書き換えない。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する値。
    /// @return 設定できれば true。エンジンがプロパティを受け付けなければ何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_native_property_rejection_without_changes")]
    public bool TrySetBool(int slot, string property, bool value) => PropertyCall(MaterialSelector.TRY_SET_BOOL, slot, property, [value ? 1f : 0f]).Flag;
    /// @brief スロットのプロパティを Vector2 として読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った値。失敗時は 0。
    /// @return 読めれば true。プロパティが無い・型が違う・リフレクションが使えないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_default_out_for_missing_property_or_unavailable_reflection_or_type_mismatch")]
    public bool TryGetVector2(int slot, string property, out Vector2 value)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_VECTOR2, slot, property); value = result.Flag ? result.Vector2 : default; return result.Flag; }
    /// @brief スロットのプロパティを Vector2 で上書きする。共有のマテリアルアセットは書き換えない。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する値。
    /// @return 設定できれば true。エンジンがプロパティを受け付けなければ何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_native_property_rejection_without_changes")]
    public bool TrySetVector2(int slot, string property, Vector2 value) => PropertyCall(MaterialSelector.TRY_SET_VECTOR2, slot, property, [value.X, value.Y]).Flag;
    /// @brief スロットのプロパティを Vector3 として読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った値。失敗時は 0。
    /// @return 読めれば true。プロパティが無い・型が違う・リフレクションが使えないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_default_out_for_missing_property_or_unavailable_reflection_or_type_mismatch")]
    public bool TryGetVector3(int slot, string property, out Vector3 value)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_VECTOR3, slot, property); value = result.Flag ? result.Vector3 : default; return result.Flag; }
    /// @brief スロットのプロパティを Vector3 で上書きする。共有のマテリアルアセットは書き換えない。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する値。
    /// @return 設定できれば true。エンジンがプロパティを受け付けなければ何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_native_property_rejection_without_changes")]
    public bool TrySetVector3(int slot, string property, Vector3 value) => PropertyCall(MaterialSelector.TRY_SET_VECTOR3, slot, property, [value.X, value.Y, value.Z]).Flag;
    /// @brief スロットのプロパティを Vector4 として読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った値。失敗時は 0。
    /// @return 読めれば true。プロパティが無い・型が違う・リフレクションが使えないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_default_out_for_missing_property_or_unavailable_reflection_or_type_mismatch")]
    public bool TryGetVector4(int slot, string property, out Vector4 value)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_VECTOR4, slot, property); value = result.Flag ? result.Vector4 : default; return result.Flag; }
    /// @brief スロットのプロパティを Vector4 で上書きする。共有のマテリアルアセットは書き換えない。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する値。
    /// @return 設定できれば true。エンジンがプロパティを受け付けなければ何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_native_property_rejection_without_changes")]
    public bool TrySetVector4(int slot, string property, Vector4 value) => PropertyCall(MaterialSelector.TRY_SET_VECTOR4, slot, property, [value.X, value.Y, value.Z, value.W]).Flag;
    /// @brief スロットのプロパティを リニア空間の RGBA として読む。値はリニアの RGBA。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った値。失敗時は 0。
    /// @return 読めれば true。プロパティが無い・型が違う・リフレクションが使えないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Units = "linear_rgba", Failure = "false_and_default_out_for_missing_property_or_unavailable_reflection_or_type_mismatch")]
    public bool TryGetColor(int slot, string property, out Vector4 value)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_COLOR, slot, property); value = result.Flag ? result.Vector4 : default; return result.Flag; }
    /// @brief スロットのプロパティを リニア空間の RGBA で上書きする。共有のマテリアルアセットは書き換えない。値はリニアの RGBA。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する値。
    /// @return 設定できれば true。エンジンがプロパティを受け付けなければ何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "value=linear_rgba" }, Failure = "false_for_native_property_rejection_without_changes")]
    public bool TrySetColor(int slot, string property, Vector4 value) => PropertyCall(MaterialSelector.TRY_SET_COLOR, slot, property, [value.X, value.Y, value.Z, value.W]).Flag;
    /// @brief スロットのプロパティの上書きを外し、共有のマテリアルアセットの値に戻す。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @return 外せれば true。上書きが無ければ false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_if_override_absent", Summary = "Removes this slot's property override, exposing the shared asset value.")]
    public bool ClearOverride(int slot, string property) => PropertyCall(MaterialSelector.CLEAR_OVERRIDE, slot, property).Flag;
    /// @brief 指定したスロットの数値・テクスチャ・描画設定の上書きをすべて外す。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Summary = "Clears numeric, texture and render overrides of the explicitly selected slot.")]
    public void ClearAllOverrides(int slot) => Call(MaterialSelector.CLEAR_ALL_OVERRIDES, Slot(slot));
    /// @brief スロットへ共有のマテリアルアセット (.mat) を割り当てる。空の参照を渡すと割り当てを外す。共有アセット自体は書き換えない。別のアセットへ割り当てが変わると、そのスロットの上書きは消える。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param material 割り当てるマテリアルアセットの参照。
    /// @return 割り当てられれば true。GUID が未知・アセットの種類が違う・読み込みに失敗したときは何も変えずに false。
    /// @note 共有 .mat を書き換えない。別 path への成功した割当変更だけが選択 slot の override を消去する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_unknown_guid_wrong_asset_type_or_load_failure_without_changes", Summary = "Assigns a real GUID-resolved .mat asset to an existing slot; an empty reference clears it. Never adds or resizes the component.")]
    public bool TrySetSharedMaterial(int slot, MaterialAssetRef material) => Call(MaterialSelector.TRY_SET_SHARED_MATERIAL, Slot(slot), text: [material.IsEmpty ? "" : material.Reference]).Flag;
    /// @brief スロットに割り当てられた共有のマテリアルアセットの参照を取得する。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param material 割り当て中のアセットの参照。失敗時は空の参照。
    /// @return 取得できれば true。割り当てが無い、または GUID が登録されていないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_empty_out_when_unassigned_or_without_registered_guid")]
    public bool TryGetSharedMaterial(int slot, out MaterialAssetRef material)
    { NativeServiceResult result = Call(MaterialSelector.TRY_GET_SHARED_MATERIAL, Slot(slot)); material = result.Flag ? new(result.String) : default; return result.Flag; }
    /// @brief スロットのテクスチャのプロパティをテクスチャアセットで上書きする。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param texture 設定するテクスチャアセットの参照。空の参照は例外になる (外すには ClearOverride を使う)。
    /// @return 設定できれば true。GUID が未知・アセットの種類が違う・読み込みやプロパティの設定が拒否されたときは何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_unknown_guid_wrong_asset_type_load_or_property_rejection_without_changes")]
    public bool TrySetTexture(int slot, string property, TextureAssetRef texture)
    { if (texture.IsEmpty) throw new ArgumentException("Texture reference cannot be empty; use ClearOverride.", nameof(texture)); return PropertyCall(MaterialSelector.TRY_SET_TEXTURE, slot, property, text: [property, texture.Reference]).Flag; }
    /// @brief スロットのテクスチャのプロパティへ、実行時に作った RuntimeTexture を結び付ける。Play 中だけ呼べる。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param texture この Script が所有する有効な RuntimeTexture。他の所有者のものや破棄済みのものは例外になる。
    /// @return 結び付けられれば true。プロパティが無い、またはレンダラーがリセットされたときは何も変えずに false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "foreign_or_disposed_texture_or_expired_component_throws; missing_property_or_renderer_reset_returns_false_without_changes", Summary = "Binds an owned runtime texture to this material slot without changing the shared asset or creating an asset GUID.")]
    public bool TrySetRuntimeTexture(int slot, string property, RuntimeTexture texture)
    {
        ArgumentNullException.ThrowIfNull(texture); ValidateProperty(slot, property);
        ScriptExecutionScope scope = Scope(); long token = texture.Token(scope);
        return Call(MaterialSelector.TRY_SET_RUNTIME_TEXTURE, slot, text: [property, token.ToString(CultureInfo.InvariantCulture)]).Flag;
    }
    /// @brief スロットのテクスチャのプロパティに設定されたテクスチャアセットの参照を取得する。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param texture 設定中のテクスチャの参照。失敗時は空の参照。
    /// @return 取得できれば true。プロパティが無い、または GUID が登録されていないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_empty_out_when_property_missing_or_without_registered_guid")]
    public bool TryGetTexture(int slot, string property, out TextureAssetRef texture)
    { NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_TEXTURE, slot, property); texture = result.Flag ? new(result.String) : default; return result.Flag; }
    /// @brief スロットのプロパティを 4x4 行列で上書きする。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 設定する行列。空間と単位は、そのシェーダーの宣言に従う。
    /// @return 設定できれば true。型が合わないときは何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterHelp = new[] { "value=Sixteen row-major float values; shader-defined space and units." }, Failure = "false_for_reflection_type_rejection_without_changes")]
    public bool TrySetMatrix(int slot, string property, Matrix4 value)
    { Span<float> values = stackalloc float[16]; value.CopyTo(values); return PropertyCall(MaterialSelector.TRY_SET_MATRIX, slot, property, values).Flag; }
    /// @brief スロットのプロパティを 4x4 行列として読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param value 読み取った行列。失敗時は default。
    /// @return 読めれば true。プロパティが使えない・型が違うときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_default_out_for_unavailable_or_wrong_type")]
    public bool TryGetMatrix(int slot, string property, out Matrix4 value)
    {
        NativeServiceResult result = PropertyCall(MaterialSelector.TRY_GET_MATRIX, slot, property); value = default;
        if (!result.Flag) return false;
        if (result.ValueCount != 16) throw new InvalidOperationException("Malformed native matrix result.");
        Span<float> values = stackalloc float[16]; for (int index = 0; index < 16; index++) values[index] = result.Value(index);
        value = new(values); return true;
    }
    /// @brief プロパティが持つすべての数値を新しい配列として読む。転送の個数制限はない。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param values 読み取った値。失敗時は空の配列。
    /// @return 読めれば true。プロパティが使えないときは false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_and_empty_out_for_unavailable_property; invalid_scope_throws", Summary = "Returns every numeric value in the actual reflected property without a total transport item limit.")]
    public bool TryGetValues(int slot, string property, out double[] values)
    {
        ValidateProperty(slot, property); ScriptExecutionScope scope = Scope();
        double[]? result = scope.Bridge.ReadMaterialValues(scope, GameObject.ObjectId, slot, property); values = result ?? []; return result is not null;
    }
    /// @brief プロパティが持つすべての数値を呼び出し側のバッファへ読む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param buffer 出力先。全要素を入れる長さが必要で、足りないときは何も書かない。
    /// @param capacity Required は必要な要素数。バッファが足りないときは Written が 0。
    /// @return 読めれば true。プロパティが使えない、またはバッファが短いときは false で、出力は変更されない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Failure = "false_for_unavailable_property_or_short_buffer; shortage_Required_and_Written_zero; entire_output_unchanged_on_failure", Summary = "Reads all values into a caller buffer; Required identifies the complete property size, Written is zero on shortage, and the unused tail is preserved.")]
    public bool TryGetValues(int slot, string property, Span<double> buffer, out CollectionReadResult capacity)
    { ValidateProperty(slot, property); ScriptExecutionScope scope = Scope(); return scope.Bridge.ReadMaterialValues(scope, GameObject.ObjectId, slot, property, buffer, out capacity); }
    /// @brief プロパティへ数値の列をまとめて設定する。すべての値を検証してから一度だけ書き込む。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param property マテリアルのプロパティ名。空白のみ・NUL を含む名前は例外になる。
    /// @param values 設定する値。個数と範囲はプロパティの型に従う。非有限値は例外になる。
    /// @return 設定できれば true。型・個数・範囲が合わないときは何も変えずに false。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_reflection_type_count_or_range_rejection_without_changes; invalid_nonfinite_or_scope_throws", Summary = "Stages every float64 numeric value, validates reflection dimensions and representable ranges, then publishes once; no packet item ceiling is imposed on the property.")]
    public bool TrySetValues(int slot, string property, ReadOnlySpan<double> values)
    { ValidateProperty(slot, property); ScriptExecutionScope scope = Scope(); return scope.Bridge.WriteMaterialValues(scope, GameObject.ObjectId, slot, property, values); }
    /// @brief スロットのブレンド方式を設定する。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param mode ブレンド方式。定義外の値は何も変えずに例外になる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "invalid_enum_throws_without_changes")]
    public void SetBlendMode(int slot, MaterialBlendMode mode)
    { if ((uint)mode > 3) throw new ArgumentOutOfRangeException(nameof(mode)); Call(MaterialSelector.SET_BLEND_MODE, Slot(slot), [(float)mode]); }
    /// @brief スロットの実効のブレンド方式を返す。上書きが無ければ共有のマテリアルの値。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Summary = "Reads the effective explicit-slot blend mode, falling back to the shared material.")]
    public MaterialBlendMode GetBlendMode(int slot) => (MaterialBlendMode)Call(MaterialSelector.GET_BLEND_MODE, Slot(slot)).Int32;
    /// @brief スロットを両面描画にするか設定する。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param enabled true で両面を描く。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void SetDoubleSided(int slot, bool enabled) => Call(MaterialSelector.SET_DOUBLE_SIDED, Slot(slot), [enabled ? 1f : 0f]);
    /// @brief スロットが両面描画か。上書きが無ければ共有のマテリアルの値。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Summary = "Reads the effective double-sided flag including shared fallback.")]
    public bool IsDoubleSided(int slot) => Call(MaterialSelector.IS_DOUBLE_SIDED, Slot(slot)).Flag;
    /// @brief スロットの描画キュー (描画順の整数キー) を設定する。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    /// @param queue 描画順を決める Int32 のキー。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "queue=int32_render_sort_key" })]
    public void SetRenderQueue(int slot, int queue) => Call(MaterialSelector.SET_RENDER_QUEUE, Slot(slot), text: [queue.ToString(CultureInfo.InvariantCulture)]);
    /// @brief スロットの実効の描画キューを返す。上書きが無ければ共有のマテリアルの値。
    /// @param slot 対象のサブメッシュのスロット番号 (0 以上、SlotCount 未満)。負値は例外になる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "read", Units = "int32_render_sort_key", Summary = "Reads the effective render queue including shared fallback.")]
    public int GetRenderQueue(int slot) => Call(MaterialSelector.GET_RENDER_QUEUE, Slot(slot)).Int32;
    static int Slot(int slot) { if (slot < 0) throw new ArgumentOutOfRangeException(nameof(slot)); return slot; }
    /// @brief selector 列挙から Material の selector を呼ぶ。サービス番号・素の番号・読み取りかは契約 (ManagedServiceSelectors.inl) から決まる。
    NativeServiceResult Call(MaterialSelector selector, long integer = 0, ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
        => Invoke(selector, integer, values, text);
    /// @brief slot と property 名を検証してから、property 名を先頭の文字列にして selector を呼ぶ。
    NativeServiceResult PropertyCall(MaterialSelector selector, int slot, string property, ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
    {
        ValidateProperty(slot, property);
        return Call(selector, slot, values, text.IsEmpty ? [property] : text);
    }
    static void ValidateProperty(int slot, string property)
    { _ = Slot(slot); ArgumentException.ThrowIfNullOrWhiteSpace(property); if (property.Contains('\0')) throw new ArgumentException("Material property cannot contain NUL.", nameof(property)); }
}
