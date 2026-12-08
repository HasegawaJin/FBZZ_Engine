/// @file    Attributes.cs
/// @brief   private 設定と保存キーを宣言する標準 C# 属性。
/// @author  Hasegawa Jin
/// @date    2026-10-04
using System;
using System.Runtime.CompilerServices;

[assembly: InternalsVisibleTo("Fbzz.ManagedHost")]
[assembly: InternalsVisibleTo("Fbzz.ManagedTests")]

namespace Fbzz;

/// @brief public と同じ保存・編集対象へ private field を追加する。
[AttributeUsage(AttributeTargets.Field, AllowMultiple = false, Inherited = false)]
public sealed class SettingAttribute : Attribute
{
    /// @brief Inspector に表示する名前。
    public string? Label { get; set; }
    /// @brief Inspector に表示する説明。
    public string? Help { get; set; }
    /// @brief Inspector で同じ見出しにまとめるグループ名。
    public string? Group { get; set; }
    /// @brief 値の単位の表示。
    public string? Unit { get; set; }
    /// @brief Inspector に表示するか。既定は true。
    public bool Visible { get; set; } = true;
}

/// @brief メンバー名から独立した保存キー。
/// @note Serializable の入れ子 field では内部参照 token の "$go" を保存キーに使えない。
[AttributeUsage(AttributeTargets.Field, AllowMultiple = false, Inherited = false)]
public sealed class FieldKeyAttribute : Attribute
{
    /// @brief 保存キーを指定する。
    /// @param key 保存に使うキー。
    public FieldKeyAttribute(string key) { Key = key; }
    /// @brief 保存キー。
    public string Key { get; }
}

/// @brief 改名前の保存キーを現在の field へ対応付ける。
/// @note Serializable の入れ子 field では内部参照 token の "$go" を旧保存キーに使えない。
[AttributeUsage(AttributeTargets.Field, AllowMultiple = true, Inherited = false)]
public sealed class PreviousFieldKeyAttribute : Attribute
{
    /// @brief 改名前の保存キーを指定する。
    /// @param key 以前の保存キー。
    public PreviousFieldKeyAttribute(string key) { Key = key; }
    /// @brief 改名前の保存キー。
    public string Key { get; }
}

/// @brief Play 差し替えで非保存の状態 field を引き継ぐ。static・delegate・実行途中の Task は保持しない。
[AttributeUsage(AttributeTargets.Field, AllowMultiple = false, Inherited = false)]
public sealed class KeepOnReloadAttribute : Attribute { }

/// @brief 非物理 callback を編集中にも配送する opt-in。
[AttributeUsage(AttributeTargets.Class, AllowMultiple = false, Inherited = true)]
public sealed class ExecuteAlwaysAttribute : Attribute { }

/// @brief 同じ GameObject に必要な型を宣言する。Inspector と Play は欠損を報告し、自動追加しない。
[AttributeUsage(AttributeTargets.Class, AllowMultiple = true, Inherited = true)]
public sealed class RequireComponentAttribute : Attribute
{
    /// @brief 必要な型を指定する。
    /// @param types 同じ GameObject に必要な型。
    public RequireComponentAttribute(params Type[] types) { Types = types; }
    /// @brief 必要な型の一覧。
    public Type[] Types { get; }
}

/// @brief 小さい値を先に配送する。省略は 0、同値は既存の個体順を保持する。
[AttributeUsage(AttributeTargets.Class, AllowMultiple = false, Inherited = true)]
public sealed class ExecutionOrderAttribute : Attribute
{
    /// @brief 配送順を指定する。
    /// @param order 小さい値ほど先に配送する。
    public ExecutionOrderAttribute(int order) { Order = order; }
    /// @brief 配送順。
    public int Order { get; }
}

/// @brief 設定候補へ適用する編集 action。Engine・実行時 cache・static・外部 I/O は使わない。
[AttributeUsage(AttributeTargets.Method, AllowMultiple = false, Inherited = true)]
public sealed class EditorActionAttribute : Attribute
{
    /// @brief Editor から呼べる action を宣言する。
    /// @param key action の識別キー。
    /// @param label 表示名。null なら既定の表示。
    public EditorActionAttribute(string key, string? label = null) { Key = key; Label = label; }
    /// @brief action の識別キー。
    public string Key { get; }
    /// @brief action の表示名。
    public string? Label { get; }
}

/// @brief 明示した有限範囲だけを保存・編集・候補復元に要求する。
[AttributeUsage(AttributeTargets.Field, AllowMultiple = false, Inherited = false)]
public sealed class ValueRangeAttribute : Attribute
{
    /// @brief float の許容範囲を指定する。
    /// @param minimum 最小値。
    /// @param maximum 最大値。
    public ValueRangeAttribute(float minimum, float maximum) { Minimum = minimum; Maximum = maximum; }
    /// @brief double の許容範囲を指定する。
    /// @param minimum 最小値。
    /// @param maximum 最大値。
    public ValueRangeAttribute(double minimum, double maximum) { Minimum = minimum; Maximum = maximum; }
    /// @brief int の許容範囲を指定する。
    /// @param minimum 最小値。
    /// @param maximum 最大値。
    public ValueRangeAttribute(int minimum, int maximum) { Minimum = minimum; Maximum = maximum; }
    /// @brief uint の許容範囲を指定する。
    /// @param minimum 最小値。
    /// @param maximum 最大値。
    public ValueRangeAttribute(uint minimum, uint maximum) { Minimum = minimum; Maximum = maximum; }
    /// @brief long の許容範囲を指定する。
    /// @param minimum 最小値。
    /// @param maximum 最大値。
    public ValueRangeAttribute(long minimum, long maximum) { Minimum = minimum; Maximum = maximum; }
    /// @brief ulong の許容範囲を指定する。
    /// @param minimum 最小値。
    /// @param maximum 最大値。
    public ValueRangeAttribute(ulong minimum, ulong maximum) { Minimum = minimum; Maximum = maximum; }
    /// @note Decimal bounds use invariant strings because decimal is not a C# attribute argument type.
    public ValueRangeAttribute(string minimum, string maximum) { Minimum = minimum; Maximum = maximum; }
    /// @brief 許容する最小値。
    public object Minimum { get; }
    /// @brief 許容する最大値。
    public object Maximum { get; }
}

/// @brief Play 開始・実行前検証で GameObject 単体・非空配列・非空 List に生存する参照を要求する。
/// @note 編集・保存・Undo では未接続の設定を保持できる。コレクションは実行前に全要素の接続を要求する。
[AttributeUsage(AttributeTargets.Field, AllowMultiple = false, Inherited = false)]
public sealed class RequiredReferenceAttribute : Attribute { }

/// @note コンパイラーが型と宣言元を対応付ける。ゲーム作者の手書き登録ではない。
[AttributeUsage(AttributeTargets.Assembly, AllowMultiple = true)]
public sealed class ScriptSourceAttribute : Attribute
{
    /// @brief 型と宣言元の対応を記録する。
    /// @param clrName CLR 型名。
    /// @param sourcePath 宣言元のソースパス。
    /// @param line 宣言の行番号。
    /// @param contentHash ソース内容のハッシュ。
    public ScriptSourceAttribute(string clrName, string sourcePath, int line, string contentHash)
    { ClrName = clrName; SourcePath = sourcePath; Line = line; ContentHash = contentHash; }
    /// @brief CLR 型名。
    public string ClrName { get; }
    /// @brief 宣言元のソースパス。
    public string SourcePath { get; }
    /// @brief 宣言の行番号。
    public int Line { get; }
    /// @brief ソース内容のハッシュ。
    public string ContentHash { get; }
}
