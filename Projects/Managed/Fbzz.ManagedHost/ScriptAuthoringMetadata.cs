/// @file    ScriptAuthoringMetadata.cs
/// @brief   型付きの必須 Component と既定実行順を constructor 無しで取得する。
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using Fbzz;

namespace Fbzz.ManagedHost;

internal static class ScriptAuthoringMetadata
{
    internal static Type[] Requirements(Type type) => type.GetCustomAttributes<RequireComponentAttribute>(true)
        .SelectMany(static attribute => attribute.Types ?? []).Where(static value => value is not null).Distinct().ToArray();
    internal static IEnumerable<string> Validate(Type type, bool asset)
    {
        RequireComponentAttribute[] attributes = type.GetCustomAttributes<RequireComponentAttribute>(true).ToArray();
        if (asset && (attributes.Length != 0 || type.IsDefined(typeof(ExecutionOrderAttribute), true)))
            yield return "RequireComponent and ExecutionOrder are only supported on Script classes.";
        foreach (RequireComponentAttribute attribute in attributes) {
            if (attribute.Types is null || attribute.Types.Length == 0) { yield return "RequireComponent requires at least one Component type."; continue; }
            foreach (Type? required in attribute.Types)
                if (required is null || required.ContainsGenericParameters || required == typeof(Script)
                    || (NativeComponentFactory.GetKind(required) == uint.MaxValue
                        && (!typeof(Script).IsAssignableFrom(required) || required.Assembly != type.Assembly)))
                    yield return $"Unsupported required Component type: {required?.FullName ?? "null"}.";
        }
    }
    /// @brief facade 型に対応する C++ の Component 型名を返す。Transform・UI・未対応の型は null。
    /// @note 名前表は ManagedNativeComponentKinds.inl から生成した NativeComponentFactory にある。
    internal static string? NativeName(Type type) => NativeComponentFactory.NativeName(NativeComponentFactory.GetKind(type));
}
