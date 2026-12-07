/// @file    AgentLintGraphicsLayersTests.mjs
/// @brief   Graphics の層 (Features → Frame → RHI) の向きを検査する規則の検証。
/// @author  Hasegawa Jin
/// @date    2026-12-08
import assert from 'node:assert/strict';
import test from 'node:test';
import { CheckGraphicsTree, FindGraphicsLayerViolations, GraphicsLayerOf } from '../../DevTools/AgentLint/graphicsLayers.mjs';
import { LintContent } from '../../DevTools/AgentLint/lint.mjs';

const RHI_HEADER = 'Projects/Graphics/include/Graphics/RHI/Resources/Example.hpp';
const FRAME_HEADER = 'Projects/Graphics/include/Graphics/Frame/RenderData/Example.hpp';
const FEATURES_SOURCE = 'Projects/Graphics/src/Features/Geometry/Example.cpp';

test('files are assigned to a layer by their directory', () => {
    assert.equal(GraphicsLayerOf(RHI_HEADER), 'RHI');
    assert.equal(GraphicsLayerOf(FRAME_HEADER), 'Frame');
    assert.equal(GraphicsLayerOf(FEATURES_SOURCE), 'Features');
    assert.equal(GraphicsLayerOf('Projects/Graphics/include/Graphics/Api.hpp'), null);
    assert.equal(GraphicsLayerOf('Projects/Engine/src/Example.cpp'), null);
});

test('includes toward a higher layer are violations', () => {
    const rhiReadsFrame = '#include <Graphics/Frame/View/Camera.hpp>\n';
    assert.deepEqual(FindGraphicsLayerViolations(RHI_HEADER, rhiReadsFrame).map(v => [v.line, v.from, v.to]), [[1, 'RHI', 'Frame']]);

    const rhiReadsFeatures = '#pragma once\n#include "Graphics/Features/Geometry/Lighting/ShadowPass.hpp"\n';
    assert.deepEqual(FindGraphicsLayerViolations(RHI_HEADER, rhiReadsFeatures).map(v => [v.line, v.from, v.to]), [[2, 'RHI', 'Features']]);

    const frameReadsFeatures = '#include <Graphics/Features/Pipeline/RenderPipeline.hpp>\n';
    assert.deepEqual(FindGraphicsLayerViolations(FRAME_HEADER, frameReadsFeatures).map(v => [v.line, v.from, v.to]), [[1, 'Frame', 'Features']]);
});

test('relative includes are resolved before the layer is compared', () => {
    const upward = '#include "../../Features/Geometry/Example.hpp"\n';
    assert.equal(FindGraphicsLayerViolations('Projects/Graphics/src/RHI/Resources/Example.cpp', upward).length, 1);
    const sameLayer = '#include "../Geometry/Example.hpp"\n';
    assert.equal(FindGraphicsLayerViolations('Projects/Graphics/src/RHI/Resources/Example.cpp', sameLayer).length, 0);
});

test('includes toward the same or a lower layer and outside Graphics are allowed', () => {
    const downward = [
        '#include <Graphics/Api.hpp>',
        '#include <Graphics/RHI/Resources/ResourceHandle.hpp>',
        '#include <Graphics/Frame/View/Camera.hpp>',
        '#include <Math/LinearAlgebra/Vector3.hpp>',
        '#include <vector>',
    ].join('\n');
    assert.deepEqual(FindGraphicsLayerViolations(FEATURES_SOURCE, downward), []);
    assert.deepEqual(FindGraphicsLayerViolations('Projects/Engine/src/Example.cpp', '#include <Graphics/Features/Pipeline/RenderPipeline.hpp>'), []);
});

test('lint reports a layer violation as an error', () => {
    const source = '/// @file    Example.hpp\n/// @brief   例。\n/// @author  Hasegawa Jin\n/// @date    2026-12-08\n#pragma once\n#include <Graphics/Frame/View/Camera.hpp>\n';
    const findings = LintContent(RHI_HEADER, source).filter(finding => finding.rule === 'graphics-layer');
    assert.deepEqual(findings.map(({ severity, line }) => [severity, line]), [['error', 6]]);
});

test('the Graphics tree has no upward includes', () => {
    assert.deepEqual(CheckGraphicsTree(), []);
});
