/// @file    ScriptTypeDescriptor.AuthoringMetadata.cs
/// @brief   ScriptTypeDescriptor の必須 Component と実行順の公開メンバー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Buffers;
using System.Text;
using System.Text.Json;
using Fbzz;
using System.Collections;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;

namespace Fbzz.ManagedHost;

public sealed partial class ScriptTypeDescriptor
{
    public IReadOnlyList<Type> RequiredComponentTypes { get; }
    public int ExecutionOrder { get; }
    internal IReadOnlyList<string> NativeRequiredComponentNames { get; }
}
