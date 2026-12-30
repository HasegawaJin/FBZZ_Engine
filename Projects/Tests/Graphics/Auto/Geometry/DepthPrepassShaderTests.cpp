/// @file    DepthPrepassShaderTests.cpp
/// @brief   色より先に深度だけを描いても、同じ絵が残り、色の面が汚れないことを、実 GPU の読み戻しで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-26
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include "../../Fixtures/PassRunFixture.hpp"
#include <TestKit/TestKit.hpp>
#include <TestKit/Graphics/ValidationMessages.hpp>
#include <Core/Logger/ILogSink.hpp>
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/LightConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <vector>

namespace fbzz::tests {
namespace {

namespace r = renderer;

constexpr uint32_t EXTENT = 64; ///< 描く画面の一辺 (px)。
constexpr uint32_t CHANNELS = 4; ///< 読み戻す 1 画素の値の数。

/// @brief Unlit.hlsl の材質の定数 (b2)。
struct alignas(16) UnlitConstants {
    math::Vector4 albedo; ///< 塗る色。
    uint32_t textureMask = 0; ///< 使うテクスチャのビット。
    uint32_t albedoIndex = 0; ///< 基準色のテクスチャの番号。
    uint32_t receiveLighting = 0; ///< 照明を受けるか。
    uint32_t padding = 0; ///< 16 バイト境界へ合わせる余り。
};
static_assert(sizeof(UnlitConstants) == 32);

/// @brief 重なり合う四角形を実 GPU で描き、色を読み戻す。
class DepthPrepassShaderTest : public testkit::Fixture, private core::ILogSink {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        core::Logger::AddSink(this);
        m_comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_comResult));
        m_window = CreateWindowExW(0, L"STATIC", L"Depth prepass test", WS_POPUP,
            0, 0, EXTENT, EXTENT, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        m_bundle = r::CreateRenderer(r::RendererBackend::DX12, m_window, EXTENT, EXTENT);
        ASSERT_NE(m_bundle.renderer, nullptr);
        m_bundle.renderer->SetRenderWhenOccluded(true);
        m_resources = std::make_unique<r::ResourceManager>(*m_bundle.renderer);
        CreateScene();
    }

    void TearDown() override
    {
        if (m_resources) {
            m_resources->Lifetime().Reset();
            m_resources.reset();
        }
        if (m_bundle.renderer) {
            m_bundle.renderer->Shutdown();
        }
        core::Logger::RemoveSink(this);
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_comResult)) {
            CoUninitialize();
        }
        testkit::Fixture::TearDown();
    }

    /// @brief 四角形・カメラ・共通の定数を用意する。
    void CreateScene()
    {
        auto& resources = *m_resources;
        m_shader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT) / "Material/Surface/Unlit.hlsl").generic_string());
        m_hdr = resources.RenderTargets().Create(EXTENT, EXTENT, r::CameraDepthTargetDesc(1));
        std::array<r::Vertex, 4> vertices{};
        const std::array<math::Vector3, 4> corners{{{-1, -1, 0}, {-1, 1, 0}, {1, -1, 0}, {1, 1, 0}}};
        for (size_t index = 0; index < vertices.size(); ++index) {
            vertices[index].position = corners[index];
            vertices[index].normal = {0, 0, -1};
        }
        const uint32_t indices[]{0, 1, 2, 2, 1, 3};
        m_vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
        m_indexBuffer = resources.Buffers().CreateIndex(indices, 6);
        m_common = &renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(resources);
        m_common->frameCB = resources.Buffers().CreateConstant(sizeof(r::PerFrameCB));
        m_common->objectCB = resources.Buffers().CreateConstant(sizeof(r::PerObjectCB));
        m_common->lightCB = resources.Buffers().CreateConstant(sizeof(r::LightConstantsCB));
        m_shadow = &resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>();
        m_view.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(r::AdvancedGraphicsCB));
        ASSERT_TRUE(m_shader && m_hdr && m_vertexBuffer && m_indexBuffer && m_common->frameCB && m_common->objectCB
            && m_common->lightCB && m_shadow->shadowCB && m_shadow->punctualShadowCB && m_view.advancedGraphicsCB);
        m_camera.m_position = {0, 0, 0};
        m_camera.LookAt({0, 0, 1});
        m_camera.m_aspect = 1;
        m_camera.m_near = 0.1f;
        m_camera.m_far = 100;
        m_frame.view = m_camera.GetViewMatrix();
        m_frame.projection = m_camera.GetGpuProjectionMatrix();
        m_frame.viewProjection = m_frame.projection * m_frame.view;
        m_frame.invViewProjection = math::Matrix4::Inverse(m_frame.viewProjection);
        m_frame.cameraPos = m_camera.m_position;
        m_frame.nearZ = m_camera.m_near;
        m_frame.farZ = m_camera.m_far;
    }

    /// @brief 描画先を消し、毎フレーム要る定数を書いて、描画を始める。
    void Begin()
    {
        auto& resources = *m_resources;
        resources.Lifetime().AdvanceFrame();
        m_bundle.renderer->BeginFrame();
        const r::LightConstantsCB light{};
        const r::ShadowConstantsCB shadow{};
        const r::PunctualShadowConstantsCB punctualShadow{};
        const r::AdvancedGraphicsCB advanced{};
        resources.Update(m_common->frameCB, &m_frame, sizeof(m_frame));
        resources.Update(m_common->lightCB, &light, sizeof(light));
        resources.Update(m_shadow->shadowCB, &shadow, sizeof(shadow));
        resources.Update(m_shadow->punctualShadowCB, &punctualShadow, sizeof(punctualShadow));
        resources.Update(m_view.advancedGraphicsCB, &advanced, sizeof(advanced));
        m_bundle.renderer->SetRenderTarget(m_hdr, resources);
        m_bundle.renderer->Clear({0.25f, 0.25f, 0.25f, 1.0f});
    }

    /// @brief 描画を終えて、色を読み戻す。
    std::vector<float> End()
    {
        m_bundle.renderer->SetRenderTarget({}, *m_resources);
        m_bundle.renderer->EndFrame();
        std::vector<float> pixels;
        uint32_t width = 0;
        uint32_t height = 0;
        EXPECT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(m_hdr, *m_resources, pixels, width, height));
        EXPECT_EQ(pixels.size(), size_t{EXTENT} * EXTENT * CHANNELS);
        return pixels;
    }

    /// @brief 四角形 1 枚を描く。
    void Quad(const math::Matrix4& world, const math::Vector4& color, r::ResourceHandle<r::PipelineStateTag> state)
    {
        auto& resources = *m_resources;
        r::PerObjectCB object{};
        object.world = world;
        object.worldInvTranspose = math::Matrix4::Identity();
        const UnlitConstants constants{color};
        const auto material = resources.Buffers().CreateConstant(sizeof(constants));
        resources.Update(m_common->objectCB, &object, sizeof(object));
        resources.Update(material, &constants, sizeof(constants));
        r::DrawCall draw;
        draw.shader = m_shader;
        draw.pipelineState = state;
        draw.vertexBuffer = m_vertexBuffer;
        draw.indexBuffer = m_indexBuffer;
        draw.indexCount = 6;
        draw.vertexCount = 4;
        draw.constantBuffers[r::cb::CAMERA] = m_common->frameCB;
        draw.constantBuffers[r::cb::OBJECT] = m_common->objectCB;
        draw.constantBuffers[r::cb::LIGHT] = m_common->lightCB;
        draw.constantBuffers[r::cb::MATERIAL] = material;
        draw.constantBuffers[r::cb::ADVANCED_GRAPHICS] = m_view.advancedGraphicsCB;
        m_bundle.renderer->Submit(draw, resources);
    }

    /// @return 画面の横 x、縦 y の画素の赤・緑・青。
    static math::Vector3 At(const std::vector<float>& pixels, uint32_t x, uint32_t y)
    {
        const size_t first = (size_t{y} * EXTENT + x) * CHANNELS;
        return {pixels[first], pixels[first + 1], pixels[first + 2]};
    }

    HWND m_window = nullptr; ///< 描画器が使う、見えない窓。
    HRESULT m_comResult = E_FAIL; ///< COM の初期化の結果。
    r::RendererBundle m_bundle; ///< DX12 の描画器。
    std::unique_ptr<r::ResourceManager> m_resources; ///< 描画器の資源。描画器より先に消す。
    r::CommonRenderResources* m_common = nullptr; ///< カメラ・物体・照明の定数。
    r::ShadowResources* m_shadow = nullptr; ///< 影の定数。影は落とさないが、材質のシェーダーが読む。
    r::RenderViewResources m_view; ///< ビューの定数。
    r::Camera m_camera; ///< 原点から +Z を見るカメラ。
    r::RenderSettings m_settings; ///< 既定の描画設定。
    r::PerFrameCB m_frame{}; ///< カメラの定数の中身。
    r::ResourceHandle<r::ShaderTag> m_shader; ///< 単色を塗るシェーダー。
    r::ResourceHandle<r::RenderTargetTag> m_hdr; ///< 色と逆向きの深度を持つ描画先。
    r::ResourceHandle<r::BufferTag> m_vertexBuffer; ///< 一辺 2 m の四角形。
    r::ResourceHandle<r::BufferTag> m_indexBuffer; ///< 四角形の添字。

private:
    void OnLog(const core::LogEntry& entry) override
    {
        const auto message = testkit::ParseValidationMessage(entry.message);
        if (!message) {
            return;
        }
        // テストは Clear で入力の値を塗る。資源を作るときに伝える色 (全成分 0) と違うと消去が遅くなる、という警告だけを見逃す。
        if (message->IsClearColorMismatch()) {
            return;
        }
        ADD_FAILURE() << entry.message;
    }
};

/// @brief 深度だけを描いた所は、色が変わらず、奥の物が隠れる。その後に同じ面の色を描くと、抜けずに塗られる。
TEST_F(DepthPrepassShaderTest, WritesDepthAndLeavesTheColorAlone)
{
    // 深度は、色の描画より 16 刻みだけ奥に書く。
    const auto early = m_resources->Pipelines().Create({r::RasterizerMode::SOLID_NOCULL, r::BlendMode::OPAQUE_BLEND,
        r::DepthMode::DEPTH_PREPASS, -16});
    const auto color = m_resources->Pipelines().Create({r::RasterizerMode::SOLID_NOCULL, r::BlendMode::OPAQUE_BLEND,
        r::DepthMode::DEPTH_ON});
    // 手前の板は画面の左半分、奥の板は全体を覆う。手前の板は傾けて、画素ごとに深度を変える。
    const auto tilt = math::Quaternion::FromAxisAngle({0, 1, 0}, 0.5f);
    const auto nearQuad = math::Matrix4::TRS({-1.0f, 0, 2}, tilt, {1, 4, 1});
    const auto farQuad = math::Matrix4::TRS({0, 0, 8}, math::Quaternion::Identity(), {8, 8, 1});

    for (const bool paintNear : {false, true}) {
        SCOPED_TRACE(paintNear);
        Begin();
        Quad(nearQuad, {0, 0, 1, 1}, early);
        Quad(farQuad, {1, 0, 0, 1}, color);
        if (paintNear) {
            Quad(nearQuad, {0, 0, 1, 1}, color);
        }
        const auto pixels = End();
        const auto open = At(pixels, EXTENT * 7 / 8, EXTENT / 2);
        EXPECT_NEAR(open.x, 1.0f, 0.01f);
        for (uint32_t y = 0; y < EXTENT; y += 7) {
            for (uint32_t x = 2; x < EXTENT * 3 / 8; x += 3) {
                const auto covered = At(pixels, x, y);
                EXPECT_NEAR(covered.x, paintNear ? 0.0f : 0.25f, 0.01f) << x << "," << y;
                EXPECT_NEAR(covered.z, paintNear ? 1.0f : 0.25f, 0.01f) << x << "," << y;
            }
        }
    }
}

/// @brief 交差する傾いた板を何枚も重ねても、深度を先に描いた絵は、1 回ずつ描いた絵と 1 画素も違わない。
TEST_F(DepthPrepassShaderTest, KeepsThePictureOfIntersectingSurfaces)
{
    constexpr uint32_t QUADS = 24;
    std::array<r::ResourceHandle<r::ConstantBufferTag>, QUADS> materials;
    std::array<UnlitConstants, QUADS> colors;
    for (uint32_t index = 0; index < QUADS; ++index) {
        materials[index] = m_resources->Buffers().CreateConstant(sizeof(UnlitConstants));
        const float step = static_cast<float>(index + 1) / QUADS;
        colors[index] = {{step, 1.0f - step, static_cast<float>(index % 5) * 0.2f, 1.0f}};
    }
    const auto render = [&](r::ShaderOpacityContract opacity, uint32_t& drawCalls) {
        auto scene = std::make_shared<r::RenderInputs>();
        for (uint32_t index = 0; index < QUADS; ++index) {
            const float turn = static_cast<float>(index);
            const math::Vector3 axis{std::sin(turn * 1.3f), std::cos(turn * 0.7f), std::sin(turn * 2.1f) * 0.3f};
            const math::Vector3 position{std::sin(turn * 2.4f) * 2.0f, std::cos(turn * 1.9f) * 2.0f, 5.0f + std::sin(turn * 3.1f)};
            r::RenderObject object;
            object.firstItem = index;
            object.itemCount = 1;
            object.sourceIndex = index;
            object.colorEligible = true;
            object.world = math::Matrix4::TRS(position, math::Quaternion::FromAxisAngle(axis.Normalized(), turn * 0.9f), {2.5f, 2.5f, 2.5f});
            object.boundsCenter = object.sortPosition = position;
            object.boundsRadius = 16;
            scene->geometry.EditObjects().push_back(object);
            r::RenderMeshItem item;
            item.EditGeometry().objectIndex = index;
            item.EditGeometry().vertexBuffer = m_vertexBuffer;
            item.EditGeometry().indexBuffer = m_indexBuffer;
            item.EditGeometry().vertexCount = 4;
            item.EditGeometry().indexCount = 6;
            item.material.valid = true;
            item.material.shader = m_shader;
            item.material.paramsBuffer = materials[index];
            item.material.doubleSided = true;
            item.material.capabilities.gbufferEquivalentShader = false;
            item.material.shaderCapabilities.opacity = opacity;
            scene->items.push_back(item);
        }
        r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, m_settings, m_hdr, ~0u}};
        context.viewResources = &m_view;
        context.renderInputs = scene;
        context.width = context.height = EXTENT;
        context.isDeferred = true;
        context.frustumCullingEnabled = false;
        context.resourceRegistry.BindTarget(r::resname::HDR, m_hdr);
        Begin();
        for (uint32_t index = 0; index < QUADS; ++index) {
            m_resources->Update(materials[index], &colors[index], sizeof(UnlitConstants));
        }
        r::RenderPassOutputs outputs;
        r::DeferredForwardOpaquePass pass;
        renderer_test::ExecutePassOutsideGraph(pass, context, outputs);
        drawCalls = outputs.stats.drawCalls;
        return End();
    };

    uint32_t onceDraws = 0;
    uint32_t twiceDraws = 0;
    const auto once = render(r::ShaderOpacityContract::UNKNOWN, onceDraws);
    const auto twice = render(r::ShaderOpacityContract::OPAQUE_OUTPUT, twiceDraws);
    EXPECT_EQ(onceDraws, QUADS);
    EXPECT_EQ(twiceDraws, QUADS * 2);
    ASSERT_EQ(once.size(), twice.size());
    size_t different = 0;
    size_t painted = 0;
    for (size_t pixel = 0; pixel < once.size(); pixel += CHANNELS) {
        different += !std::equal(&once[pixel], &once[pixel] + CHANNELS, &twice[pixel]);
        painted += std::abs(once[pixel] - 0.25f) > 0.001f;
    }
    EXPECT_EQ(different, 0u);
    EXPECT_GT(painted, once.size() / CHANNELS / 2) << "板が画面の半分も覆っていないので、重なりを確かめられない";
}

} // namespace
} // namespace fbzz::tests
