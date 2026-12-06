/// @file    AgentLintCoroutineTests.mjs
/// @brief   co_await 等の中断構文と標準 coroutine ABI を、パスによらず常に拒否する。
/// @author  Hasegawa Jin
/// @date    2026-10-31
import assert from 'node:assert/strict';
import test from 'node:test';
import {LintContent} from '../../DevTools/AgentLint/lint.mjs';

const target='Projects/Engine/src/Scene/Example.cpp';
const findings=(path,source)=>LintContent(path,source).filter(f=>/coroutine/.test(f.rule));

test('Suspension keywords are always rejected',()=>{
    for(const keyword of ['co_await Wait()','co_return','co_yield 1']) {
        assert.ok(findings(target,'void Bad(){ '+keyword+'; }').some(f=>f.rule==='no-coroutine'));
    }
});
test('Former implementation paths are not exempt',()=>{
    for(const path of ['Projects/Engine/src/Scene/Scripting/CoroutineFrameLoop.cpp','Projects/Engine/include/Engine/Scene/Scripting/Coroutine.hpp']) {
        assert.ok(findings(path,'void Bad(){ co_await Wait(); }').some(f=>f.rule==='no-coroutine'));
        assert.ok(findings(path,'#include <coroutine>').some(f=>f.rule==='no-coroutine-header'));
    }
});
test('Independent standard coroutine machinery is rejected',()=>{
    assert.ok(findings(target,'#include <coroutine>').some(f=>f.rule==='no-coroutine-header'));
    assert.ok(findings(target,'#include "coroutine"').some(f=>f.rule==='no-coroutine-header'));
    assert.ok(findings(target,'std::coroutine_handle<> handle;').some(f=>f.rule==='no-native-coroutine'));
    assert.ok(findings(target,'std :: coroutine_handle<> handle;').some(f=>f.rule==='no-native-coroutine'));
    assert.ok(findings(target,'std::suspend_always Wait();').some(f=>f.rule==='no-native-coroutine'));
});
test('Comments and string literals are not suspension expressions',()=>{
    assert.deepEqual(findings(target,'/// @note co_await example\nconst char* text="co_return std::coroutine_handle";'),[]);
    assert.deepEqual(findings(target,'/*\n#include <coroutine>\n*/'),[]);
    assert.deepEqual(findings(target,'const char* text=R"(\n#include <coroutine>\n)";'),[]);
});
