/// @file    NativeComponentFactory.cs
/// @brief   公開 facade 型と共通 native Component 識別子の対応。
/// @author  Hasegawa Jin
/// @date    2026-10-04
using System;

namespace Fbzz;

internal static partial class NativeComponentFactory
{
    /// @note kind と facade 型・C++ 型名・復元 switch の対応 (s_types・s_nativeNames・CreateNative・NativeName) は、
    /// @note ManagedNativeComponentKinds.inl から Fbzz.ScriptGenerator が生成する (NativeComponentKinds.g.cs)。
    /// @note 7 は旧 aggregate UI の予約番号で、型も名前も持たない。UI は所有者サービスであり Component ではない。
    internal static Type? GetType(uint kind) => kind < s_types.Length ? s_types[kind] : null;
    internal static uint GetKind(Type type)
    {
        for (uint kind = 0; kind < s_types.Length; kind++) if (s_types[kind] == type) return kind;
        return uint.MaxValue;
    }
    internal static ulong Lifetime(Component value) => value switch
    { NativeComponent component => component.LifetimeToken, RigidBody body => body.LifetimeToken, Transform => value.GameObject.ObjectId, _ => 0 };
    internal static ulong CaptureLifetime(GameObject owner, uint kind)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (owner.SceneLifetime != scope.SceneLifetime) throw new InvalidOperationException("The Component belongs to another scene.");
        return scope.Bridge.ReadComponentLifetime(scope, owner.ObjectId, kind);
    }
    /// @note 保存済み runtime token の復元は Engine を照会しない。TRANSFORM だけは GameObject の Transform を返す。
    internal static Component? Create(Type type, GameObject owner, ulong token)
    {
        if (token == 0) return null;
        uint kind = GetKind(type);
        if (kind == (uint)NativeComponentKind.TRANSFORM) return token == owner.ObjectId ? owner.Transform : null;
        return CreateNative(kind, owner, token);
    }
}
