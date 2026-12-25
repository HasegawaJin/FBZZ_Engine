/// @file    GeneratorAndSourceDiscoveryTests.cs
/// @brief   source generator の契約と、ソース発見・安定 manifest の実 Host 検証。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.Json;
using Fbzz.ManagedHost;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Fbzz;

namespace Fbzz.ManagedTests;

internal static class GeneratorAndSourceDiscoveryTests
{
    internal static (string Name, Action Test)[] Cases =>
    [
        ("GeneratorContracts", GeneratorContracts),
        ("SourceDiscoveryAndStableManifest", SourceDiscoveryAndStableManifest)
    ];

    /// @brief Source declaration generation and the limited Inspector-field warning suppressor must pass their real Roslyn tests.
    static void GeneratorContracts()
        => Program.Check(Fbzz.ScriptGeneratorTests.GeneratorTests.RunAll() == 0, "Source declaration generation and the limited Inspector-field warning suppressor must pass their real Roslyn tests.");

    /// @brief Source discovery must read generated declarations without loading a game context.
    static void SourceDiscoveryAndStableManifest()
    {
        IReadOnlyList<ScriptSourceEntry> sources = ScriptManifest.ReadSources(Program.FixturePath("V1"));
        Program.Check(sources.Count != 0 && sources.All((ScriptSourceEntry entry) => entry.Sources.Count != 0), "Source discovery must read generated declarations without loading a game context.");
        Program.Check(sources.Any((ScriptSourceEntry entry) => entry.ClrName == "ManagedFixtures.UppercaseSourceComponent"
            && entry.Sources.Any((ScriptSourceInfo source) => source.Path.EndsWith(".CS", StringComparison.Ordinal))),
            "A compiler-generated source attribute with uppercase .CS must pass the same Host validation as Windows source import.");
        string path = PublishFixture(Directory.CreateTempSubdirectory("fbzz-manifest-test-").FullName, out string manifest);
        using ManagedScriptRuntime runtime = new(new Program.RecordingBridge());
        Program.Check(runtime.LoadCandidate(path, 1).Success, "An exact source/type manifest must prepare a published candidate.");
        ScriptTypeDescriptor health = runtime.GetCatalog(1)!.Find("ManagedFixtures.HealthComponent")!;
        Program.Check(health.PersistentId.StartsWith("cs:", StringComparison.Ordinal) && runtime.CreateInstance(1, health.PersistentId, 101, out _).Success,
            "Persistent type IDs must resolve independently of CLR lookup names.");
        string invalid = manifest.Replace(sources[0].Sources[0].ContentHash, new string('0', 64), StringComparison.Ordinal);
        File.WriteAllText(path + ".scripts.json", invalid);
        Program.Check(runtime.LoadCandidate(path, 2).Status == BridgeStatus.LOAD_FAILED && runtime.GetCatalog(1) is not null,
            "Source mismatch must reject the entire candidate while retaining the old catalog.");
        Program.Check(runtime.LoadCandidate(Program.FixturePath("V2"), 3).Status == BridgeStatus.LOAD_FAILED,
            "A normal game load must not silently downgrade an absent manifest to internal type IDs.");
    }

    /// @brief フィクスチャーを、マニフェスト付きの公開済みゲームの形で置く。
    /// @return 置いた DLL のパス。
    internal static string PublishFixture(string directory, out string manifest)
    {
        // DLL とデバッグ情報を写す。
        Directory.CreateDirectory(directory);
        string path = Path.Combine(directory, "Fbzz.ManagedFixtures.dll");
        File.Copy(Program.FixturePath("V1"), path, overwrite: true);
        string pdb = Path.ChangeExtension(Program.FixturePath("V1"), ".pdb");
        if (File.Exists(pdb)) File.Copy(pdb, Path.ChangeExtension(path, ".pdb"), overwrite: true);
        // コンパイル時に埋め込まれたソースの情報と一致するマニフェストを書く。
        object[] types = ScriptManifest.ReadSources(path).Select((ScriptSourceEntry entry, int index) => (object)new
        {
            id = "cs:" + (index + 1).ToString("x32", CultureInfo.InvariantCulture),
            clrName = entry.ClrName,
            primarySource = entry.Sources[0].Path,
            sources = entry.Sources.Select((ScriptSourceInfo source) => new { path = source.Path, line = source.Line, contentHash = source.ContentHash })
        }).ToArray();
        manifest = JsonSerializer.Serialize(new { schemaVersion = 1, assemblyName = "Fbzz.ManagedFixtures", types });
        File.WriteAllText(path + ".scripts.json", manifest);
        return path;
    }
}
