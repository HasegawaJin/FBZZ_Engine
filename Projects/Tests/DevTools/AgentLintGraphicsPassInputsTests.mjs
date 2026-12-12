/// @file    AgentLintGraphicsPassInputsTests.mjs
/// @brief   描画パスと Features の関数が入力全体 (RenderViewInputs)・旧ハンドル表・IRenderPass の直接継承へ戻らないための規則の検証。
/// @author  Hasegawa Jin
/// @date    2026-12-07
import assert from 'node:assert/strict';
import test from 'node:test';
import {
    CheckPassInputsTree, FindDirectRenderPasses, FindFeaturesViewInputsReferences, FindGraphResourceLiterals, FindPassHandlesTypes,
    FindRawPassRegistrations, FindViewInputsCasts, FindViewInputsIncludes,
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
    assert.deepEqual(FindViewInputsIncludes('Projects/Engine/src/Rendering/Passes/Geometry/SceneGeometryPasses.hpp', INCLUDE), []);
    assert.deepEqual(FindViewInputsIncludes('Projects/Graphics/src/Features/Geometry/Animation/BakedBoneReplay.cpp', INCLUDE).map(v => v.line), [1],
        '骨の再生 (ReplayBakedBones) は ViewCore を受ける形にしたので、許可表に無い');
});

const FEATURES_HELPER = 'Projects/Graphics/src/Features/Geometry/Lighting/ExampleCapture.cpp';
const FEATURES_HEADER = 'Projects/Graphics/include/Graphics/Features/Geometry/Lighting/ExampleCapture.hpp';

test('a Features function that takes the whole RenderViewInputs is reported', () => {
    assert.deepEqual(FindFeaturesViewInputsReferences(FEATURES_HELPER, 'void Capture(const RenderViewInputs& ctx);\n').map(v => v.line), [1]);
    assert.deepEqual(FindFeaturesViewInputsReferences(FEATURES_HEADER, 'FBZZ_GRAPHICS_API bool Prepare(RenderViewInputs &ctx, int x);\n').map(v => v.line), [1]);
    assert.deepEqual(FindFeaturesViewInputsReferences(FEATURES_HELPER, 'void Capture(const fbzz::renderer::RenderViewInputs& ctx);\n').map(v => v.line), [1]);
    assert.deepEqual(FindFeaturesViewInputsReferences(FEATURES_HELPER, 'struct Work {\n    const RenderViewInputs& ctx; ///< 入力。\n};\n').map(v => v.line), [2],
        'メンバーの参照も入力全体への依存になる');
});

test('a declaration split over several lines is found on the line that names the whole input', () => {
    const source = 'bool CaptureSurfaceView(\n    const RenderReflectionProbeInput& input,\n    const RenderViewInputs& context,\n    const Camera& camera);\n';
    assert.deepEqual(FindFeaturesViewInputsReferences(FEATURES_HELPER, source).map(v => v.line), [3]);
});

test('parts, comments, rvalue references and files outside Features are not reported', () => {
    assert.deepEqual(FindFeaturesViewInputsReferences(FEATURES_HELPER, 'void Capture(const GeometryDrawParts& parts, const ShadowSettings& shadow);\n'), []);
    assert.deepEqual(FindFeaturesViewInputsReferences(FEATURES_HELPER, '// 入力全体 (const RenderViewInputs&) は受け取らない\n'), []);
    assert.deepEqual(FindFeaturesViewInputsReferences(FEATURES_HELPER, 'void Take(RenderViewInputs&& moved);\n'), []);
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/include/Graphics/Frame/Passes/PartReader.hpp', 'explicit PartReader(const RenderViewInputs& ctx);\n'), []);
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Tests/Graphics/Auto/Example.cpp', 'void Run(const RenderViewInputs& ctx);\n'), []);
});

test('the assembly and the RayTracing extension hooks may take the whole input', () => {
    const source = 'void Build(RenderViewInputs& ctx);\n';
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/src/Features/Pipeline/View/ViewPipeline.cpp', source), []);
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/include/Graphics/Features/Pipeline/View/IRenderExtension.hpp', source), []);
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/src/Features/Pipeline/RenderPipeline.cpp', source), []);
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/include/Graphics/Features/Pipeline/RenderPipeline.hpp', source), []);
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/src/Features/RayTracing/RayTracingRenderExtension.cpp', source), []);
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/src/Features/RayTracing/Reflection/RayReflectionPipeline.cpp', source).map(v => v.line), [1],
        'RayTracing でも、IRenderExtension のフック以外は部品だけを受ける');
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/include/Graphics/Features/RayTracing/PathTracing/PathTracingPipeline.hpp', source).map(v => v.line), [1],
        'RayTracing の宣言も部品だけを受ける');
    assert.deepEqual(FindFeaturesViewInputsReferences('Projects/Graphics/src/Features/Pipeline/Geometry/GeometryPipeline.cpp', source).map(v => v.line), [1],
        'Pipeline の下でも、組み立て (View) と RenderPipeline 以外は許可しない');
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

test('a pass registered as a lambda is reported outside tests and the allowlist', () => {
    const viewPasses = 'Projects/Graphics/src/Features/Pipeline/View/ViewPostProcessPasses.cpp';
    assert.deepEqual(FindRawPassRegistrations(viewPasses, '        pipeline.AddRawPass("SelectionOutline", std::move(accesses),\n').map(v => v.line), [1],
        '選択の輪郭は SelectionOutlinePass にしたので、ラムダでの登録は許さない');
    assert.deepEqual(FindRawPassRegistrations(ENGINE_PASS, 'm_pipeline->AddRawPass(name, reads, writes, execute);\n').map(v => v.line), [1]);
    assert.deepEqual(FindRawPassRegistrations(GRAPHICS_PASS, 'entries.push_back(std::make_unique<renderer::LambdaPass>(name, accesses, fn, true));\n').map(v => v.line), [1]);
    assert.deepEqual(FindRawPassRegistrations(GRAPHICS_PASS, 'pipeline.AddPass<SelectionOutlinePass>(current, output);\n// AddRawPass(...) は使わない\n'), []);
});

test('only tests and the LambdaPass definition may register lambdas', () => {
    const source = 'pipeline.AddRawPass("Observer", [](PassBuilder& builder) { builder.Write(OUTPUT); }, [] {});\n';
    assert.deepEqual(FindRawPassRegistrations('Projects/Tests/Graphics/Auto/Example.cpp', source), []);
    assert.deepEqual(FindRawPassRegistrations('Projects/Graphics/src/Features/RayTracing/Scene/RayTracingScene.cpp', source).map(v => v.line), [1],
        'BLAS・TLAS の構築は RayBlasBuildPass・RayTlasBuildPass にしたので、ラムダの登録は許可しない');
    assert.deepEqual(FindRawPassRegistrations('Projects/Graphics/src/Features/RayTracing/PathTracing/PathTracingPipeline.cpp', source).map(v => v.line), [1],
        'パストレースの色と解決は RenderPassWith のパスにしたので、ラムダの登録は許可しない');
    assert.deepEqual(FindRawPassRegistrations('Projects/Graphics/include/Graphics/Features/Pipeline/RenderPipeline.hpp',
        'm_entries.push_back(std::make_unique<LambdaPass>(name, std::move(accesses), fn, allowCulling));\n'), []);
    assert.deepEqual(FindRawPassRegistrations('Projects/Graphics/src/Features/Pipeline/RenderPipeline.cpp', source).map(v => v.line), [1],
        '定義のヘッダー以外の Pipeline は許可しない');
});

test('a graph resource ID built from a string literal at the call site is reported', () => {
    assert.deepEqual(FindGraphResourceLiterals(GRAPHICS_PASS, 'builder.Read(GraphTextureId{"Bloom"});\n').map(v => v.line), [1]);
    assert.deepEqual(FindGraphResourceLiterals(GRAPHICS_PASS, 'pipeline.DeclareTarget(renderer::GraphTargetId("HDR"), handle, desc);\n').map(v => v.line), [1]);
    assert.deepEqual(FindGraphResourceLiterals(ENGINE_PASS, 'res.Texture(renderer::GraphResourceSeries<renderer::TextureTag>{"Chain"}.At(0));\n').map(v => v.line), [1]);
    assert.deepEqual(FindGraphResourceLiterals(GRAPHICS_PASS, 'const auto id = GraphResourceId<BufferTag>{ "Table" };\n').map(v => v.line), [1],
        'constexpr でないローカル変数も、名前付きの定数ではないので止める');
});

test('named constexpr constants, comments and tests may build an ID from a literal', () => {
    assert.deepEqual(FindGraphResourceLiterals('Projects/Graphics/include/Graphics/Frame/Resources/ResourceNames.hpp',
        'inline constexpr GraphTargetId HDR{"HDR"}; ///< HDR。\n'), []);
    assert.deepEqual(FindGraphResourceLiterals(GRAPHICS_PASS, 'constexpr renderer::GraphResourceSeries<renderer::RenderTargetTag> CAPTURES{"Capture"};\n'), []);
    assert.deepEqual(FindGraphResourceLiterals(GRAPHICS_PASS,
        'inline constexpr GraphHistoryId<StructuredBufferTag> HISTORY{\n    GraphStructuredBufferId{"History"}, GraphStructuredBufferId{"HistoryPrevious"}};\nbuilder.Read(GraphTextureId{"Late"});\n').map(v => v.line), [3],
        '複数行の constexpr の宣言は `;` までが定数。その後の行は対象');
    assert.deepEqual(FindGraphResourceLiterals(GRAPHICS_PASS, '/// 例: builder.Read(GraphTextureId{"Bloom"})\n'), []);
    assert.deepEqual(FindGraphResourceLiterals('Projects/Tests/Graphics/Auto/Example.cpp', 'builder.Read(renderer::GraphTextureId{"Bloom"});\n'), []);
});

test('lint reports the include, handle and direct inheritance rules as errors', () => {
    const header = '/// @file    ExamplePass.hpp\n/// @brief   例。\n/// @author  Hasegawa Jin\n/// @date    2026-12-07\n';
    const source = `${header}#pragma once\n${INCLUDE}struct ExamplePassHandles {};\nclass ExamplePass final : public IRenderPass {};\nvoid ExecuteExample(const RenderViewInputs& ctx);\ninline void Register(RenderPipeline& pipeline) { pipeline.AddRawPass("Example", {}, [] {}); }\ninline void Declare(PassBuilder& builder) { builder.Read(GraphTextureId{"Example"}); }\n`;
    const findings = LintContent(GRAPHICS_PASS.replace('.cpp', '.hpp'), source);
    const pick = rule => findings.filter(finding => finding.rule === rule).map(({ severity, line }) => [severity, line]);
    assert.deepEqual(pick('pass-view-inputs-include'), [['error', 6]]);
    assert.deepEqual(pick('pass-handles-type'), [['error', 7]]);
    assert.deepEqual(pick('pass-direct-irenderpass'), [['error', 8]]);
    assert.deepEqual(pick('features-view-inputs-param'), [['error', 9]]);
    assert.deepEqual(pick('raw-pass-registration'), [['error', 10]]);
    assert.deepEqual(pick('graph-resource-literal'), [['error', 11]]);
});

test('the source tree has no violations', () => {
    assert.deepEqual(CheckPassInputsTree(), []);
});
