/// @file    StartupMethods.cs
/// @brief   起動時だけ、プロジェクトが指定したゲームメソッドの JIT を前倒しする。
/// @author  Hasegawa Jin
/// @date    2026-12-12
using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;

namespace Fbzz.ManagedHost;

internal static class StartupMethods
{
    const int MAX_METHODS = 512;

    /// @brief 配布版と開発版のゲーム DLL の配置から、同じプロジェクトの設定だけを読む。
    internal static void PrepareGame(Assembly assembly)
    {
        DirectoryInfo? directory = new FileInfo(assembly.Location).Directory;
        DirectoryInfo? root = null;
        // 配布版は Managed/<game>.dll、開発版は Library/ManagedScripts/<構成>/<世代>/<game>.dll にある。
        if (directory?.Name == "Managed")
        {
            root = directory.Parent;
        }
        else if (directory?.Parent?.Parent is { Name: "ManagedScripts", Parent.Name: "Library" } scripts)
        {
            root = scripts.Parent.Parent;
        }
        if (root is null)
        {
            return;
        }

        // Scripts 配下の原本はゲームの配布物に含まれないため、設定は Assets 直下に置く。
        string file = Path.Combine(root.FullName, "Assets", "StartupMethods.txt");
        if (!File.Exists(file))
        {
            return;
        }
        try
        {
            int count = Prepare(assembly, File.ReadLines(file));
            Console.WriteLine($"Prepared {count} game methods at startup.");
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or ReflectionTypeLoadException)
        {
            Console.Error.WriteLine($"Skipping optional method warmup. {error.Message}");
        }
    }

    /// @brief 型名とメソッド名が両方一致するゲーム内の実装を一度だけ準備する。ユーザーのメソッドは呼び出さない。
    internal static int Prepare(Assembly assembly, IEnumerable<string> entries)
    {
        var selected = new Dictionary<string, HashSet<string>>(StringComparer.Ordinal);
        int requested = 0;
        foreach (string line in entries)
        {
            string entry = line.Trim();
            int separator = entry.IndexOf("::", StringComparison.Ordinal);
            if (entry.StartsWith('#') || separator <= 0 || separator + 2 >= entry.Length)
            {
                continue;
            }
            string name = entry[..separator];
            if (!selected.TryGetValue(name, out var methods))
            {
                methods = new(StringComparer.Ordinal);
                selected.Add(name, methods);
            }
            if (methods.Add(entry[(separator + 2)..]) && ++requested == MAX_METHODS)
            {
                break;
            }
        }

        // 型を外部から解決せず、今回のアセンブリ内で宣言された通常の IL メソッドだけを扱う。
        int prepared = 0;
        foreach (TypeInfo type in assembly.DefinedTypes)
        {
            if (type.FullName is not string name || type.ContainsGenericParameters || !selected.TryGetValue(name, out var methods))
            {
                continue;
            }
            foreach (MethodInfo method in type.DeclaredMethods)
            {
                if (!methods.Contains(method.Name) || method.IsAbstract || method.ContainsGenericParameters
                    || (method.Attributes & MethodAttributes.PinvokeImpl) != 0
                    || (method.MethodImplementationFlags & MethodImplAttributes.CodeTypeMask) != MethodImplAttributes.IL)
                {
                    continue;
                }
                try
                {
                    RuntimeHelpers.PrepareMethod(method.MethodHandle);
                    if (++prepared == MAX_METHODS)
                    {
                        return prepared;
                    }
                }
                catch (Exception error) when (error is ArgumentException or NotSupportedException or TypeLoadException
                    or InvalidProgramException or MissingMemberException or BadImageFormatException or IOException)
                {
                    Console.Error.WriteLine($"Skipping warmup of {name}::{method.Name}. {error.Message}");
                }
            }
        }
        return prepared;
    }
}
