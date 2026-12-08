/// @file    DataAssets.cs
/// @brief   シーンを所有しない純設定アセットと、世代付き読み取りサービス。
/// @author  Hasegawa Jin
/// @date    2026-10-04
using System;

namespace Fbzz;

/// @brief 設定値だけを保存する DataAsset の基底クラス。
/// @note public field / Setting を保存する純設定型。Authoring callbacks は設定・定数・純粋演算だけを使い、Engine API や runtime cache に依存しない。
public abstract class DataAsset
{
    /// @note 明示的なアセット作成時だけ constructor の後に一度呼ぶ。受動的な読取・編集・Undo では呼ばない。
    protected virtual void Reset() { }
    /// @note Detached な設定候補の補正。候補は非設定 instance field を CLR 既定値として持ち、外部 I/O と可変 static 状態の変更は禁止する。
    protected virtual void OnValidate() { }
}

/// @brief DataAsset への参照。値そのものは Load で独立したコピーとして読む。
/// @tparam T 参照する DataAsset の型。
/// @note アセットの参照だけを保存する。値は Load 時に独立したコピーとして取得し、変更してもディスクへ書かない。
public readonly struct DataAssetRef<T> : IDataAssetReference where T : DataAsset
{
    /// @brief アセットの参照から DataAssetRef を作る。
    /// @param reference アセットへの参照文字列。null や空は例外になる。
    public DataAssetRef(string reference)
    {
        ArgumentException.ThrowIfNullOrEmpty(reference);
        Reference = reference;
    }
    /// @brief アセットへの参照文字列。
    public string Reference { get; }
    /// @brief 参照が未設定 (空文字) か。
    public bool IsEmpty => string.IsNullOrEmpty(Reference);
    string IAssetReference.AssetKind => "dataAsset";
}

internal interface IDataAssetReference : IAssetReference { }

/// @brief Script から DataAsset を読み込む入口。
public sealed class ScriptDataAssets
{
    readonly ScriptBinding m_owner;
    internal ScriptDataAssets(ScriptBinding owner) { m_owner = owner; }
    /// @brief 参照から DataAsset を読み込む。
    /// @param reference 読み込むアセットの参照。空なら null を返す。
    /// @return 型が一致する独立した設定値。不在は null、壊れたデータ・型不一致は診断付き例外。
    [ApiContract(Call = "read")]
    public T? Load<T>(DataAssetRef<T> reference) where T : DataAsset
        => reference.IsEmpty ? null : Load<T>(reference.Reference);
    /// @brief 参照文字列から DataAsset を読み込む。
    /// @param reference アセットへの参照文字列。null や空は例外になる。
    /// @return 型が一致する独立したコピー。見つからなければ null。壊れたデータや型の不一致は例外になる。
    [ApiContract(Call = "read")]
    public T? Load<T>(string reference) where T : DataAsset
    {
        ArgumentException.ThrowIfNullOrEmpty(reference);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        if (scope.Components is not IScriptDataAssetRuntime runtime) throw new NotSupportedException("DataAsset services are unavailable.");
        return (T?)runtime.LoadDataAsset(scope, typeof(T), reference);
    }
}

internal interface IScriptDataAssetRuntime
{
    DataAsset? LoadDataAsset(ScriptExecutionScope scope, Type type, string reference);
}
