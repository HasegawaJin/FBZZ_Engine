/// @file    AgentLintGraphicsPassInputsTests.mjs
/// @brief   描画パスが入力全体 (RenderViewInputs)・旧ハンドル表・IRenderPass の直接継承へ戻らないための規則の検証。
/// @author  Hasegawa Jin
/// @date    2026-12-07
import assert from 'node:assert/strict';
import test from 'node:test';
import {
    CheckPassInputsTree, FindDirectRenderPasses, FindPassHandlesTypes, FindViewInputsCasts, FindViewInputsIncludes,
} from '../../DevTools/AgentLint/graphicsPassInputs.mjs';
import { LintContent } from '../../DevTools/AgentLint/lint.mjs';

const GRAPHICS_PASS = 'Projects/Graphics/src/Features/PostProcess/ExamplePass.cpp';
const ENGINE_PASS = 'Projects/Engine/src/Rendering/Passes/Debug/ExamplePass.cpp';
const INCLUDE = '#include <Graphics/Frame/Passes/RenderViewInputs.hpp>\n';

test('a pass implementation must not include RenderViewInputs.hpp', () => {
    assert.deepEqual(FindViewInputsIncludes(GRAPHICS_PASS, INCLUDE).map(v => v.line), [1]);
    assert.deepEqual(FindViewInputsIncludes(ENGINE_PASS, '#pragma once\n#include <Engine/Rendering/Passes/RenderViewInputs.hpp>\n').map(v => v.line), [2]);
});

test('headers and files outside the pass directories may include it', () => {
    assert.deepEqual(FindViewInputsIncludes('Projects/Graphics/include/Graphics/Frame/Passes/ViewCore.hpp', INCLUDE), []);
    assert.deepEqual(FindViewInputsIncludes('Projects/Engine/src/Rendering/RenderSystem.cpp', INCLUDE), []);
    assert.deepEqual(FindViewInputsIncludes('Projects/Tests/Graphics/Auto/Example.cpp', INCLUDE), []);
});

test('an allowlisted file may include it', () => {
    assert.deepEqual(FindViewInputsIncludes('Projects/Graphics/src/Features/Geometry/Animation/BakedBoneReplay.cpp', INCLUDE), []);
    assert.deepEqual(FindViewInputsIncludes('Projects/Engine/src/Rendering/Passes/Geometry/SceneGeometryPasses.hpp', INCLUDE), []);
});

test('static_cast to RenderViewInputs is reported, a cast to a base part is not', () => {
    assert.deepEqual(FindViewInputsCasts(GRAPHICS_PASS, 'auto& all = static_cast<const RenderViewInputs&>(ctx);\n').map(v => v.line), [1]);
    assert.deepEqual(FindViewInputsCasts(GRAPHICS_PASS, 'auto& all = static_cast<const fbzz::renderer::RenderViewInputs&>(ctx);\n').map(v => v.line), [1]);
    assert.deepEqual(FindViewInputsCasts(GRAPHICS_PASS, 'auto& layout = static_cast<const RenderViewLayout&>(ctx);\n'), []);
    assert.deepEqual(FindViewInputsCasts(GRAPHICS_PASS, '// static_cast<const RenderViewInputs&>(ctx) は使わない\n'), []);
});

test('a new *PassHandles type is reported', () => {
    assert.deepEqual(FindPassHandlesTypes(GRAPHICS_PASS, 'struct ExamplePassHandles {\n};\n').map(v => v.line), [1]);
    assert.deepEqual(FindPassHandlesTypes(GRAPHICS_PASS, 'class FBZZ_GRAPHICS_API BloomPassHandles final {};\n').map(v => v.line), [1]);
    assert.deepEqual(FindPassHandlesTypes(GRAPHICS_PASS, '// ExamplePassHandles は廃止した\nstruct ExamplePassInputs {};\n'), []);
});

test('a class that inherits IRenderPass directly is reported unless it is allowlisted', () => {
    assert.deepEqual(FindDirectRenderPasses(GRAPHICS_PASS, 'class ExamplePass final : public IRenderPass {\n').map(v => [v.line, v.name]), [[1, 'ExamplePass']]);
    assert.deepEqual(FindDirectRenderPasses(GRAPHICS_PASS, 'class FBZZ_GRAPHICS_API ExamplePass : public renderer::IRenderPass {\n').map(v => v.name), ['ExamplePass']);
    assert.deepEqual(FindDirectRenderPasses(GRAPHICS_PASS, 'class LambdaPass final : public IRenderPass {\n'), []);
    assert.deepEqual(FindDirectRenderPasses(GRAPHICS_PASS, 'class AuxiliaryViewPass final : public IRenderPass {\n').map(v => v.name), ['AuxiliaryViewPass'],
        'AuxiliaryViewPass は RenderPassWith へ移したので、許可表に無い');
    assert.deepEqual(FindDirectRenderPasses(GRAPHICS_PASS, 'class ExamplePass final : public RenderPassWith<ExamplePass> {\n'), []);
});

test('lint reports the include, handle and direct inheritance rules as errors', () => {
    const header = '/// @file    ExamplePass.hpp\n/// @brief   例。\n/// @author  Hasegawa Jin\n/// @date    2026-12-07\n';
    const source = `${header}#pragma once\n${INCLUDE}struct ExamplePassHandles {};\nclass ExamplePass final : public IRenderPass {};\n`;
    const findings = LintContent(GRAPHICS_PASS.replace('.cpp', '.hpp'), source);
    const pick = rule => findings.filter(finding => finding.rule === rule).map(({ severity, line }) => [severity, line]);
    assert.deepEqual(pick('pass-view-inputs-include'), [['error', 6]]);
    assert.deepEqual(pick('pass-handles-type'), [['error', 7]]);
    assert.deepEqual(pick('pass-direct-irenderpass'), [['error', 8]]);
});

test('the source tree has no violations', () => {
    assert.deepEqual(CheckPassInputsTree(), []);
});
