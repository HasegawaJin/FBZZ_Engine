/// @file    AgentBuildConflictTests.mjs
/// @brief   AgentBuild の競合判定が、出力を取り合うビルドだけを待つことと、検査つきのビルドが出力を分けることを確認する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { setTimeout as Delay } from 'node:timers/promises';

const POWERSHELL = process.platform === 'win32' ? 'powershell' : 'pwsh';

// 実機のプロセス一覧・dotnet・cmake を差し替える。AgentBuild 本体は書き換えずにそのまま実行する。
const PRELUDE = `
$ErrorActionPreference = 'Stop'
function Get-CimInstance {
    if ($env:FBZZ_TEST_CIM_FAILS) { throw 'CIM is unavailable' }
    foreach ($process in ($env:FBZZ_TEST_PROCESSES | ConvertFrom-Json)) { $process }
}
function Get-Process {
    foreach ($process in ($env:FBZZ_TEST_PROCESSES | ConvertFrom-Json)) {
        [pscustomobject]@{ ProcessName = $process.Name.Replace('.exe', ''); Id = $process.ProcessId }
    }
}
function dotnet {
    $output = [array]::IndexOf($args, '--output')
    if ($output -ge 0) {
        [void][System.IO.Directory]::CreateDirectory($args[$output + 1])
        [System.IO.File]::WriteAllText((Join-Path $args[$output + 1] 'Fbzz.ManagedBuildTasks.dll'), '')
        [System.IO.File]::WriteAllText((Join-Path $args[$output + 1] 'ManagedIncremental.targets'), '')
    }
    foreach ($argument in $args) {
        if ($argument -like '-p:FbzzManagedInputReceipt=*') { [System.IO.File]::WriteAllText($argument.Split('=')[1], '') }
    }
    $global:LASTEXITCODE = 0
}
function cmake {
    [System.IO.File]::AppendAllText($env:FBZZ_TEST_CMAKE_STARTED, ($args -join ' ') + "\`n")
    while (-not [System.IO.File]::Exists($env:FBZZ_TEST_CMAKE_RELEASE)) { Start-Sleep -Milliseconds 50 }
    $global:LASTEXITCODE = 0
}
function ctest {
    [Console]::Out.WriteLine('CTEST ' + ($args -join ' '))
    $global:LASTEXITCODE = 0
}
`;

/**
 * @note 配布 SDK またはソースツリーの最小の置き場所を作る。
 * @note ゲームの csproj はどちらでも置き場所の外に置く。
 */
function CreateBuildFixture(context, { installedSdk }) {
    const root = realpathSync.native(mkdtempSync(path.join(tmpdir(), 'fbzz-agent-build-')));
    context.after(() => rmSync(root, { recursive: true, force: true }));

    const engine = path.join(root, 'Engine');
    const game = path.join(root, 'Game', 'Game.Scripts.csproj');
    const engineProject = path.join(engine, 'Projects', 'Managed', 'Fbzz.ScriptApi', 'Fbzz.ScriptApi.csproj');
    const Write = (file, source = '') => {
        mkdirSync(path.dirname(file), { recursive: true });
        writeFileSync(file, source);
    };
    const script = path.join(engine, 'Tools', 'AgentBuild.ps1');
    mkdirSync(path.dirname(script), { recursive: true });
    copyFileSync(new URL('../../../Tools/AgentBuild.ps1', import.meta.url), script);
    Write(path.join(engine, 'Tools', 'VsEnvironment.ps1'), 'function Import-VisualStudioEnvironment { }');
    Write(path.join(engine, 'Projects', 'Managed', 'global.json'), '{}');
    Write(path.join(engine, 'Projects', 'Managed', 'Directory.Build.props'), '<Project />');
    Write(path.join(engine, 'Projects', 'Managed', 'Authoring', 'ManagedStarter', 'Fbzz.ScriptBuild.props'), '<Project />');
    Write(path.join(engine, 'Projects', 'Managed', 'Fbzz.ManagedBuildTasks', 'Fbzz.ManagedBuildTasks.csproj'), '<Project />');
    Write(path.join(engine, 'build', 'VisualStudio', 'CMakeCache.txt'));
    Write(engineProject, '<Project />');
    Write(game, '<Project />');
    if (installedSdk) {
        Write(path.join(engine, 'fbzz-sdk.toml'));
        Write(path.join(engine, 'bin', 'Release', 'Managed', 'Fbzz.ManagedBuildTasks.dll'));
        Write(path.join(engine, 'bin', 'Release', 'Managed', 'ManagedIncremental.targets'));
    }

    const prelude = path.join(root, 'Prelude.ps1');
    writeFileSync(prelude, PRELUDE);
    const started = path.join(root, 'cmake-started');
    const release = path.join(root, 'cmake-release');
    const Command = (args, processes, cimFails, preset = 'release') => ({
        arguments: ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command',
            `. '${prelude}'; & '${script}' ${args.map((argument) => `'${argument}'`).join(' ')} -Preset ${preset}; exit $LASTEXITCODE`],
        options: {
            encoding: 'utf8',
            env: { ...process.env, FBZZ_TEST_PROCESSES: JSON.stringify(processes), FBZZ_TEST_CIM_FAILS: cimFails ? '1' : '',
                FBZZ_TEST_CMAKE_STARTED: started, FBZZ_TEST_CMAKE_RELEASE: release },
        },
    });
    return {
        engine,
        game,
        engineProject,
        run(args, processes = [], { cimFails = false, preset = 'release' } = {}) {
            const command = Command(args, processes, cimFails, preset);
            const result = spawnSync(POWERSHELL, command.arguments, command.options);
            assert.ifError(result.error);
            return { status: result.status, output: result.stdout + result.stderr };
        },
        /** @note cmake を待たせずに 1 回ビルドし、cmake へ渡った引数を呼ばれた順に返す。 */
        cmakeCallsOf(args, preset) {
            writeFileSync(release, '');
            AssertBuilt(this.run(args, [], { preset }));
            return readFileSync(started, 'utf8').trim().split('\n').map((line) => line.replaceAll('\\', '/'));
        },
        /** @note C++ のビルドを始め、共有の入口を持ったまま止める。戻り値を呼ぶと最後まで進める。 */
        async holdNativeBuild() {
            const command = Command(['build', 'FBZZEngine'], [], false);
            const child = spawn(POWERSHELL, command.arguments, command.options);
            const exited = new Promise((resolve) => child.once('exit', resolve));
            for (let attempt = 0; attempt < 400 && !existsSync(started); ++attempt) await Delay(50);
            assert.ok(existsSync(started), 'native build did not start');
            return async () => {
                writeFileSync(release, '');
                return exited;
            };
        },
    };
}

function Process(name, commandLine) {
    return { Name: name, ProcessId: 4242, CommandLine: commandLine };
}

const NATIVE_BUILD = [
    Process('cmake.exe', 'cmake --build K:\\Engine\\build\\VisualStudio --config Release --parallel 1'),
    Process('MSBuild.exe', 'MSBuild.exe FBZZEngine.vcxproj /p:Configuration=Release'),
    Process('cl.exe', 'cl.exe /c /MP12 World.cpp'),
    Process('link.exe', 'link.exe /OUT:FBZZEngine.dll'),
    Process('ctest.exe', 'ctest --test-dir build/VisualStudio -C Release'),
];

function AssertBuilt(result) {
    assert.match(result.output, /RESULT ok/);
    assert.equal(result.status, 0);
}

function AssertBusy(result) {
    assert.match(result.output, /RESULT busy/);
    assert.equal(result.status, 2);
}

/// @brief 配布 SDK のゲーム C# ビルドは、C++ のコンパイル・リンク・テストが動いていても完了する。
test('SDK game build completes while a native build is running', (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: true });
    AssertBuilt(fixture.run(['managed-build', fixture.game], NATIVE_BUILD));
});

/// @brief 無関係な場所の dotnet ビルドも、ゲーム C# ビルドを止めない。
test('SDK game build ignores a dotnet build of an unrelated project', (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: true });
    AssertBuilt(fixture.run(['managed-build', fixture.game], [Process('dotnet.exe', 'dotnet build D:\\Other\\Other.csproj')]));
});

/// @brief 同じ csproj をビルド中の dotnet は obj を取り合うため、区切り文字と大文字小文字が違っても待つ。
test('SDK game build waits for another build of the same project', (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: true });
    const project = fixture.game.replaceAll('\\', '/').toUpperCase();
    AssertBusy(fixture.run(['managed-build', fixture.game], [Process('dotnet.exe', `dotnet build "${project}"`)]));
});

/// @brief 使っている SDK を書き換えている cmake --install は待ち、別の SDK への公開は待たない。
test('SDK game build waits only while its own SDK is being installed', (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: true });
    const Install = (prefix) => [Process('cmake.exe', `cmake.exe --install K:/Engine/build/VisualStudio --config Release --prefix ${prefix}`)];
    AssertBusy(fixture.run(['managed-build', fixture.game], Install(fixture.engine)));
    AssertBuilt(fixture.run(['managed-build', fixture.game], Install('D:/OtherSdk')));
});

/// @brief コマンド行を読めないホストでは、対象を見分けられない dotnet を競合として扱う。
test('SDK game build treats an unreadable dotnet command line as a conflict', (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: true });
    AssertBusy(fixture.run(['managed-build', fixture.game], [Process('dotnet.exe', '')], { cimFails: true }));
});

/// @brief ソースツリーのゲーム C# ビルドは、C++ のビルドが共有の入口を保持している間も完了する。
test('source tree game build completes while a native build owns the shared entry', async (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: false });
    AssertBuilt(fixture.run(['managed-build', fixture.game]));
    const finishNativeBuild = await fixture.holdNativeBuild();
    const result = fixture.run(['managed-build', fixture.game], NATIVE_BUILD);
    assert.equal(await finishNativeBuild(), 0);
    AssertBuilt(result);
});

/// @brief ビルド用 task の作り直しは C++ のビルドと obj を共有するため、共有の入口が空くまで待つ。
test('source tree game build waits before rebuilding the shared build tasks', async (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: false });
    AssertBusy(fixture.run(['managed-build', fixture.game], NATIVE_BUILD));
    const finishNativeBuild = await fixture.holdNativeBuild();
    const result = fixture.run(['managed-build', fixture.game]);
    assert.equal(await finishNativeBuild(), 0);
    AssertBusy(result);
});

/// @brief エンジン自身の C# と C++ のビルドは同じ出力へ書くため、これまでどおり重なりを断る。
test('engine projects and native builds still refuse to overlap', (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: false });
    AssertBusy(fixture.run(['managed-build', fixture.engineProject], NATIVE_BUILD));
    AssertBusy(fixture.run(['managed-test'], NATIVE_BUILD));
    AssertBusy(fixture.run(['build', 'FBZZEngine'], NATIVE_BUILD));
    AssertBusy(fixture.run(['build', 'FBZZEngine'], [Process('dotnet.exe', `dotnet build ${fixture.game}`)]));
});

/// @brief メモリ破壊の検査つきビルドは専用のビルド先だけを使い、普段の成果物へ検査つきの DLL を混ぜない。
test('asan preset configures and builds in its own tree', (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: false });
    const calls = fixture.cmakeCallsOf(['build', 'FBZZTestsCoreAuto'], 'asan');
    assert.equal(calls.length, 2);
    assert.equal(calls[0], '--preset asan');
    assert.match(calls[1], /^--build \S+\/build\/AddressSanitizer --config Development /);
});

/// @brief 検査つきのテストは専用のビルド先で走り、C++ のメモリを使わないビルド道具と C# の検査を繰り返さない。
test('asan preset tests only the native suites in its own tree', (context) => {
    const fixture = CreateBuildFixture(context, { installedSdk: false });
    const CTestCall = (preset) => {
        const result = fixture.run(['test'], [], { preset });
        AssertBuilt(result);
        return result.output.replaceAll('\\', '/');
    };
    assert.match(CTestCall('asan'),
        /CTEST --test-dir \S+\/build\/AddressSanitizer -C Development .*--label-exclude \^\(Build\|Managed\)\$/);
    const ordinary = CTestCall('release');
    assert.match(ordinary, /CTEST --test-dir \S+\/build\/VisualStudio -C Release /);
    assert.doesNotMatch(ordinary, /--label-exclude/);
});
