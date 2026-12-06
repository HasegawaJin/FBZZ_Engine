/// @file    ComponentKindTableTests.cs
/// @brief   Component 種別の C# 2 表を contract・C++ の switch・Registry と照合する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 種別の一覧は ManagedBridgeContract.inl・ManagedObjectControls.cpp・NativeComponentFactory.cs・ScriptAuthoringMetadata.cs に手書きされている。
/// @note 1 か所だけ足すと «C# からは取れるが Engine が UNSUPPORTED を返す» «保存名が Registry に無い» になり、実行するまで気付けない。
/// @note C++ 側の「Registry の全型が公開表か除外表に載る」「Controls が全 kind を操作できる」は Engine Auto の ComponentKindParityTests が検証する。
/// @note 一覧が 1 か所の生成物になったら、このテストの表ごと削除してよい (FixList A1・J2)。
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Fbzz;
using Fbzz.ManagedHost;

namespace Fbzz.ManagedTests;

internal static class ComponentKindTableTests
{
    internal static IReadOnlyList<(string Name, Action Run)> Cases => [
        (nameof(FactoryTableCoversEveryContractKind), FactoryTableCoversEveryContractKind),
        (nameof(NativeNamesCoverEveryContractKind), NativeNamesCoverEveryContractKind),
        (nameof(NativeNamesExistInRegistryAndAreNotInternal), NativeNamesExistInRegistryAndAreNotInternal),
        (nameof(NativeNamesMatchManagedObjectControlsTables), NativeNamesMatchManagedObjectControlsTables),
        (nameof(CreateSwitchMatchesFactoryTable), CreateSwitchMatchesFactoryTable)
    ];

    /// @brief 名前表 (C++ 型名) を持たない kind と、その理由。
    static readonly Dictionary<NativeComponentKind, string> s_kindsWithoutNativeName = new()
    {
        [NativeComponentKind.TRANSFORM] = "Transform は GameObject 組み込みで Registry に型が無い。型表には Transform が載る。",
        [NativeComponentKind.UI] = "7 は旧 aggregate UI の予約番号。UI は所有者サービスであり Component ではない。型表は null。"
    };

    static uint Count => (uint)NativeComponentKind.COUNT;

    static IEnumerable<uint> NamedKinds() => Enumerable.Range(0, (int)Count).Select(static value => (uint)value)
        .Where(static kind => !s_kindsWithoutNativeName.ContainsKey((NativeComponentKind)kind));

    /// @brief 型表が contract の 0 から COUNT 未満まで過不足なく C# 型を持つ。
    static void FactoryTableCoversEveryContractKind()
    {
        uint[] defined = Enum.GetValues<NativeComponentKind>().Select(static value => (uint)value).Where(value => value < Count).Order().ToArray();
        Program.Check(defined.SequenceEqual(Enumerable.Range(0, (int)Count).Select(static value => (uint)value)),
            "ManagedNativeComponentKind must define every value from 0 to COUNT - 1 exactly once.");
        for (uint kind = 0; kind < Count; kind++) {
            Type? type = NativeComponentFactory.GetType(kind);
            if (kind == (uint)NativeComponentKind.UI) {
                Program.Check(type is null, "NativeComponentFactory must keep the reserved kind 7 empty.");
                continue;
            }
            Program.Check(type is not null, $"NativeComponentFactory has no C# type for kind {kind} ({(NativeComponentKind)kind}).");
            Program.Check(NativeComponentFactory.GetKind(type!) == kind,
                $"NativeComponentFactory lists {type!.Name} more than once or at a different kind than {kind} ({(NativeComponentKind)kind}).");
        }
        Program.Check(NativeComponentFactory.GetType(Count) is null, "NativeComponentFactory has entries beyond ManagedNativeComponentKind.COUNT.");
    }

    /// @brief 名前表が contract の全 kind に C++ 型名を持ち、重複しない。
    static void NativeNamesCoverEveryContractKind()
    {
        var seen = new Dictionary<string, uint>();
        for (uint kind = 0; kind < Count; kind++) {
            Type? type = NativeComponentFactory.GetType(kind);
            string? name = type is null ? null : ScriptAuthoringMetadata.NativeName(type);
            if (s_kindsWithoutNativeName.ContainsKey((NativeComponentKind)kind)) {
                Program.Check(name is null, $"ScriptAuthoringMetadata.NativeName must stay empty for kind {kind} ({(NativeComponentKind)kind}).");
                continue;
            }
            Program.Check(name is not null, $"ScriptAuthoringMetadata.NativeName has no C++ type name for kind {kind} ({(NativeComponentKind)kind}).");
            Program.Check(seen.TryAdd(name!, kind), $"ScriptAuthoringMetadata.NativeName returns {name} for both kind {seen.GetValueOrDefault(name!)} and kind {kind}.");
        }
    }

    /// @brief 名前表の C++ 型名が ComponentRegistry.inl に載り、内部型ではない。
    static void NativeNamesExistInRegistryAndAreNotInternal()
    {
        Dictionary<string, bool> registry = ReadRegistry();
        Program.Check(registry.Count > 0, "ComponentRegistry.inl yielded no entries; update this parser with the refactor.");
        foreach (uint kind in NamedKinds()) {
            string name = ScriptAuthoringMetadata.NativeName(NativeComponentFactory.GetType(kind)!) ?? "";
            Program.Check(registry.TryGetValue(name, out bool isInternal), $"Kind {kind} ({(NativeComponentKind)kind}) names {name}, which is not in ComponentRegistry.inl.");
            Program.Check(!isInternal, $"Kind {kind} ({(NativeComponentKind)kind}) exposes {name}, which is registered with FBZZ_INTERNAL_COMPONENT.");
        }
    }

    /// @brief 名前表が ManagedObjectControls の switch と除去表に使う C++ 型と一致する。
    static void NativeNamesMatchManagedObjectControlsTables()
    {
        string source = ReadRepoFile("Projects/Engine/src/Scene/Managed/Objects/ManagedObjectControls.cpp");
        Dictionary<uint, string> access = ReadComponentSwitch(source);
        Dictionary<uint, string> removal = ReadRemovalTable(source);
        HashSet<uint> expected = NamedKinds().ToHashSet();
        Program.Check(access.Keys.ToHashSet().SetEquals(expected),
            $"ManagedObjectControls::Component handles kinds [{string.Join(",", access.Keys.Order())}], but the C# tables expect [{string.Join(",", expected.Order())}].");
        Program.Check(removal.Keys.ToHashSet().SetEquals(expected),
            $"ManagedObjectControls::FlushScriptRemovals removes kinds [{string.Join(",", removal.Keys.Order())}], but the C# tables expect [{string.Join(",", expected.Order())}].");
        foreach (uint kind in expected) {
            string name = ScriptAuthoringMetadata.NativeName(NativeComponentFactory.GetType(kind)!) ?? "";
            Program.Check(access[kind] == name, $"Kind {kind} ({(NativeComponentKind)kind}): C# names {name} but the Component switch uses {access[kind]}.");
            Program.Check(removal[kind] == name, $"Kind {kind} ({(NativeComponentKind)kind}): C# names {name} but the removal table uses {removal[kind]}.");
        }
    }

    /// @brief 保存済み token の復元 switch が型表と同じ kind・同じ C# 型を生成する。
    static void CreateSwitchMatchesFactoryTable()
    {
        string source = ReadRepoFile("Projects/Managed/Fbzz.ScriptApi/NativeComponentFactory.cs");
        int begin = source.IndexOf("internal static Component? Create(", StringComparison.Ordinal);
        Program.Check(begin >= 0, "NativeComponentFactory.Create was not found; update this test with the refactor.");
        var created = new Dictionary<uint, string>();
        foreach (Match match in Regex.Matches(source[begin..], @"(?:\b(\d+)|\(uint\)NativeComponentKind\.(\w+))\s*=>\s*new\s+(\w+)\(owner,\s*token\)")) {
            uint kind = KindOf(match.Groups[2], match.Groups[1]);
            Program.Check(created.TryAdd(kind, match.Groups[3].Value), $"NativeComponentFactory.Create handles kind {kind} more than once.");
        }
        HashSet<uint> expected = NamedKinds().Where(static kind => kind != (uint)NativeComponentKind.TRANSFORM).ToHashSet();
        Program.Check(created.Keys.ToHashSet().SetEquals(expected),
            $"NativeComponentFactory.Create handles kinds [{string.Join(",", created.Keys.Order())}], but the type table expects [{string.Join(",", expected.Order())}].");
        foreach (uint kind in expected)
            Program.Check(NativeComponentFactory.GetType(kind)!.Name == created[kind],
                $"Kind {kind} ({(NativeComponentKind)kind}): the type table lists {NativeComponentFactory.GetType(kind)!.Name} but Create builds {created[kind]}.");
    }

    /// @brief case ラベルの列挙子名または数値から kind を得る。
    static uint KindOf(Group name, Group number) => name.Success ? (uint)Enum.Parse<NativeComponentKind>(name.Value) : uint.Parse(number.Value);

    /// @brief ComponentRegistry.inl の各行から C++ 型名と内部型かどうかを読む。
    static Dictionary<string, bool> ReadRegistry()
    {
        var result = new Dictionary<string, bool>();
        string source = ReadRepoFile("Projects/Engine/include/Engine/Scene/Components/ComponentRegistry.inl");
        foreach (Match match in Regex.Matches(source, @"^FBZZ_COMPONENT_(?:ENTRY|FIRST)\(\s*(?:struct|class),\s*(\w+),(.*)$", RegexOptions.Multiline))
            Program.Check(result.TryAdd(match.Groups[1].Value, match.Groups[2].Value.Contains("FBZZ_INTERNAL_COMPONENT", StringComparison.Ordinal)),
                $"ComponentRegistry.inl lists {match.Groups[1].Value} more than once.");
        return result;
    }

    /// @brief ManagedObjectControls::Component の switch から kind と ComponentAccess の型を読む。
    static Dictionary<uint, string> ReadComponentSwitch(string source)
    {
        int begin = source.IndexOf("ManagedBridgeStatus ManagedObjectControls::Component(", StringComparison.Ordinal);
        int end = source.IndexOf("bool ManagedObjectControls::IsPendingComponentRemoval", StringComparison.Ordinal);
        Program.Check(begin >= 0 && end > begin, "ManagedObjectControls::Component was not found; update this test with the refactor.");
        string body = source[begin..end];
        int switchStart = body.IndexOf("switch (kind)", StringComparison.Ordinal);
        Program.Check(switchStart >= 0, "The kind switch in ManagedObjectControls::Component was not found; update this test with the refactor.");
        body = body[switchStart..];
        MatchCollection labels = Regex.Matches(body, @"\bcase\s+(?:static_cast<uint32_t>\(ManagedNativeComponentKind::(\w+)\)|(\d+))\s*:");
        var result = new Dictionary<uint, string>();
        for (int index = 0; index < labels.Count; index++) {
            int segmentStart = labels[index].Index + labels[index].Length;
            int segmentEnd = index + 1 < labels.Count ? labels[index + 1].Index : body.Length;
            Match access = Regex.Match(body[segmentStart..segmentEnd], @"ComponentAccess<(\w+)>");
            if (!access.Success) continue;
            uint kind = KindOf(labels[index].Groups[1], labels[index].Groups[2]);
            Program.Check(result.TryAdd(kind, access.Groups[1].Value), $"ManagedObjectControls::Component has kind {kind} more than once.");
        }
        return result;
    }

    /// @brief FlushScriptRemovals の remove 呼び出しから kind と型を読む。
    static Dictionary<uint, string> ReadRemovalTable(string source)
    {
        var result = new Dictionary<uint, string>();
        foreach (Match match in Regex.Matches(source, @"remove\.template operator\(\)<(\w+)>\((?:static_cast<uint32_t>\(ManagedNativeComponentKind::(\w+)\)|(\d+))\)")) {
            uint kind = KindOf(match.Groups[2], match.Groups[3]);
            Program.Check(result.TryAdd(kind, match.Groups[1].Value), $"ManagedObjectControls::FlushScriptRemovals removes kind {kind} more than once.");
        }
        return result;
    }

    /// @brief テスト実行ファイルの場所から上へたどり、リポジトリ内のソースを読む。
    static string ReadRepoFile(string relativePath)
    {
        for (DirectoryInfo? directory = new(AppContext.BaseDirectory); directory is not null; directory = directory.Parent) {
            string candidate = Path.Combine(directory.FullName, relativePath);
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }
        throw new InvalidOperationException($"{relativePath} was not found above {AppContext.BaseDirectory}; this test reads the FBZZ Engine source tree.");
    }
}
