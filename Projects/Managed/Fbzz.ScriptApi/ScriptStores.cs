/// @file    ScriptStores.cs
/// @brief   実 Application の別 Save/Config ストアへの明示的な保存 API。
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;

namespace Fbzz;

/// @note 全操作は Play の同期 callback。setter はメモリだけを変更し、Save/Load だけが disk I/O を行う。
public abstract class ScriptStore
{
    private protected ScriptStore(ScriptBinding owner, uint service) { m_owner = owner; m_service = service; }
    readonly ScriptBinding m_owner;
    readonly uint m_service;
    /// @note 相対 path は実行ファイルの directory 基準。path の変更は値を読み込まない。
    [ApiContract(RunModes = new[] { "Play" }, Read = "read", Write = "live", Summary = "Persistence path; relative paths resolve beside the executable. Setting it does not load data.")]
    public string Path
    {
        get => Call(SaveSelector.GET_PATH).String;
        set
        {
            ArgumentException.ThrowIfNullOrWhiteSpace(value);
            if (value.Contains('\0')) throw new ArgumentException("Save path cannot contain NUL.", nameof(value));
            Call(SaveSelector.SET_PATH, text: [value]);
        }
    }
    /// @brief 最後の Save / Load の後にメモリ上の値が変更されたか。
    [ApiContract(RunModes = new[] { "Play" }, Read = "read")]
    public bool IsDirty => Call(SaveSelector.GET_IS_DIRTY).Flag;
    /// @brief キーが存在するか。
    /// @param key キー。null・空白・NUL を含む名前は ArgumentException。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read")]
    public bool Has(string key) => KeyCall(SaveSelector.HAS_KEY, key).Flag;
    /// @brief メモリ上のキーを削除する。ディスクへの反映は Save の後。
    /// @param key キー。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Removes a memory key; persistence changes only after Save.")]
    public void Remove(string key) => KeyCall(SaveSelector.REMOVE, key);
    /// @brief メモリ上の値をすべて消す。ディスクのファイルは Save するまで残る。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Clears memory values only; the disk file is retained until Save.")]
    public void Clear() => Call(SaveSelector.CLEAR);
    /// @brief メモリ上の値を同期的にディスクへ書く。
    /// @return 書き込みに失敗したら false。その場合、以前のディスクの内容と dirty 状態は変わらない。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_io_failure; previous_disk_and_dirty_state_preserved", Summary = "Explicit synchronous disk write; owned temporary replacement succeeds before clearing dirty state.")]
    public bool Save() => Call(SaveSelector.SAVE_TO_DISK).Flag;
    /// @brief ディスクから同期的に読み込む。ファイルが存在しなければ、空で clean な状態になり成功する。
    /// @return 読めない・壊れたファイルなら false で、メモリ上の値と dirty 状態は変わらない。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_unreadable_or_corrupt_file_preserves_values_and_dirty", Summary = "Explicit synchronous load; a genuinely missing file succeeds with empty clean values. It does not reset the other store.")]
    public bool Load() => Call(SaveSelector.LOAD_FROM_DISK).Flag;
    /// @brief bool の値を読む。
    /// @param key キー。
    /// @param defaultValue キーが無い、または型が違うときの値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Failure = "missing_or_wrong_type_returns_defaultValue")]
    public bool GetBool(string key, bool defaultValue = false) => KeyCall(SaveSelector.GET_BOOL, key, defaultValue ? 1 : 0).Flag;
    /// @brief bool の値を書く。
    /// @param key キー。
    /// @param value 値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetBool(string key, bool value) => KeyCall(SaveSelector.SET_BOOL, key, value ? 1 : 0);
    /// @brief int の値を読む。
    /// @param key キー。
    /// @param defaultValue キーが無い、または型が違うときの値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Failure = "missing_or_wrong_type_returns_defaultValue")]
    public int GetInt(string key, int defaultValue = 0) => KeyCall(SaveSelector.GET_INT, key, defaultValue).Int32;
    /// @brief int の値を書く。
    /// @param key キー。
    /// @param value 値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetInt(string key, int value) => KeyCall(SaveSelector.SET_INT, key, value);
    /// @brief float の値を読む。
    /// @param key キー。
    /// @param defaultValue キーが無い、または型が違うときの値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Failure = "missing_or_wrong_type_returns_defaultValue")]
    public float GetFloat(string key, float defaultValue = 0f) => KeyCall(SaveSelector.GET_FLOAT, key, values: [defaultValue]).Scalar;
    /// @brief float の値を書く。
    /// @param key キー。
    /// @param value 値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetFloat(string key, float value) => KeyCall(SaveSelector.SET_FLOAT, key, values: [value]);
    /// @brief 文字列の値を読む。
    /// @param key キー。
    /// @param defaultValue キーが無い、または型が違うときの値。null は ArgumentNullException。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Failure = "missing_or_wrong_type_returns_defaultValue")]
    public string GetString(string key, string defaultValue = "")
    {
        ArgumentNullException.ThrowIfNull(defaultValue);
        NativeServiceResult result = KeyCall(SaveSelector.GET_STRING, key);
        return result.Flag ? result.String : defaultValue;
    }
    /// @brief 文字列の値を書く。
    /// @param key キー。
    /// @param value 値。null は ArgumentNullException。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetString(string key, string value)
    {
        ArgumentNullException.ThrowIfNull(value); ValidateKey(key);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        scope.Bridge.WriteStoreString(scope, m_owner.GameObject.ObjectId, m_service, key, value);
    }
    /// @brief Vector2 の値を読む。
    /// @param key キー。
    /// @param defaultValue キーが無い、または型が違うときの値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Failure = "missing_or_wrong_type_returns_defaultValue")]
    public Vector2 GetVector2(string key, Vector2 defaultValue = default) => KeyCall(SaveSelector.GET_VECTOR2, key, values: [defaultValue.X, defaultValue.Y]).Vector2;
    /// @brief Vector2 の値を書く。
    /// @param key キー。
    /// @param value 値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetVector2(string key, Vector2 value) => KeyCall(SaveSelector.SET_VECTOR2, key, values: [value.X, value.Y]);
    /// @brief Vector3 の値を読む。
    /// @param key キー。
    /// @param defaultValue キーが無い、または型が違うときの値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Failure = "missing_or_wrong_type_returns_defaultValue")]
    public Vector3 GetVector3(string key, Vector3 defaultValue = default) => KeyCall(SaveSelector.GET_VECTOR3, key, values: [defaultValue.X, defaultValue.Y, defaultValue.Z]).Vector3;
    /// @brief Vector3 の値を書く。
    /// @param key キー。
    /// @param value 値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetVector3(string key, Vector3 value) => KeyCall(SaveSelector.SET_VECTOR3, key, values: [value.X, value.Y, value.Z]);
    /// @brief Vector4 の値を読む。
    /// @param key キー。
    /// @param defaultValue キーが無い、または型が違うときの値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Failure = "missing_or_wrong_type_returns_defaultValue")]
    public Vector4 GetVector4(string key, Vector4 defaultValue = default) => KeyCall(SaveSelector.GET_VECTOR4, key, values: [defaultValue.X, defaultValue.Y, defaultValue.Z, defaultValue.W]).Vector4;
    /// @brief Vector4 の値を書く。
    /// @param key キー。
    /// @param value 値。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetVector4(string key, Vector4 value) => KeyCall(SaveSelector.SET_VECTOR4, key, values: [value.X, value.Y, value.Z, value.W]);
    /// @note Serializable field schema を保存する。live Scene 参照は再帰的に拒否し、asset GUID は値として保持する。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "unsupported_scene_bound_or_invalid_value_throws_before_publication; conflict_preserves_old_value", Summary = "Writes a complete portable typed value through an owned staged TOML document. No user getter, constructor or validation callback runs.")]
    public void Write<T>(string key, T value)
    {
        ValidateKey(key); ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        scope.Bridge.WriteStoreDocument(scope, m_owner.GameObject.ObjectId, m_service, key, typeof(T), value);
    }
    /// @note defaults は受動的に複製し、失敗時も変更しない。保存形式・型・schema が違う場合は明示 migration が必要。
    [ApiContract(RunModes = new[] { "Play" }, Call = "read", Failure = "false_and_default_out_for_missing_corrupt_or_incompatible_document; supplied_defaults_unchanged; invalid_scope_or_unsupported_type_throws", Summary = "Reads a detached portable value, preserving caller defaults for omitted fields under the matching schema. Explicit migration is required after schema changes.")]
    public bool TryRead<T>(string key, T defaults, out T value)
    {
        ValidateKey(key); ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        bool found = scope.Bridge.ReadStoreDocument(scope, m_owner.GameObject.ObjectId, m_service, key, typeof(T), defaults, out object? result);
        value = found ? (T)result! : default!; return found;
    }
    /// @brief 契約 (ManagedServiceSelectors.inl) の selector を名前で呼ぶ。読み取りかどうかは selector の宣言から決まる。
    /// @note Save と Config は同じ番号・同じ属性を宣言する (ManagedServiceSelectorsTests で照合)。呼び出し先は m_service で決まるので、selector は SaveSelector の名前で書く。
    NativeServiceResult Call(SaveSelector selector, long integer = 0, ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
        => RuntimeServiceCall.Invoke(m_owner, m_service, (uint)selector, ManagedServiceSelectors.IsRead(selector), integer, values, text);
    NativeServiceResult KeyCall(SaveSelector selector, string key, long integer = 0, ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
    {
        ValidateKey(key);
        return Call(selector, integer, values, text.IsEmpty ? [key] : text);
    }
    static void ValidateKey(string key)
    { ArgumentException.ThrowIfNullOrWhiteSpace(key); if (key.Contains('\0')) throw new ArgumentException("Store key cannot contain NUL.", nameof(key)); }
}

/// @note 進行データ。Config と独立した Application ストアで、Play 停止でディスクの変更を巻き戻さない。
public sealed class ScriptSave : ScriptStore
{ internal ScriptSave(ScriptBinding owner) : base(owner, (uint)ScriptServiceKind.SERVICE_SAVE) { } }
/// @note 環境設定。Save の path 切替・Load/Clear で設定を消去しない。
public sealed class ScriptConfig : ScriptStore
{ internal ScriptConfig(ScriptBinding owner) : base(owner, (uint)ScriptServiceKind.SERVICE_CONFIG) { } }
