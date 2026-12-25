/// @file    GpuGeometrySelectionTests.cpp
/// @brief   GPU geometry selection, indexed-indirect output, ResourceManager lifetime, and mesh equivalence tests.
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <TestKit/TestKit.hpp>
#include "../../Fixtures/EmptyOwnerFixture.hpp"

#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <vector>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Math/Geometry/Frustum.hpp>

namespace fbzz::tests {
namespace {

bool g_rejectGeometrySelectionShader = false;

std::filesystem::path ResolveGpuGeometryShader(const std::filesystem::path& requested)
{
    const std::string relative = requested.generic_string();
    if (g_rejectGeometrySelectionShader
        && relative.ends_with("Assets/Shaders/Pipeline/GpuGeometrySelection.cs.hlsl"))
        return {};
    constexpr std::string_view prefix = "Assets/Shaders/";
    if (relative.starts_with(prefix))
        return std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT) / relative.substr(prefix.size());
    return requested;
}

struct ProbePosition {
    float x;
    float y;
    float z;
};

struct ProbeInstance {
    std::array<float, 2> offset;
    std::array<float, 2> padding{};
    std::array<float, 4> color;
};

static_assert(sizeof(ProbePosition) == 12);
static_assert(sizeof(ProbeInstance) == 32);

class GpuGeometrySelectionTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_comResult));
        m_window = CreateWindowExW(0, L"STATIC", L"GPU geometry selection", WS_POPUP,
            0, 0, kExtent, kExtent, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        m_bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, kExtent, kExtent);
        ASSERT_NE(m_bundle.renderer, nullptr);
        m_bundle.renderer->SetRenderWhenOccluded(true);
        renderer::SetShaderPathResolver(ResolveGpuGeometryShader);
        m_resources = std::make_unique<renderer::ResourceManager>(*m_bundle.renderer);

        auto& resources = *m_resources;
        m_target = resources.RenderTargets().Create(kExtent, kExtent);
        m_pipelineState = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        m_vertexShader = resources.Shaders().Load(FBZZ_GPU_GEOMETRY_SELECTION_VS_SHADER);
        m_meshShader = m_bundle.renderer->SupportsMeshShaders()
            ? resources.Shaders().Load(FBZZ_GPU_GEOMETRY_SELECTION_MS_SHADER)
            : renderer::ResourceHandle<renderer::ShaderTag>{};

        const std::array<ProbePosition, 6> positions{{
            {-0.42f, -0.40f, 0.5f}, {0.0f, 0.42f, 0.5f}, {0.42f, -0.40f, 0.5f},
            {-0.16f, -0.16f, 0.5f}, {0.0f, 0.16f, 0.5f}, {0.16f, -0.16f, 0.5f}
        }};
        const std::array<uint32_t, 6> indices{{0, 1, 2, 0, 1, 2}};
        const std::array<ProbeInstance, 3> instances{{
            {{-0.45f, 0.0f}, {}, {1.0f, 0.0f, 0.0f, 1.0f}},
            {{0.45f, 0.0f}, {}, {0.0f, 1.0f, 0.0f, 1.0f}},
            {{-0.45f, 0.0f}, {}, {0.0f, 0.0f, 1.0f, 1.0f}}
        }};
        m_vertexBuffer = resources.Buffers().CreateVertex(positions.data(), sizeof(positions), sizeof(ProbePosition));
        m_indexBuffer = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        m_instanceBuffer = resources.Buffers().CreateStructured(instances.data(),
            static_cast<uint32_t>(instances.size()), sizeof(ProbeInstance));

        ASSERT_TRUE(m_target.IsValid() && m_pipelineState.IsValid() && m_vertexShader.IsValid()
            && m_vertexBuffer.IsValid() && m_indexBuffer.IsValid() && m_instanceBuffer.IsValid());
        if (m_bundle.renderer->SupportsMeshShaders()) {
            ASSERT_TRUE(m_meshShader.IsValid());
        }
        InitializeViewAndCandidates();
    }

    void TearDown() override
    {
        m_resources.reset();
        if (m_bundle.renderer) {
            m_bundle.renderer->Shutdown();
        }
        m_bundle.imguiRenderer.reset();
        m_bundle.renderer.reset();
        renderer::SetShaderPathResolver(nullptr);
        g_rejectGeometrySelectionShader = false;
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_comResult)) {
            CoUninitialize();
        }
        testkit::Fixture::TearDown();
    }

    void InitializeViewAndCandidates()
    {
        m_view.frustumPlanes = {{
            {{1.0f, 0.0f, 0.0f, 1.0f}}, {{-1.0f, 0.0f, 0.0f, 1.0f}},
            {{0.0f, 1.0f, 0.0f, 1.0f}}, {{0.0f, -1.0f, 0.0f, 1.0f}},
            {{0.0f, 0.0f, 1.0f, 1.0f}}, {{0.0f, 0.0f, -1.0f, 1.0f}}
        }};
        m_view.cameraAndProjectionScale = {{0.0f, 0.0f, -2.0f, 100.0f}};
        m_view.projectionMetrics = {{0.0f, 1.0f, 1.0f, 0.0f}};

        const std::array<renderer::GpuGeometryLodRange, 2> lods{{
            {3, 0, 0, 3, 0.001f, {}},
            {3, 3, 3, 3, 0.01f, {}}
        }};
        for (uint32_t index = 0; index < m_candidates.size(); ++index) {
            renderer::GpuGeometryCandidate& candidate = m_candidates[index];
            candidate.lodCount = static_cast<uint32_t>(lods.size());
            candidate.lods[0] = lods[0];
            candidate.lods[1] = lods[1];
            candidate.boundsMin = index == 2
                ? std::array<float, 4>{{2.0f, -0.3f, 0.4f, 0.0f}}
                : std::array<float, 4>{{index == 0 ? -0.75f : 0.15f, -0.3f, 0.4f, 0.0f}};
            candidate.boundsMax = index == 2
                ? std::array<float, 4>{{3.0f, 0.3f, 0.6f, 0.0f}}
                : std::array<float, 4>{{index == 0 ? -0.15f : 0.75f, 0.3f, 0.6f, 0.0f}};
        }
    }

    bool Capture(std::vector<float>& pixels)
    {
        uint32_t width = 0;
        uint32_t height = 0;
        return m_bundle.renderer->CaptureRenderTargetToLinearRGBA(m_target, *m_resources,
            pixels, width, height) && width == kExtent && height == kExtent;
    }

    /// @brief メッシュの GPU 判定を実行し、候補ごとに描画が残ったかを読み戻す。
    /// @param[in] view 判定に使う行列・平面・フラグ。
    /// @param[in] candidates 判定する候補。描画先の幅 (kExtent) 以下の件数にする。
    /// @param[in] hierarchy 判定に使う Hi-Z。
    /// @param[out] drawn 候補ごとの結果。true は描画が残ったことを表す。
    void CullMeshes(const renderer::MeshOcclusionView& view, const std::vector<renderer::MeshOcclusionCandidate>& candidates,
        renderer::ResourceHandle<renderer::StructuredBufferTag> hierarchy, std::vector<bool>& drawn)
    {
        struct ProbeConstants {
            float depth;
            uint32_t index;
            uint32_t readPyramid;
            float centerY;
        };
        auto& device = *m_bundle.renderer;
        auto& resources = *m_resources;
        ASSERT_LE(candidates.size(), size_t{kExtent});
        const auto shader = resources.Shaders().Load(FBZZ_GPU_HI_Z_PROBE_SHADER);
        const auto constants = resources.Buffers().CreateConstant(sizeof(ProbeConstants));
        ASSERT_TRUE(hierarchy.IsValid() && resources.Get(shader) && constants.IsValid());

        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        const auto arguments = renderer::DispatchMeshCull(device, resources, view, candidates, hierarchy);
        ASSERT_TRUE(arguments.IsValid());
        device.SetRenderTarget(m_target, resources);
        device.Clear({0.0f, 0.0f, 0.0f, 0.0f});
        renderer::DrawCall draw;
        draw.shader = shader;
        draw.constantBuffers[0] = constants;
        draw.vertexCount = 3;
        draw.pipelineState = m_pipelineState;
        draw.vsBuffers[0] = arguments;
        // 候補ごとに 1 画素を割り当て、描画引数の instanceCount を色として書く。
        for (uint32_t index = 0; index < candidates.size(); ++index) {
            const ProbeConstants values{0.5f, index, 6, 0.0f};
            resources.Update(constants, &values, sizeof(values));
            device.SetViewport(index, 0, 1, 1);
            device.Submit(draw, resources);
        }
        device.SetRenderTarget({}, resources);
        device.EndFrame();

        std::vector<float> pixels;
        ASSERT_TRUE(Capture(pixels));
        drawn.clear();
        for (size_t index = 0; index < candidates.size(); ++index) {
            SCOPED_TRACE(index);
            EXPECT_FLOAT_EQ(pixels[index * 4 + 1], 1.0f);
            drawn.push_back(pixels[index * 4] == 1.0f);
        }
    }

    static constexpr uint32_t kExtent = 64;
    HRESULT m_comResult = E_FAIL;
    HWND m_window = nullptr;
    renderer::RendererBundle m_bundle;
    std::unique_ptr<renderer::ResourceManager> m_resources;
    renderer::GpuGeometrySelection m_selection;
    renderer::GpuGeometrySelectionView m_view{};
    std::array<renderer::GpuGeometryCandidate, 3> m_candidates{};
    renderer::ResourceHandle<renderer::RenderTargetTag> m_target{};
    renderer::ResourceHandle<renderer::PipelineStateTag> m_pipelineState{};
    renderer::ResourceHandle<renderer::ShaderTag> m_vertexShader{};
    renderer::ResourceHandle<renderer::ShaderTag> m_meshShader{};
    renderer::ResourceHandle<renderer::BufferTag> m_vertexBuffer{};
    renderer::ResourceHandle<renderer::BufferTag> m_indexBuffer{};
    renderer::ResourceHandle<renderer::StructuredBufferTag> m_instanceBuffer{};
};

/// @brief Dispatches ordered indexed arguments and culls outside candidates.
TEST_F(GpuGeometrySelectionTest, DispatchesOrderedIndexedArgumentsAndCullsOutsideCandidates)
{
    auto& device = *m_bundle.renderer;
    auto& resources = *m_resources;
    if (!device.SupportsIndirectDraw()) {
        GTEST_SKIP() << "Indexed indirect drawing is unavailable";
    }

    renderer::GpuGeometryDispatch untouched;
    untouched.candidateCount = 0x1234u;
    untouched.indirectArgumentOffset = 0x5678u;
    auto malformed = m_candidates[0];
    malformed.lods[1].startIndex = std::numeric_limits<uint32_t>::max();
    EXPECT_FALSE(m_selection.Prepare(device, device, resources,
        {m_view, std::span<const renderer::GpuGeometryCandidate>(&malformed, 1), 6, 6}, untouched));
    EXPECT_EQ(untouched.candidateCount, 0x1234u);
    EXPECT_EQ(untouched.indirectArgumentOffset, 0x5678u);

    // DX12 はフレーム外のディスパッチを拒否する。失敗後も呼び出し側の代替出力が保たれることを確認する。
    EXPECT_FALSE(m_selection.Prepare(device, device, resources, {m_view, m_candidates, 6, 6}, untouched));
    EXPECT_EQ(untouched.candidateCount, 0x1234u);
    EXPECT_EQ(untouched.indirectArgumentOffset, 0x5678u);

    resources.Lifetime().AdvanceFrame();
    device.BeginFrame();
    renderer::GpuGeometryDispatch dispatch;
    ASSERT_TRUE(m_selection.Prepare(device, device, resources, {m_view, m_candidates, 6, 6}, dispatch));
    ASSERT_TRUE(dispatch.decisions.IsValid() && dispatch.indirectArguments.IsValid());
    EXPECT_EQ(dispatch.candidateCount, 3u);
    EXPECT_EQ(dispatch.indirectArgumentOffset, 0u);

    renderer::GpuGeometrySelectionView secondView = m_view;
    renderer::GpuGeometryDispatch secondDispatch;
    ASSERT_TRUE(m_selection.Prepare(device, device, resources, {secondView, m_candidates, 6, 6}, secondDispatch));
    EXPECT_NE(dispatch.indirectArguments, secondDispatch.indirectArguments);
    EXPECT_NE(dispatch.decisions, secondDispatch.decisions);

    device.SetRenderTarget(m_target, resources);
    device.Clear({0.0f, 0.0f, 0.0f, 1.0f});
    renderer::DrawCall draw;
    draw.vertexBuffer = m_vertexBuffer;
    draw.indexBuffer = m_indexBuffer;
    draw.shader = m_vertexShader;
    draw.pipelineState = m_pipelineState;
    draw.instanceBuffer = m_instanceBuffer;
    draw.indexCount = 6;
    draw.indirectArguments = dispatch.indirectArguments;
    draw.indirectCommandCount = dispatch.candidateCount;
    draw.indirectInstanceOffset = true;
    device.Submit(draw, resources);
    device.SetRenderTarget({}, resources);
    device.EndFrame();

    std::vector<float> pixels;
    ASSERT_TRUE(Capture(pixels));
    uint32_t redPixels = 0;
    uint32_t greenPixels = 0;
    uint32_t bluePixels = 0;
    for (size_t offset = 0; offset < pixels.size(); offset += 4) {
        const float red = pixels[offset];
        const float green = pixels[offset + 1];
        const float blue = pixels[offset + 2];
        if (red > 0.9f && green < 0.1f && blue < 0.1f) {
            ++redPixels;
        }
        if (green > 0.9f && red < 0.1f && blue < 0.1f) {
            ++greenPixels;
        }
        if (blue > 0.9f && red < 0.1f && green < 0.1f) {
            ++bluePixels;
        }
    }
    EXPECT_GT(redPixels, 0u);
    EXPECT_GT(greenPixels, 0u);
    EXPECT_EQ(bluePixels, 0u);
}

/// @brief GPU hi Z reduces actual atlas depth and preserves independent view loans.
TEST_F(GpuGeometrySelectionTest, GpuHiZReducesActualAtlasDepthAndPreservesIndependentViewLoans)
{
    auto& device = *m_bundle.renderer;
    auto& resources = *m_resources;
    if (!device.SupportsIndirectDraw()) {
        GTEST_SKIP() << "Indexed indirect drawing is unavailable";
    }

    struct ProbeConstants {
        float depth;
        uint32_t index;
        uint32_t readPyramid;
        float centerY;
    };
    const auto shader = resources.Shaders().Load(FBZZ_GPU_HI_Z_PROBE_SHADER);
    const auto constants = resources.Buffers().CreateConstant(sizeof(ProbeConstants));
    const auto depthPipeline = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
    ASSERT_TRUE(resources.Get(shader) && constants.IsValid() && depthPipeline.IsValid());

    renderer::DrawCall draw;
    draw.shader = shader;
    draw.constantBuffers[0] = constants;
    draw.vertexCount = 3;
    const auto writeDepth = [&](float depth) {
        const ProbeConstants values{depth, 0, 0, 0.0f};
        resources.Update(constants, &values, sizeof(values));
        draw.pipelineState = depthPipeline;
        draw.vsBuffers[0] = {};
        device.Submit(draw, resources);
    };
    const auto probe = [&](const renderer::GpuHiZ& hierarchy, uint32_t index, uint32_t x,
                           float candidateDepth = 0.5f, uint32_t mode = 1, float centerY = 0.0f) {
        const ProbeConstants values{candidateDepth, index, mode, centerY};
        resources.Update(constants, &values, sizeof(values));
        device.SetViewport(x, 0, 1, 1);
        draw.pipelineState = m_pipelineState;
        draw.vsBuffers[0] = hierarchy.depths;
        device.Submit(draw, resources);
    };

    resources.Lifetime().AdvanceFrame();
    device.BeginFrame();
    device.SetRenderTarget(m_target, resources);
    device.Clear({0.0f, 0.0f, 0.0f, 0.0f});
    uint32_t resultOffset = 0;
    for (const bool reversedZ : {false, true}) {
        renderer::RenderTargetDesc desc;
        desc.reversedZ = reversedZ;
        const auto source = resources.RenderTargets().Create(43, 13, desc);
        ASSERT_TRUE(source.IsValid());
        device.SetRenderTarget(source, resources);
        device.ClearDepth();
        device.SetViewport(3, 2, 36, 9);
        writeDepth(0.5f);
        device.SetViewport(3, 2, 2, 2);
        writeDepth(reversedZ ? 0.75f : 0.25f);

        // 37×9 は最初の段で 10×3。端の未描画列と端数の行を両方含む。
        device.SetViewport(3, 2, 37, 9);
        const auto first = renderer::BuildGpuHiZ(device, device, resources, source, renderer::HiZViewport{3, 2, 37, 9});
        ASSERT_TRUE(first.depths.IsValid());
        EXPECT_EQ(first.width, 37u);
        EXPECT_EQ(first.height, 9u);
        EXPECT_EQ(first.reversedZ, reversedZ);
        EXPECT_FALSE(renderer::BuildGpuHiZ(device, device, resources, source, renderer::HiZViewport{42, 0, 2, 1}).depths.IsValid());

        // ビルダーが復元した viewport と DSV へ描く。古い貸出のデータはそのまま残る。
        writeDepth(reversedZ ? 0.75f : 0.25f);
        const auto second = renderer::BuildGpuHiZ(device, device, resources, source, renderer::HiZViewport{3, 2, 37, 9});
        ASSERT_TRUE(second.depths.IsValid());
        EXPECT_NE(first.depths, second.depths);
        device.SetViewport(0, 0, 3, 2);
        const auto neighbor = renderer::BuildGpuHiZ(device, device, resources, source, renderer::HiZViewport{0, 0, 3, 2});
        ASSERT_TRUE(neighbor.depths.IsValid());

        device.ClearDepth();
        device.SetViewport(22, 2, 18, 9);
        writeDepth(0.5f);
        const auto shadowTiles = renderer::BuildGpuHiZ(device, device, resources, source, renderer::HiZViewport{3, 2, 37, 9});
        ASSERT_TRUE(shadowTiles.depths.IsValid());

        device.SetRenderTarget(m_target, resources);
        probe(first, 0, resultOffset++);
        probe(first, 20, resultOffset++);
        probe(first, 43, resultOffset++);
        probe(first, 44, resultOffset++);
        probe(first, 45, resultOffset++);
        probe(second, 45, resultOffset++);
        probe(neighbor, 0, resultOffset++);
        const uint32_t occlusionMode = reversedZ ? 3u : 2u;
        const float behind = reversedZ ? 0.2f : 0.8f;
        const float inFront = reversedZ ? 0.8f : 0.2f;
        probe(shadowTiles, 19, resultOffset++, behind, occlusionMode);
        probe(shadowTiles, 0, resultOffset++, behind, occlusionMode);
        probe(shadowTiles, 19, resultOffset++, inFront, occlusionMode);
        // 上端からはみ出す候補。はみ出しを残す判定では残り、ビューポートに掛かる部分だけで判定すると隠れる。
        constexpr float OVER_TOP_EDGE = 0.98f;
        const uint32_t clippedMode = occlusionMode + 2u;
        probe(shadowTiles, 19, resultOffset++, behind, occlusionMode, OVER_TOP_EDGE);
        probe(shadowTiles, 19, resultOffset++, behind, clippedMode, OVER_TOP_EDGE);
        probe(shadowTiles, 19, resultOffset++, inFront, clippedMode, OVER_TOP_EDGE);
        // 遠平面をまたぐ候補は、描かれる手前側だけで判定すると隠れる。近面をまたぐ候補は残す。
        const float acrossFar = reversedZ ? 0.03f : 0.97f;
        const float acrossNear = reversedZ ? 0.97f : 0.03f;
        probe(shadowTiles, 19, resultOffset++, acrossFar, clippedMode);
        probe(shadowTiles, 19, resultOffset++, acrossNear, clippedMode);
    }
    device.SetRenderTarget({}, resources);
    device.EndFrame();

    std::vector<float> pixels;
    ASSERT_TRUE(Capture(pixels));
    const std::array expected{0.5f, 0.5f, 0.5f, 1.0f, 1.0f, 0.25f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f,
        0.5f, 0.5f, 0.5f, 0.0f, 0.0f, 0.75f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f};
    for (size_t i = 0; i < expected.size(); ++i) {
        SCOPED_TRACE(i);
        EXPECT_FLOAT_EQ(pixels[i * 4], expected[i]);
        EXPECT_FLOAT_EQ(pixels[i * 4 + 1], 1.0f);
    }
}

/// @brief GPU のメッシュ判定 (MESH_CULL_FRUSTUM) が、境界をまたぐ球も含めて CPU の Frustum::IntersectsSphere と同じ結果を出す。
TEST_F(GpuGeometrySelectionTest, GpuMeshFrustumCullingMatchesCpuFrustumForEveryCandidate)
{
    if (!m_bundle.renderer->SupportsIndirectDraw()) {
        GTEST_SKIP() << "Indexed indirect drawing is unavailable";
    }

    // 単位行列の視錐台は x, y が [-1, 1]、z が [0, 1] の箱。各平面の内側・外側・またぐ位置に球を並べる。
    const math::Frustum frustum = math::Frustum::FromViewProjection(math::Matrix4::Identity());
    std::vector<renderer::MeshOcclusionCandidate> candidates;
    std::vector<bool> expected;
    constexpr std::array ROWS{0.0f, 1.15f, -1.25f};
    constexpr std::array DEPTHS{0.5f, -0.12f, 1.08f, 0.95f};
    for (uint32_t index = 0; index < 60; ++index) {
        const float t = static_cast<float>(index) / 59.0f;
        const float x = -1.6f + 3.2f * t;
        const float y = ROWS[index % ROWS.size()];
        const float z = DEPTHS[index % DEPTHS.size()];
        const float radius = 0.05f + 0.1f * static_cast<float>(index % 5);
        candidates.push_back({{x, y, z, radius}, 3, {radius, radius, radius}});
        expected.push_back(frustum.IntersectsSphere({x, y, z}, radius));
    }
    ASSERT_TRUE(std::count(expected.begin(), expected.end(), true) > 5);
    ASSERT_TRUE(std::count(expected.begin(), expected.end(), false) > 5);

    renderer::MeshOcclusionView view{math::Matrix4::Identity()};
    view.width = kExtent;
    view.height = kExtent;
    view.flags = renderer::MESH_CULL_FRUSTUM;
    renderer::WriteFrustumPlanes(frustum, view);
    // 視錐台だけの判定では Hi-Z を読まない。シェーダーの束縛のために 1 要素の深度を渡す。
    const float farDepth = 0.0f;
    const auto hierarchy = m_resources->Buffers().CreateStructured(&farDepth, 1, sizeof(float));
    std::vector<bool> drawn;
    CullMeshes(view, candidates, hierarchy, drawn);
    EXPECT_EQ(drawn, expected);
}

/// @brief GPU の遮蔽判定が箱の範囲を調べる。球なら壁の端からはみ出す細長い物を省き、壁自身や手前へ出る物は残す。
TEST_F(GpuGeometrySelectionTest, GpuMeshOcclusionTestsTheBoxInsteadOfItsBoundingSphere)
{
    if (!m_bundle.renderer->SupportsIndirectDraw()) {
        GTEST_SKIP() << "Indexed indirect drawing is unavailable";
    }

    // 画面の左半分 (NDC の x < 0) に深度 0.6 の壁がある Reversed-Z の Hi-Z を、4×4 ピクセルの段から 1×1 まで作る。
    constexpr float WALL_DEPTH = 0.6f;
    std::vector<float> hierarchyDepths;
    for (uint32_t size = kExtent / 4; size > 0; size /= 2) {
        for (uint32_t cell = 0; cell < size * size; ++cell) {
            const bool coveredByWall = cell % size < size / 2;
            hierarchyDepths.push_back(coveredByWall ? WALL_DEPTH : 0.0f);
        }
    }
    const auto hierarchy = m_resources->Buffers().CreateStructured(hierarchyDepths.data(),
        static_cast<uint32_t>(hierarchyDepths.size()), sizeof(float));

    struct BoxCase {
        const char* name; ///< 失敗時に表示する候補の説明。
        math::Vector3 center; ///< 箱の中心 (NDC と同じ座標)。
        math::Vector3 extents; ///< 箱の半分の大きさ。
        bool drawn; ///< 描画が残るべきか。
    };
    const std::array cases{
        BoxCase{"thin box behind the wall", {-0.3f, 0, 0.3f}, {0.05f, 0.3f, 0.05f}, false},
        BoxCase{"its bounding sphere crosses the wall edge", {-0.3f, 0, 0.3f}, {0.31f, 0.31f, 0.31f}, true},
        BoxCase{"flat board behind the wall", {-0.5f, 0, 0.5f}, {0.2f, 0.2f, 0}, false},
        BoxCase{"flat board that is the wall itself", {-0.5f, 0, WALL_DEPTH}, {0.2f, 0.2f, 0}, true},
        BoxCase{"box reaching in front of the wall", {-0.3f, 0, 0.3f}, {0.05f, 0.05f, 0.35f}, true},
        BoxCase{"box outside the wall", {0.5f, 0, 0.3f}, {0.05f, 0.3f, 0.05f}, true},
        BoxCase{"unknown bounds", {-0.3f, 0, 0.3f}, {}, true},
    };
    std::vector<renderer::MeshOcclusionCandidate> candidates;
    for (const auto& boxCase : cases) {
        candidates.push_back({{boxCase.center, boxCase.extents.Length()}, 3, boxCase.extents});
    }
    renderer::MeshOcclusionView view{math::Matrix4::Identity()};
    view.width = kExtent;
    view.height = kExtent;
    view.flags = renderer::MESH_CULL_OCCLUSION;

    std::vector<bool> drawn;
    CullMeshes(view, candidates, hierarchy, drawn);

    ASSERT_EQ(drawn.size(), cases.size());
    for (size_t index = 0; index < cases.size(); ++index) {
        EXPECT_EQ(drawn[index], cases[index].drawn) << cases[index].name;
    }
}

/// @brief Depth prepass feeds regular mesh indirect draws through the graph.
TEST_F(GpuGeometrySelectionTest, DepthPrepassFeedsRegularMeshIndirectDrawsThroughTheGraph)
{
    namespace r = renderer;
    auto& device = *m_bundle.renderer;
    auto& resources = *m_resources;
    if (!device.SupportsIndirectDraw()) {
        GTEST_SKIP() << "Indexed indirect drawing is unavailable";
    }

    const auto seed = resources.RenderTargets().Create(kExtent, kExtent, r::CameraDepthTargetDesc(0));
    const auto gbuffer = resources.RenderTargets().Create(kExtent, kExtent, r::CameraDepthTargetDesc(3));
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(resources);
    resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl");
    common.frameCB = resources.Buffers().CreateConstant(sizeof(r::PerFrameCB));
    common.objectCB = resources.Buffers().CreateConstant(sizeof(r::PerObjectCB));
    common.lightCB = resources.Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    ASSERT_TRUE(seed.IsValid() && gbuffer.IsValid() && resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader.IsValid());

    const std::array<r::Vertex, 4> vertices{{
        {{-1, -1, 0}, {0, 0, -1}, {1, 0, 0}, {0, 0}},
        {{-1, 1, 0}, {0, 0, -1}, {1, 0, 0}, {0, 1}},
        {{1, 1, 0}, {0, 0, -1}, {1, 0, 0}, {1, 1}},
        {{1, -1, 0}, {0, 0, -1}, {1, 0, 0}, {1, 0}},
    }};
    const std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
    r::RenderMeshItem mesh;
    mesh.EditGeometry().vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    mesh.EditGeometry().indexBuffer = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    mesh.EditGeometry().indexCount = static_cast<uint32_t>(indices.size());
    mesh.EditGeometry().vertexCount = static_cast<uint32_t>(vertices.size());
    mesh.material.valid = true;
    mesh.material.doubleSided = true;
    mesh.material.capabilities.gbufferEquivalentShader = true;
    mesh.material.shaderCapabilities = {r::ShaderVertexContract::STANDARD_SURFACE,
        r::ShaderSurfaceContract::STANDARD_PBR, r::ShaderOpacityContract::ALPHA_CLIP, r::ShaderVariantSet::STANDARD_SURFACE};
    const math::Vector4 albedo{1, 1, 1, 1};
    std::memcpy(mesh.material.gbufferParams.data(), &albedo, sizeof(albedo));
    const auto scene = std::make_shared<r::RenderInputs>();
    const auto add = [&](const math::Vector3& center, float halfWidth, float halfHeight) {
        r::RenderObject object;
        object.firstItem = static_cast<uint32_t>(scene->items.size());
        object.itemCount = 1;
        object.colorEligible = true;
        object.boundsCenter = center;
        object.boundsRadius = std::sqrt(halfWidth * halfWidth + halfHeight * halfHeight);
        object.boundsExtents = {halfWidth, halfHeight, 0};
        object.world.m[0][0] = halfWidth;
        object.world.m[1][1] = halfHeight;
        object.world.m[0][3] = center.x;
        object.world.m[1][3] = center.y;
        object.world.m[2][3] = center.z;
        object.worldInvTranspose = math::Matrix4::InverseTransposeAffine(object.world);
        mesh.EditGeometry().objectIndex = static_cast<uint32_t>(scene->Objects().size());
        scene->geometry.EditObjects().push_back(object);
        scene->items.push_back(mesh);
    };
    add({-1.2f, 0, 3}, 1.0f, 2.2f);
    add({-1, 0, 5}, 0.12f, 0.12f);
    add({1, 0, 5}, 0.12f, 0.12f);
    add({-1, 0, 2}, 0.12f, 0.12f);
    // 縦に細長い板。境界球は壁の右端 (x = -0.2) からはみ出すが、箱は壁の裏に収まる。
    add({-0.6f, 0, 5}, 0.05f, 1.0f);
    constexpr uint32_t OBJECT_COUNT = 5;

    r::Camera camera;
    camera.m_position = {};
    camera.m_projection = r::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 4.0f;
    camera.m_aspect = 1.0f;
    camera.m_far = 30.0f;
    r::RenderSettings settings;
    settings.plan.pipeline = r::RenderingPipeline::Deferred;
    settings.geometry.drawMode = r::GeometryDrawMode::GPU_INDIRECT;
    r::OcclusionCuller culler;
    r::RenderViewResources view; // GBuffer のパスが、ビューごとの材質定数をここへ作って書く。
    r::RenderViewInputs ctx{{}, {device, resources, camera, settings, m_target, UINT32_MAX}};
    r::RenderPassOutputs ctxOutputs;
    ctx.viewResources = &view;
    ctx.renderInputs = scene;
    ctx.isDeferred = true;
    ctx.width = kExtent;
    ctx.height = kExtent;
    ctx.occlusionCullingEnabled = true;
    ctx.occlusionCuller = &culler;
    ctx.cullingView = r::MakeRenderCullingView(ctx.camera, nullptr, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    ctx.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。

    r::RenderPipeline pipeline;
    const auto targetDesc = r::RenderGraphResourceDesc{r::RenderGraphResourceKind::RenderTarget,
        kExtent, kExtent, r::Format::RGBA16F, 0, true};
    auto colorDesc = targetDesc;
    colorDesc.colorCount = 3;
    pipeline.DeclareTarget(r::OCCLUDER_DEPTH, seed, targetDesc);
    pipeline.DeclareTarget(renderer::resname::GBUFFER, gbuffer, colorDesc);
    pipeline.DeclareStructuredBuffer(r::OCCLUSION_HIZ, {}, {});
    pipeline.DeclareStructuredBuffer(r::OCCLUSION_DRAW_ARGUMENTS, {}, {});
    r::BuildGeometryPipeline(pipeline, {r::OpaqueRenderPath::DEFERRED});
    pipeline.SetOutputs(renderer::resname::GBUFFER);
    pipeline.SetPassOverrides({{"TerrainGBuffer", false}});

    resources.Lifetime().AdvanceFrame();
    device.BeginFrame();
    ASSERT_TRUE(pipeline.Execute(ctx, ctxOutputs));
    const auto arguments = pipeline.Blackboard().Value(r::bbkey::OCCLUSION_ARGUMENTS_BUFFER);
    ASSERT_TRUE(arguments.IsValid());
    EXPECT_EQ(ctxOutputs.stats.gpuVisibilityUnknownObjects, static_cast<int>(OBJECT_COUNT));

    // 各引数を深度の初期描画がない別々のビューポートで描き、描画数0を観測できるようにする。
    device.SetRenderTarget(m_target, resources);
    device.Clear({0, 0, 0, 1});
    r::DrawCall probe;
    probe.vertexBuffer = m_vertexBuffer;
    probe.indexBuffer = m_indexBuffer;
    probe.shader = m_vertexShader;
    probe.pipelineState = m_pipelineState;
    probe.instanceBuffer = m_instanceBuffer;
    probe.indexCount = 6;
    probe.indirectArguments = arguments;
    constexpr uint32_t PROBE_WIDTH = kExtent / OBJECT_COUNT;
    for (uint32_t index = 0; index < OBJECT_COUNT; ++index) {
        device.SetViewport(index * PROBE_WIDTH, 0, PROBE_WIDTH, kExtent);
        probe.indirectArgumentOffset = index * r::OCCLUSION_DRAW_ARGUMENT_STRIDE;
        device.Submit(probe, resources);
    }
    device.SetRenderTarget({}, resources);
    device.EndFrame();
    std::vector<float> pixels;
    ASSERT_TRUE(Capture(pixels));
    std::array<uint32_t, OBJECT_COUNT> visiblePixels{};
    for (size_t pixel = 0; pixel < pixels.size() / 4; ++pixel) {
        const size_t object = pixel % kExtent / PROBE_WIDTH;
        if (object < OBJECT_COUNT && pixels[pixel * 4] > 0.9f) {
            ++visiblePixels[object];
        }
    }
    EXPECT_GT(visiblePixels[0], 0u);
    EXPECT_EQ(visiblePixels[1], 0u);
    EXPECT_GT(visiblePixels[2], 0u);
    EXPECT_GT(visiblePixels[3], 0u);
    EXPECT_EQ(visiblePixels[4], 0u);

    pipeline.SetPassOverrides({{"TerrainGBuffer", false}, {std::string(r::DEPTH_PREPASS), false}});
    resources.Lifetime().AdvanceFrame();
    device.BeginFrame();
    EXPECT_TRUE(pipeline.Execute(ctx, ctxOutputs));
    // 深度プリパスを止めると GPU 遮蔽が無効になり、判定パスが走らない。
    EXPECT_FALSE(ctx.gpuOcclusionEnabled);
    device.EndFrame();
}

/// @brief Mesh shader matches GPU selected indexed LOD and instance rows.
TEST_F(GpuGeometrySelectionTest, MeshShaderMatchesGpuSelectedIndexedLodAndInstanceRows)
{
    auto& device = *m_bundle.renderer;
    auto& resources = *m_resources;
    if (!device.SupportsIndirectDraw()) {
        GTEST_SKIP() << "Indexed indirect drawing is unavailable";
    }
    if (!device.SupportsMeshShaders()) {
        GTEST_SKIP() << "Mesh shaders are unavailable";
    }

    resources.Lifetime().AdvanceFrame();
    device.BeginFrame();
    renderer::GpuGeometryDispatch dispatch;
    ASSERT_TRUE(m_selection.Prepare(device, device, resources, {m_view, m_candidates, 6, 6}, dispatch));
    device.SetRenderTarget(m_target, resources);
    device.Clear({0.0f, 0.0f, 0.0f, 1.0f});
    renderer::DrawCall indexed;
    indexed.vertexBuffer = m_vertexBuffer;
    indexed.indexBuffer = m_indexBuffer;
    indexed.shader = m_vertexShader;
    indexed.pipelineState = m_pipelineState;
    indexed.instanceBuffer = m_instanceBuffer;
    indexed.indexCount = 6;
    indexed.indirectArguments = dispatch.indirectArguments;
    indexed.indirectCommandCount = dispatch.candidateCount;
    indexed.indirectInstanceOffset = true;
    device.Submit(indexed, resources);
    device.SetRenderTarget({}, resources);
    device.EndFrame();
    std::vector<float> indexedPixels;
    ASSERT_TRUE(Capture(indexedPixels));

    resources.Lifetime().AdvanceFrame();
    device.BeginFrame();
    device.SetRenderTarget(m_target, resources);
    device.Clear({0.0f, 0.0f, 0.0f, 1.0f});
    renderer::DrawCall mesh;
    mesh.shader = m_meshShader;
    mesh.pipelineState = m_pipelineState;
    mesh.instanceBuffer = m_instanceBuffer;
    mesh.meshGroupCountX = 1;
    mesh.meshGroupCountY = 2;
    mesh.meshGroupCountZ = 1;
    device.Submit(mesh, resources);
    device.SetRenderTarget({}, resources);
    device.EndFrame();
    std::vector<float> meshPixels;
    ASSERT_TRUE(Capture(meshPixels));
    ASSERT_EQ(indexedPixels.size(), meshPixels.size());
    for (size_t index = 0; index < indexedPixels.size(); ++index)
        EXPECT_NEAR(indexedPixels[index], meshPixels[index], 0.001f);
}

/// @brief Resource manager switch and resource failure preserve fallback output.
TEST_F(GpuGeometrySelectionTest, ResourceManagerSwitchAndResourceFailurePreserveFallbackOutput)
{
    auto& device = *m_bundle.renderer;
    auto& originalResources = *m_resources;
    if (!device.SupportsIndirectDraw()) {
        GTEST_SKIP() << "Indexed indirect drawing is unavailable";
    }

    originalResources.Lifetime().AdvanceFrame();
    device.BeginFrame();
    renderer::GpuGeometryDispatch originalDispatch;
    ASSERT_TRUE(m_selection.Prepare(device, device, originalResources, {m_view, m_candidates, 6, 6}, originalDispatch));
    device.SetRenderTarget({}, originalResources);
    device.EndFrame();

    renderer::ResourceManager alternateResources(device);
    renderer::GpuGeometryDispatch untouched;
    untouched.candidateCount = 0x4321u;
    untouched.indirectArgumentOffset = 0x8765u;
    g_rejectGeometrySelectionShader = true;
    EXPECT_FALSE(m_selection.Prepare(device, device, alternateResources, {m_view, m_candidates, 6, 6}, untouched));
    EXPECT_EQ(untouched.candidateCount, 0x4321u);
    EXPECT_EQ(untouched.indirectArgumentOffset, 0x8765u);
    g_rejectGeometrySelectionShader = false;

    alternateResources.Lifetime().AdvanceFrame();
    device.BeginFrame();
    renderer::GpuGeometryDispatch alternateDispatch;
    ASSERT_TRUE(m_selection.Prepare(device, device, alternateResources, {m_view, m_candidates, 6, 6}, alternateDispatch));
    ASSERT_TRUE(alternateDispatch.indirectArguments.IsValid());
    m_selection.Release(originalResources);
    renderer::GpuGeometryDispatch afterWrongOwnerRelease;
    ASSERT_TRUE(m_selection.Prepare(device, device, alternateResources, {m_view, m_candidates, 6, 6}, afterWrongOwnerRelease));
    EXPECT_TRUE(afterWrongOwnerRelease.indirectArguments.IsValid());
    device.SetRenderTarget({}, alternateResources);
    device.EndFrame();
    m_selection.Release(alternateResources);
}

} /// @note namespace
} /// @note namespace fbzz::tests
