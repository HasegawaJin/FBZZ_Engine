/// @file    StartupMethods.cs
/// @brief   プロジェクトが指定したゲームメソッドの JIT を、アセンブリを読み込んだ直後に裏のスレッドで済ませる。
/// @author  Hasegawa Jin
/// @date    2026-12-12
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Threading;

namespace Fbzz.ManagedHost;

/// @brief 裏のスレッドで進む、1 世代分の準備。世代を手放す側が Stop で終わらせる。
internal sealed class StartupWarmup
{
    readonly CancellationTokenSource m_stop = new();
    readonly Thread m_worker;
    int m_prepared;

    /// @note 優先度を下げ、同時に進むシーンの読み込みへ CPU を譲る。
    internal StartupWarmup(Assembly assembly, string file)
    {
        m_worker = new(() => m_prepared = Run(assembly, file, m_stop.Token))
        {
            IsBackground = true,
            Name = "FBZZ startup methods",
            Priority = ThreadPriority.BelowNormal
        };
        m_worker.Start();
    }

    /// @brief 準備が終わるまで待ち、準備したメソッドの数を返す。
    internal int Wait()
    {
        m_worker.Join();
        return m_prepared;
    }

    /// @brief 準備を途中でやめさせ、スレッドが終わるまで待つ。待つのは、準備中の 1 メソッドが済むまでになる。
    internal void Stop()
    {
        m_stop.Cancel();
        m_worker.Join();
    }

    /// @brief 一覧のファイルを読んで準備する。準備は任意なので、失敗は記録だけを残す。
    static int Run(Assembly assembly, string file, CancellationToken stop)
    {
        try
        {
            long started = Stopwatch.GetTimestamp();
            int count = StartupMethods.Prepare(assembly, File.ReadLines(file), stop);
            Console.WriteLine($"Prepared {count} game methods in the background ({Stopwatch.GetElapsedTime(started).TotalMilliseconds:F0} ms).");
            return count;
        }
        catch (Exception error)
        {
            // スレッドの外へ漏れた例外はプロセスを終わらせるので、種類を問わずここで止める。
            Console.Error.WriteLine($"Skipping optional method warmup. {error.Message}");
            return 0;
        }
    }
}

internal static class StartupMethods
{
    /// @brief この行があると、名前を並べたメソッドに続けて、ゲームの残りのメソッドもすべて準備する。
    const string EVERYTHING = "*";

    /// @brief 配布版と開発版のゲーム DLL の配置から、同じプロジェクトの設定だけを読み、裏のスレッドで準備を始める。
    /// @return 始めた準備。設定が無ければ null。
    /// @note ユーザーのコードは実行しないので、シーンの読み込みと並行してよい。準備中のメソッドを先に呼んだ側は、そのメソッドの JIT が済むのだけを待つ。
    internal static StartupWarmup? PrepareGame(Assembly assembly)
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
            return null;
        }

        // Scripts 配下の原本はゲームの配布物に含まれないため、設定は Assets 直下に置く。
        string file = Path.Combine(root.FullName, "Assets", "StartupMethods.txt");
        return File.Exists(file) ? new StartupWarmup(assembly, file) : null;
    }

    /// @brief 一覧のメソッドをゲーム内の実装から探し、一度だけ準備する。ユーザーのメソッドは呼び出さない。
    /// @note 「型名::メソッド名」の行は、両方が一致するものを選ぶ。並べたメソッドは最初に使われるものなので、「*」の行がどこにあっても先に済ませる。
    internal static int Prepare(Assembly assembly, IEnumerable<string> entries, CancellationToken stop = default)
    {
        var selected = new Dictionary<string, HashSet<string>>(StringComparer.Ordinal);
        bool everything = false;
        foreach (string line in entries)
        {
            string entry = line.Trim();
            everything |= entry == EVERYTHING;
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
            methods.Add(entry[(separator + 2)..]);
        }

        // 型を外部から解決せず、今回のアセンブリ内で宣言された型だけを扱う。
        TypeInfo[] types = [.. assembly.DefinedTypes];
        int prepared = 0;
        foreach (TypeInfo type in types)
        {
            if (selected.TryGetValue(type.FullName ?? "", out var methods))
            {
                prepared += PrepareType(type, methods, listed: true, stop);
            }
        }
        if (!everything)
        {
            return prepared;
        }
        foreach (TypeInfo type in types)
        {
            selected.TryGetValue(type.FullName ?? "", out var methods);
            prepared += PrepareType(type, methods ?? [], listed: false, stop);
        }
        return prepared;
    }

    /// @brief 1 つの型で宣言された通常の IL メソッドのうち、名前が一覧に載っているもの、または載っていないものを準備する。
    static int PrepareType(TypeInfo type, HashSet<string> methods, bool listed, CancellationToken stop)
    {
        if (type.ContainsGenericParameters)
        {
            return 0;
        }
        int prepared = 0;
        foreach (MethodBase method in type.DeclaredMethods.Concat<MethodBase>(type.DeclaredConstructors))
        {
            if (stop.IsCancellationRequested)
            {
                return prepared;
            }
            if (methods.Contains(method.Name) != listed || method.IsAbstract || method.ContainsGenericParameters
                || (method.Attributes & MethodAttributes.PinvokeImpl) != 0
                || (method.MethodImplementationFlags & MethodImplAttributes.CodeTypeMask) != MethodImplAttributes.IL)
            {
                continue;
            }
            try
            {
                RuntimeHelpers.PrepareMethod(method.MethodHandle);
                prepared++;
            }
            catch (Exception error) when (error is ArgumentException or NotSupportedException or TypeLoadException
                or InvalidProgramException or MissingMemberException or BadImageFormatException or IOException)
            {
                Console.Error.WriteLine($"Skipping warmup of {type.FullName}::{method.Name}. {error.Message}");
            }
        }
        return prepared;
    }
}
