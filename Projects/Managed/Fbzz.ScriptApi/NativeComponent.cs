/// @file    NativeComponent.cs
/// @brief   取得時の Component birth token を保持する native Component facade の基底型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note 取得時の Component birth token を保持する。除去・再追加で復活せず、明示的な GetComponent が新しい参照を返す。
public abstract class NativeComponent : Component, IEquatable<NativeComponent>
{
    internal NativeComponent(GameObject owner, uint kind, ulong lifetimeToken = 0)
    { m_owner = owner; m_kind = kind; LifetimeToken = lifetimeToken != 0 ? lifetimeToken : NativeComponentFactory.CaptureLifetime(owner, kind); }
    /// @note 取得した時点のコンポーネントの寿命を識別する。同じ個体に同じ型を付け直しても古い参照は失効する。
    internal ulong LifetimeToken { get; }
    readonly GameObject m_owner;
    readonly uint m_kind;
    /// @note 純粋な取得時 identity 比較。失効で null 扱いにせず、Engine scope を要求しない。
    public bool Equals(NativeComponent? other) => other is not null && m_kind == other.m_kind
        && LifetimeToken == other.LifetimeToken && m_owner.Equals(other.m_owner);
    /// @brief object との比較。NativeComponent なら Equals(NativeComponent) と同じ。
    /// @param other 比較先。
    /// @return 同じ identity なら true。
    public override bool Equals(object? other) => other is NativeComponent component && Equals(component);
    /// @brief 所有オブジェクト・種別・寿命 token から求めるハッシュ値。Equals と整合する。
    public override int GetHashCode() => HashCode.Combine(m_owner, m_kind, LifetimeToken);
    /// @brief この Component を持つ GameObject。取得時に固定され、失効後も同じ参照を返す。
    public override GameObject GameObject => m_owner;
    /// @brief この参照が指す Component がまだ生きているか。
    /// @note 実行中のスクリプト scope が必要。別シーンの参照や、除去・付け直しで寿命 token が変わった参照は false。
    public override bool IsAlive
    {
        get
        {
            ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
            return m_owner.SceneLifetime == scope.SceneLifetime && LifetimeToken != 0
                && scope.Bridge.ReadComponentLifetime(scope, m_owner.ObjectId, m_kind) == LifetimeToken;
        }
    }
    private protected ScriptExecutionScope Scope()
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (m_owner.SceneLifetime != scope.SceneLifetime) throw new InvalidOperationException("The Component belongs to another scene.");
        if (LifetimeToken == 0 || scope.Bridge.ReadComponentLifetime(scope, m_owner.ObjectId, m_kind) != LifetimeToken)
            throw new InvalidOperationException("The Component lifetime has expired; obtain a new Component reference explicitly.");
        return scope;
    }
    private protected UI WidgetUI() { Scope(); return m_owner.UI; }
    /// @brief サービス番号と selector 番号を直接指定して native サービスを呼ぶ。
    /// @param service サービス番号。
    /// @param method サービス内の selector 番号。
    /// @param readOnly 読み取り専用の呼び出しなら true。
    /// @param integer 整数引数。
    /// @param values 数値引数。有限値のみ許可され、NaN / Inf は ArgumentOutOfRangeException。
    /// @param text 文字列引数。null 要素は ArgumentNullException。
    /// @param related 関連 GameObject。別シーンや未解決の参照は InvalidOperationException。
    /// @return native 側の応答。
    /// @note 呼び出し時に Component の寿命を検査し、失効していれば InvalidOperationException。
    protected NativeServiceResult Invoke(uint service, uint method, bool readOnly, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default, GameObject? related = null)
    {
        ScriptExecutionScope scope = Scope();
        foreach (float value in values) if (!float.IsFinite(value)) throw new ArgumentOutOfRangeException(nameof(values));
        foreach (string value in text) ArgumentNullException.ThrowIfNull(value);
        if (related is not null && (related.SceneLifetime != scope.SceneLifetime || related.ObjectId == 0))
            throw new InvalidOperationException("The related reference is unresolved or belongs to another scene.");
        return scope.Bridge.InvokeService(scope, m_owner.ObjectId, service, method, integer, values, text, related, readOnly);
    }
    /// @brief 契約 (ManagedServiceSelectors.inl) が宣言する selector を名前で呼ぶ。
    /// @note サービス番号・素の selector 番号・読み取りかは selector の型と値から決まり、呼び出し側が数値や true / false を渡さない。
    protected NativeServiceResult Invoke<TSelector>(TSelector selector, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default, GameObject? related = null) where TSelector : unmanaged, Enum
    {
        ManagedServiceSelectors.Describe(selector, out uint service, out uint number, out bool read);
        return Invoke(service, number, read, integer, values, text, related);
    }
    /// @brief 取得済みの scope で selector を呼ぶ。1 回の同期操作の中で寿命検査を繰り返さない転送パケット用。
    private protected NativeServiceResult InvokeInScope<TSelector>(ScriptExecutionScope scope, TSelector selector, long integer,
        ReadOnlySpan<float> values, ReadOnlySpan<string> text) where TSelector : unmanaged, Enum
    {
        ManagedServiceSelectors.Describe(selector, out uint service, out uint number, out bool read);
        return scope.Bridge.InvokeService(scope, m_owner.ObjectId, service, number, integer, values, text, null, read);
    }
}
