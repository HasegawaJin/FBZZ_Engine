/// @file    ComponentKindTableTests.cs
/// @brief   ManagedNativeComponentKinds.inl から生成した Component 種別の C# 表を、contract・.inl・Registry と照合する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note facade 型表・C++ 型名表・Create の switch は ManagedNativeComponentKinds.inl から Fbzz.ScriptGenerator が生成する。
/// @note 手書きの一覧は ComponentRegistry.inl・ManagedBridgeContract.inl・ManagedNativeComponentKinds.inl の 3 つで、このテストが互いの食い違いを落とす。
/// @note C++ 側の「Registry の全型が公開表か除外表に載る」「Controls が全 kind を操作できる」は Engine Auto の ComponentKindParityTests が検証する。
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
        (nameof(GeneratedTablesMatchNativeKindTable), GeneratedTablesMatchNativeKindTable),
        (nameof(CreateBuildsTheListedFacadeForEveryKind), CreateBuildsTheListedFacadeForEveryKind)
    ];

    /// @brief 名前表 (C++ 型名) を持たない kind と、その理由。
    static readonly Dictionary<NativeComponentKind, string> s_kindsWithoutNativeName = new()
    {
        [NativeComponentKind.TRANSFORM] = "Transform is built into GameObject and has no type in the Registry. The type table lists Transform.",
        [NativeComponentKind.UI] = "7 is the reserved number of the old aggregate UI. UI is an owner service, not a Component. The type table is null."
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

    /// @brief 生成された型表・名前表が ManagedNativeComponentKinds.inl の各行 (kind・C++ 型・C# 型) と一致する。
    static void GeneratedTablesMatchNativeKindTable()
    {
        string source = ReadRepoFile("Projects/Engine/src/Scene/Managed/Objects/ManagedNativeComponentKinds.inl");
        Dictionary<uint, (string CppType, string CsType)> table = ReadNativeKindTable(source);
        HashSet<uint> expected = NamedKinds().ToHashSet();
        Program.Check(table.Keys.ToHashSet().SetEquals(expected),
            $"ManagedNativeComponentKinds.inl lists kinds [{string.Join(",", table.Keys.Order())}], but the contract expects [{string.Join(",", expected.Order())}].");
        foreach (uint kind in expected) {
            Type? type = NativeComponentFactory.GetType(kind);
            Program.Check(type is not null && type.Name == table[kind].CsType,
                $"Kind {kind} ({(NativeComponentKind)kind}): the generated type table lists {type?.Name} but ManagedNativeComponentKinds.inl uses {table[kind].CsType}.");
            string? name = NativeComponentFactory.NativeName(kind);
            Program.Check(name == table[kind].CppType, $"Kind {kind} ({(NativeComponentKind)kind}): the generated name table lists {name} but ManagedNativeComponentKinds.inl uses {table[kind].CppType}.");
        }
    }

    /// @brief 保存済み token の復元が、全 kind で表の facade 型を生成する。
    /// @note TRANSFORM は owner の ObjectId と一致する token のときだけ owner.Transform を返す。UI・範囲外・token 0 は null。
    static void CreateBuildsTheListedFacadeForEveryKind()
    {
        GameObject owner = new(202, 42, "owner");
        for (uint kind = 0; kind < Count; kind++) {
            Type? type = NativeComponentFactory.GetType(kind);
            if (type is null) {
                continue;
            }
            Program.Check(NativeComponentFactory.Create(type, owner, 0) is null, $"Kind {kind} ({(NativeComponentKind)kind}): Create must return null for token 0.");
            if (kind == (uint)NativeComponentKind.TRANSFORM) {
                Program.Check(ReferenceEquals(NativeComponentFactory.Create(type, owner, owner.ObjectId), owner.Transform),
                    "Create must return the owner's Transform for the owner's ObjectId token.");
                Program.Check(NativeComponentFactory.Create(type, owner, owner.ObjectId + 1) is null, "Create must reject a Transform token of another object.");
                continue;
            }
            Component? created = NativeComponentFactory.Create(type, owner, 7);
            Program.Check(created is not null && created.GetType() == type,
                $"Kind {kind} ({(NativeComponentKind)kind}): Create built {created?.GetType().Name ?? "null"} instead of {type.Name}.");
        }
        Program.Check(NativeComponentFactory.Create(typeof(Script), owner, 7) is null, "Create must return null for a type without a kind.");
    }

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

    /// @brief ManagedNativeComponentKinds.inl の FBZZ_MANAGED_COMPONENT_KIND(KIND_NAME, CppType, CsType) 行から kind と 2 つの型名を読む。
    static Dictionary<uint, (string CppType, string CsType)> ReadNativeKindTable(string source)
    {
        var result = new Dictionary<uint, (string CppType, string CsType)>();
        foreach (Match match in Regex.Matches(source, @"^FBZZ_MANAGED_COMPONENT_KIND\(\s*(\w+),\s*(\w+),\s*(\w+)\s*\)", RegexOptions.Multiline)) {
            Program.Check(Enum.TryParse(match.Groups[1].Value, out NativeComponentKind parsed) && Enum.IsDefined(parsed),
                $"ManagedNativeComponentKinds.inl names {match.Groups[1].Value}, which is not a ManagedNativeComponentKind enumerator.");
            uint kind = (uint)parsed;
            Program.Check(result.TryAdd(kind, (match.Groups[2].Value, match.Groups[3].Value)), $"ManagedNativeComponentKinds.inl lists kind {kind} ({parsed}) more than once.");
        }
        Program.Check(result.Count > 0, "ManagedNativeComponentKinds.inl yielded no entries; update this parser with the refactor.");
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
