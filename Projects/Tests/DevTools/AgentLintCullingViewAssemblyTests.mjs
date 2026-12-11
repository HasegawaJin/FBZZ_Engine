/// @file    AgentLintCullingViewAssemblyTests.mjs
/// @brief   検証用の別カメラ (occlusionCamera) を判定ビューの組み立てだけが読む規則の検証。
/// @author  Hasegawa Jin
/// @date    2026-12-11
import assert from 'node:assert/strict';
import test from 'node:test';
import { CheckCullingViewAssemblyTree, FindOcclusionCameraReferences } from '../../DevTools/AgentLint/cullingViewAssembly.mjs';
import { LintContent } from '../../DevTools/AgentLint/lint.mjs';

const GRAPHICS_PASS = 'Projects/Graphics/src/Features/Geometry/ExamplePass.cpp';
const ENGINE_FILE = 'Projects/Engine/src/Rendering/ExampleSystem.cpp';

test('a pass that branches on the verification camera is reported', () => {
    assert.deepEqual(FindOcclusionCameraReferences(GRAPHICS_PASS, 'if (visibility.occlusion.occlusionCamera) {\n}\n').map(v => v.line), [1]);
    assert.deepEqual(FindOcclusionCameraReferences(ENGINE_FILE, 'int a = 0;\npassCtx.occlusionCamera = camera;\n').map(v => v.line), [2]);
    assert.deepEqual(FindOcclusionCameraReferences(GRAPHICS_PASS, 'const Camera& camera = OcclusionCamera(view);\n').map(v => v.line), [1]);
});

test('comments, other names and files outside the scan roots are not reported', () => {
    assert.deepEqual(FindOcclusionCameraReferences(GRAPHICS_PASS, '// 別カメラ (occlusionCamera) は組み立てだけが読む\n/// @note occlusionCamera\n'), []);
    assert.deepEqual(FindOcclusionCameraReferences(GRAPHICS_PASS, 'const bool terrain = culling.cullingView.terrainOccluders;\nint occlusionCameraCount = 0;\n'), []);
    assert.deepEqual(FindOcclusionCameraReferences('Projects/Tests/Graphics/Auto/Geometry/OcclusionCameraTests.cpp', 'context.occlusionCamera = &camera;\n'), []);
    assert.deepEqual(FindOcclusionCameraReferences('Docs/design/view-culling.md', 'occlusionCamera\n'), []);
});

test('the culling view assembly may read the verification camera', () => {
    const source = 'RenderCullingView MakeRenderCullingView(const Camera& drawCamera, const Camera* occlusionCamera, float x, float y);\n';
    assert.deepEqual(FindOcclusionCameraReferences('Projects/Graphics/include/Graphics/Frame/Culling/RenderCullingView.hpp', source), []);
    assert.deepEqual(FindOcclusionCameraReferences('Projects/Graphics/src/Frame/Culling/RenderCullingView.cpp', source), []);
});

test('lint reports the reference as an error', () => {
    const header = '/// @file    ExamplePass.cpp\n/// @brief   例。\n/// @author  Hasegawa Jin\n/// @date    2026-12-11\n';
    const findings = LintContent(GRAPHICS_PASS, `${header}const bool separate = view.occlusion.occlusionCamera != nullptr;\n`);
    const picked = findings.filter(finding => finding.rule === 'occlusion-camera-outside-assembly').map(({ severity, line }) => [severity, line]);
    assert.deepEqual(picked, [['error', 5]]);
});

test('the source tree has no violations', () => {
    assert.deepEqual(CheckCullingViewAssemblyTree(), []);
});
