/// @file    AgentLintHookTests.mjs
/// @brief   AI クライアントから渡る編集通知と検査結果の入出力を確認する。
/// @author  Hasegawa Jin
/// @date    2026-12-04
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { copyFileSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import test from 'node:test';

function CreateHookFixture(context) {
    const root = mkdtempSync(path.join(tmpdir(), 'fbzz-agent-lint-'));
    context.after(() => rmSync(root, { recursive: true, force: true }));

    const repository = path.join(root, 'repo');
    const script = path.join(repository, 'Projects', 'DevTools', 'AgentLint', 'lint.mjs');
    mkdirSync(path.dirname(script), { recursive: true });
    copyFileSync(new URL('../../DevTools/AgentLint/lint.mjs', import.meta.url), script);
    // lint.mjs が読む同じディレクトリのルール (Graphics の層の向き・パスの入力の書き方・別カメラを読む場所) も写す。
    for (const rule of ['graphicsLayers.mjs', 'graphicsPassInputs.mjs', 'cullingViewAssembly.mjs']) {
        copyFileSync(new URL(`../../DevTools/AgentLint/${rule}`, import.meta.url), path.join(path.dirname(script), rule));
    }

    return {
        repository,
        write(file, source) {
            const destination = path.resolve(repository, file);
            mkdirSync(path.dirname(destination), { recursive: true });
            writeFileSync(destination, source);
        },
        run(option, payload) {
            const result = spawnSync(process.execPath, [script, option, '--all'], {
                cwd: repository,
                encoding: 'utf8',
                input: JSON.stringify(payload),
            });
            assert.ifError(result.error);
            return result;
        },
    };
}

test('Codex reports all existing files in a patch, including a moved file', (context) => {
    const fixture = CreateHookFixture(context);
    fixture.write('Projects/Example/New File.cpp', 'void Run() { throw 1; }\n');
    fixture.write('Projects/Example/Moved.cpp', 'void Run() { throw 2; }\n');
    fixture.write('Projects/Example/Unrelated.cpp', 'void Run() { throw 3; }\n');

    const result = fixture.run('--codex-hook', {
        cwd: path.join(fixture.repository, 'Projects'),
        tool_name: 'apply_patch',
        tool_input: {
            command: [
                '*** Begin Patch',
                '*** Add File: Example/New File.cpp',
                '+void Run() { throw 1; }',
                '*** Update File: Example/Old.cpp',
                '*** Move to: Example/Moved.cpp',
                '@@',
                '-void Run() {}',
                '+void Run() { throw 2; }',
                '*** End Patch',
            ].join('\r\n'),
        },
    });

    assert.equal(result.status, 0, result.stderr);
    const output = JSON.parse(result.stdout);
    assert.equal(output.decision, 'block');
    assert.match(output.reason, /ERROR Projects\/Example\/New File\.cpp:1 no-throw/);
    assert.match(output.reason, /ERROR Projects\/Example\/Moved\.cpp:1 no-throw/);
    assert.doesNotMatch(output.reason, /Old\.cpp|Unrelated\.cpp/);
});

test('Codex returns warnings as context and ignores deleted and out-of-repository paths', (context) => {
    const fixture = CreateHookFixture(context);
    fixture.write('Projects/Example/Warning.cpp', [
        '/// @file    Warning.cpp',
        '/// @brief   キャストを検査する。',
        '/// @author  Hasegawa Jin',
        '/// @date    2026-12-04',
        'void* Convert(int* input) { return reinterpret_cast<void*>(input); }',
    ].join('\n'));
    fixture.write('../Projects/Outside.cpp', 'void Run() { throw 1; }\n');
    const command = [
        '*** Begin Patch',
        '*** Update File: Projects/Example/Warning.cpp',
        '*** Delete File: Projects/Example/Deleted.cpp',
        '*** Add File: ../Projects/Outside.cpp',
        '*** End Patch',
    ].join('\n');

    const payload = { cwd: fixture.repository, tool_name: 'apply_patch', tool_input: { command } };
    const result = fixture.run('--codex-hook', payload);
    assert.equal(result.status, 0, result.stderr);
    const output = JSON.parse(result.stdout);
    assert.equal(output.decision, undefined);
    assert.equal(output.hookSpecificOutput.hookEventName, 'PostToolUse');
    assert.match(output.hookSpecificOutput.additionalContext, /warn-reinterpret-cast/);
    assert.doesNotMatch(output.hookSpecificOutput.additionalContext, /Deleted\.cpp|Outside\.cpp/);

    const otherTool = fixture.run('--codex-hook', { ...payload, tool_name: 'Bash' });
    assert.equal(otherTool.status, 0);
    assert.equal(otherTool.stdout, '');
});

test('Claude Code still receives errors over stderr and exit code 2', (context) => {
    const fixture = CreateHookFixture(context);
    fixture.write('Projects/Example/Example.cpp', 'void Run() { throw 1; }\n');

    const result = fixture.run('--hook', { tool_input: { file_path: 'Projects/Example/Example.cpp' } });

    assert.equal(result.status, 2);
    assert.equal(result.stdout, '');
    assert.match(result.stderr, /ERROR Projects\/Example\/Example\.cpp:1 no-throw/);
});
