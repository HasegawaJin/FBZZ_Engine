/// @file    ThreadedRenderingTests.cpp
/// @brief   実 DX12 のフレーム提出・定数転送・ImGui 入力所有権を画像で検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include "../../../../Graphics/src/RHI/Commands/QueuedComputeComposite.hpp"
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <imgui.h>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <semaphore>
#include <thread>
#include <vector>

namespace fbzz::tests {
namespace {

/// @note hidden window の Present も送信メッセージを待ち得るため、実 host と同じ完了待ち契約を使う。
void PumpGpuWaitMessages()
{
    MSG message{};
    (void)PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
}

struct GuiContextDeleter {
    void operator()(ImGuiContext* context) const
    {
        if (context) {
            ImGui::DestroyContext(context);
        }
    }
};

class ThreadedRenderingTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_com));
        m_window = CreateWindowExW(0, L"STATIC", L"Threaded rendering", WS_POPUP,
            0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        auto native = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 32, 32);
        ASSERT_NE(native.renderer, nullptr);
        m_bundle = renderer::EnableRenderThread(std::move(native));
        m_bundle.renderer->SetRenderWaitPump(&PumpGpuWaitMessages);
        m_bundle.renderer->SetRenderWhenOccluded(true);
        m_resources = std::make_unique<renderer::ResourceManager>(*m_bundle.renderer);
        m_output = m_resources->RenderTargets().Create(16, 16, {1, renderer::Format::RGBA8, false});
        ASSERT_TRUE(m_output.IsValid());
    }
    void TearDown() override
    {
        if (m_bundle.renderer) {
            if (m_open) {
                m_bundle.renderer->EndFrame();
            }
            m_bundle.renderer->WaitForCpuFrame();
        }
        if (m_bundle.imguiRenderer) {
            m_bundle.imguiRenderer->ImGuiShutdown();
        }
        m_context.reset();
        m_resources.reset();
        m_bundle.imguiRenderer.reset();
        if (m_bundle.renderer) {
            m_bundle.renderer->Shutdown();
        }
        m_bundle.renderer.reset();
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_com)) {
            CoUninitialize();
        }
        testkit::Fixture::TearDown();
    }
    void Begin(uint64_t serial)
    {
        m_resources->Lifetime().AdvanceFrame();
        m_bundle.renderer->BeginCpuFrame(serial);
        m_bundle.renderer->BeginFrame();
        m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
        m_bundle.renderer->Clear({0, 0, 0, 1});
        m_open = true;
    }
    void End()
    {
        m_bundle.renderer->EndFrame();
        m_open = false;
    }
    math::Vector4 Read()
    {
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        if (!m_bundle.renderer->CaptureRenderTargetToLinearRGBA(m_output, *m_resources, pixels, width, height) || width != 16 || height != 16) {
            ADD_FAILURE() << "Threaded readback failed";
            return {};
        }
        const size_t index = (8 * 16 + 8) * 4;
        return {pixels[index], pixels[index + 1], pixels[index + 2], pixels[index + 3]};
    }
    HWND m_window = nullptr;
    HRESULT m_com = E_FAIL;
    renderer::RendererBundle m_bundle;
    std::unique_ptr<renderer::ResourceManager> m_resources;
    std::unique_ptr<ImGuiContext, GuiContextDeleter> m_context;
    renderer::ResourceHandle<renderer::RenderTargetTag> m_output;
    bool m_open = false;
};

/// @brief Records real draw and keeps submitted constant bytes.
TEST_F(ThreadedRenderingTest, RecordsRealDrawAndKeepsSubmittedConstantBytes)
{
    const auto* material = m_resources->Shaders().GetErrorMaterial(false);
    ASSERT_NE(material, nullptr);
    const auto state = m_resources->Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
    const std::array<math::Vector3, 3> positions{{{-1, -1, 0.5f}, {-1, 3, 0.5f}, {3, -1, 0.5f}}};
    std::array<renderer::Vertex, 3> vertices{};
    for (size_t index = 0; index < vertices.size(); ++index) vertices[index].position = positions[index];
    const uint32_t indices[] = {0, 1, 2};
    const auto vertex = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::Vertex));
    const auto index = m_resources->Buffers().CreateIndex(indices, 3);
    const auto cameraBuffer = m_resources->Buffers().CreateConstant(sizeof(math::Matrix4) * 3);
    const auto objectBuffer = m_resources->Buffers().CreateConstant(sizeof(math::Matrix4));
    const std::array<math::Matrix4, 3> camera{math::Matrix4::Identity(), math::Matrix4::Identity(), math::Matrix4::Identity()};
    auto world = math::Matrix4::Identity();
    renderer::DrawCall call;
    call.shader = material->shader;
    call.pipelineState = state;
    call.vertexBuffer = vertex;
    call.indexBuffer = index;
    call.indexCount = 3;
    call.constantBuffers[0] = cameraBuffer;
    call.constantBuffers[1] = objectBuffer;
    Begin(1);
    m_resources->Update(cameraBuffer, camera.data(), sizeof(camera));
    m_resources->Update(objectBuffer, &world, sizeof(world));
    m_bundle.renderer->Submit(call, *m_resources);
    End();
    world.m[0][3] = 4.0f;
    const auto first = Read();
    EXPECT_NEAR(first.x, 1.0f, 0.02f);
    EXPECT_NEAR(first.y, 0.0f, 0.02f);
    EXPECT_NEAR(first.z, 1.0f, 0.02f);
    Begin(2);
    m_resources->Update(cameraBuffer, camera.data(), sizeof(camera));
    m_resources->Update(objectBuffer, &world, sizeof(world));
    m_bundle.renderer->Submit(call, *m_resources);
    End();
    const auto second = Read();
    EXPECT_NEAR(second.x, 0.0f, 0.02f);
    EXPECT_NEAR(second.y, 0.0f, 0.02f);
    EXPECT_NEAR(second.z, 0.0f, 0.02f);
}

/// @brief 動的テクスチャの書き換えは、先に積んだ命令の完了を待たずに画素を取り込み、続く描画に反映する。
TEST_F(ThreadedRenderingTest, DynamicTextureUpdateTakesItsPixelsWithoutWaitingForEarlierCommands)
{
    constexpr uint32_t SIZE = 2;
    constexpr uint32_t ROW_PITCH = 12; // 2 画素 (8 バイト) の後に 4 バイトの余白がある行。
    const auto copy = m_resources->Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
        / "PostProcess/Color/CopyColor.hlsl").generic_string());
    const auto state = m_resources->Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
    const auto dynamic = m_resources->RenderTargets().CreateDynamicTexture(SIZE, SIZE, renderer::DynamicTextureFormat::RGBA8);
    ASSERT_TRUE(copy && state && dynamic);
    auto* const texture = m_resources->Get(dynamic);
    ASSERT_NE(texture, nullptr);
    std::array<uint8_t, static_cast<size_t>(ROW_PITCH) * SIZE> pixels{};
    for (const size_t red : {0, 4, 12, 16}) {
        pixels[red] = 255;
        pixels[red + 3] = 255;
    }

    // 先に積む命令は、書き換えの呼び出しが戻るまで終わらない。完了を待つ実装なら、ここが時間切れになる。
    Begin(1);
    std::binary_semaphore returned{0};
    bool waited = false;
    ASSERT_TRUE(m_bundle.renderer->RecordResourceUpdate([&] { waited = !returned.try_acquire_for(std::chrono::seconds(2)); }));
    const uint64_t version = texture->GetContentVersion();
    EXPECT_TRUE(texture->UpdateRegion(0, 0, SIZE, SIZE, pixels.data(), ROW_PITCH));
    returned.release();
    EXPECT_EQ(texture->GetContentVersion(), version + 1);

    // 戻った後に元の画素を消しても、転送する画素は変わらない。
    pixels.fill(0);
    renderer::DrawCall draw;
    draw.shader = copy;
    draw.pipelineState = state;
    draw.vertexCount = 3;
    draw.textures[5] = dynamic;
    m_bundle.renderer->Submit(draw, *m_resources);
    End();

    const auto color = Read();
    EXPECT_FALSE(waited);
    EXPECT_NEAR(color.x, 1.0f, 0.02f);
    EXPECT_NEAR(color.y, 0.0f, 0.02f);
    EXPECT_NEAR(color.z, 0.0f, 0.02f);
    EXPECT_FALSE(texture->UpdateRegion(1, 1, SIZE, SIZE, pixels.data(), ROW_PITCH));
    EXPECT_EQ(texture->GetContentVersion(), version + 1);
}

/// @brief フレームの途中で作った動的テクスチャは、書き込む前は 0 を、書き込んだ後はその画素を読ませる。
TEST_F(ThreadedRenderingTest, DynamicTextureCreatedInsideAFrameStartsAsZero)
{
    const auto copy = m_resources->Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
        / "PostProcess/Color/CopyColor.hlsl").generic_string());
    const auto state = m_resources->Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
    ASSERT_TRUE(copy && state);
    renderer::DrawCall draw;
    draw.shader = copy;
    draw.pipelineState = state;
    draw.vertexCount = 3;

    Begin(1);
    m_bundle.renderer->Clear({1, 1, 1, 1});
    draw.textures[5] = m_resources->RenderTargets().CreateDynamicTexture(64, 64, renderer::DynamicTextureFormat::RGBA8);
    ASSERT_NE(m_resources->Get(draw.textures[5]), nullptr);
    m_bundle.renderer->Submit(draw, *m_resources);
    End();
    const auto empty = Read();
    EXPECT_NEAR(empty.x, 0.0f, 0.02f);
    EXPECT_NEAR(empty.y, 0.0f, 0.02f);

    // 作った直後の書き込みが、0 にする命令に消されない。
    Begin(2);
    draw.textures[5] = m_resources->RenderTargets().CreateDynamicTexture(64, 64, renderer::DynamicTextureFormat::RGBA8);
    const std::vector<uint8_t> white(static_cast<size_t>(64) * 64 * 4, 255);
    ASSERT_TRUE(m_resources->Get(draw.textures[5])->UpdateRegion(0, 0, 64, 64, white.data(), 64 * 4));
    m_bundle.renderer->Submit(draw, *m_resources);
    End();
    EXPECT_NEAR(Read().x, 1.0f, 0.02f);
}

/// @brief 描画スレッドで作ったテクスチャを、描画の間に差し替えても、実行中の描画は前の画素を、次の描画は新しい画素を読む。
TEST_F(ThreadedRenderingTest, QueuedTextureUploadReplacesTheContentsBetweenFrames)
{
    const auto copy = m_resources->Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
        / "PostProcess/Color/CopyColor.hlsl").generic_string());
    const auto state = m_resources->Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
    ASSERT_TRUE(copy && state);
    auto& textures = m_resources->Textures();
    uint64_t serial = 0;
    renderer::ResourceHandle<renderer::TextureTag> handle;
    const auto draw = [&] {
        if (!handle.IsValid()) {
            return;
        }
        renderer::DrawCall call;
        call.shader = copy;
        call.pipelineState = state;
        call.vertexCount = 3;
        call.textures[5] = handle;
        m_bundle.renderer->Submit(call, *m_resources);
    };

    // 赤い 4x4 を載せ、緑の 64x64 へ差し替える。どちらも、転送が終わるまで描画を続けてから公開する。
    for (const uint32_t size : {4u, 64u}) {
        auto pixels = std::make_shared<renderer::DecodedTextureMips>();
        std::vector<uint8_t> texels(static_cast<size_t>(size) * size * 4, 0);
        for (size_t index = 0; index < texels.size(); index += 4) {
            texels[index + (size == 4u ? 0 : 1)] = 255;
            texels[index + 3] = 255;
        }
        pixels->mips.push_back({size, size, std::move(texels)});
        pixels->sourceWidth = size;
        pixels->sourceHeight = size;
        Begin(++serial);
        const uint64_t ticket = textures.QueueUpload(std::move(pixels));
        ASSERT_NE(ticket, 0u);
        draw();
        End();
        auto status = renderer::UploadStatus::PENDING;
        for (int frame = 0; frame < 200 && status == renderer::UploadStatus::PENDING; ++frame) {
            Begin(++serial);
            status = textures.GetUploadStatus(ticket);
            textures.SubmitQueuedUploads();
            draw();
            End();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_EQ(status, renderer::UploadStatus::COMPLETE);

        // 前の実体を使う描画を積んだ後で差し替える。前の実体は、その描画が終わるまで残る。
        Begin(++serial);
        draw();
        bool adopted = false;
        handle = textures.PublishQueued(ticket, handle, "Textures/Queued.png", false, adopted);
        ASSERT_TRUE(adopted && handle.IsValid());
        draw();
        End();
        const auto color = Read();
        EXPECT_NEAR(color.x, size == 4u ? 1.0f : 0.0f, 0.02f);
        EXPECT_NEAR(color.y, size == 4u ? 0.0f : 1.0f, 0.02f);
        EXPECT_EQ(m_resources->Get(handle)->GetWidth(), size);
    }
}

/// @brief Queued compute composite uses current pixels and skips rejected dispatch.
TEST_F(ThreadedRenderingTest, QueuedComputeCompositeUsesCurrentPixelsAndSkipsRejectedDispatch)
{
    testkit::TempDir temporary;
    ASSERT_TRUE(temporary.IsValid());
    const auto path = temporary.File("QueuedComposite.cs.hlsl");
    {
        std::ofstream shader(path, std::ios::binary);
        shader << R"hlsl(/// @file    QueuedComposite.cs.hlsl
/// @brief   Produce a frame-specific color for conditional composite readback.
/// @author  Hasegawa Jin
/// @date    2026-10-30
cbuffer Indices : register(b14) { uint4 pixel[8]; uint4 vertex[1]; uint4 uav[2]; };
cbuffer Input : register(b5) { float4 tint; };
[numthreads(8,8,1)] void CSMain(uint3 id : SV_DispatchThreadID) {
    RWTexture2D<float4> output = ResourceDescriptorHeap[uav[0].x];
    output[id.xy] = tint;
}
)hlsl";
        ASSERT_TRUE(shader.good());
    }
    const auto computeShader = m_resources->Shaders().Load(path.generic_string());
    const auto copyShader = m_resources->Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
        / "PostProcess/Color/CopyColor.hlsl").generic_string());
    const auto texture = m_resources->RenderTargets().CreateComputeTexture(16, 16);
    const auto constants = m_resources->Buffers().CreateConstant(sizeof(math::Vector4));
    const auto state = m_resources->Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
    ASSERT_TRUE(computeShader && copyShader && texture && constants && state);
    renderer::ComputeCall compute;
    compute.shader = computeShader;
    compute.constantBuffers[5] = constants;
    compute.uavOutputs[0] = texture;
    compute.dispatchX = compute.dispatchY = 2;
    renderer::DrawCall draw;
    draw.shader = copyShader;
    draw.pipelineState = state;
    draw.vertexCount = 3;
    draw.textures[5] = texture;
    for (uint64_t frame = 1; frame <= 3; ++frame) {
        SCOPED_TRACE(frame);
        Begin(frame);
        const math::Vector4 tint = frame == 1 ? math::Vector4{1, 0, 0, 1} : math::Vector4{0, 0, 1, 1};
        m_resources->Update(constants, &tint, sizeof(tint));
        compute.shader = frame == 2 ? renderer::ResourceHandle<renderer::ShaderTag>{} : computeShader;
        renderer::compute_composite_detail::Submit(*m_bundle.renderer, *m_resources, compute, m_output, draw);
        End();
        const auto pixel = Read();
        EXPECT_NEAR(pixel.x, frame == 1 ? 1.0f : 0.0f, 0.02f);
        EXPECT_NEAR(pixel.y, 0.0f, 0.02f);
        EXPECT_NEAR(pixel.z, frame == 3 ? 1.0f : 0.0f, 0.02f);
    }
}

/// @brief Color attachments preserve selection after rejection and restore ordinary targets.
TEST_F(ThreadedRenderingTest, ColorAttachmentsPreserveSelectionAfterRejectionAndRestoreOrdinaryTargets)
{
    auto& r = *m_bundle.renderer;
    auto& resources = *m_resources;
    const auto other = resources.RenderTargets().Create(16, 16, {2, renderer::Format::RGBA8, false});
    const auto smallerTarget = resources.RenderTargets().Create(8, 8, {1, renderer::Format::RGBA8, false});
    const auto hdr = resources.RenderTargets().Create(16, 16, {1, renderer::Format::RGBA16F, false});
    const auto depth = resources.RenderTargets().Create(16, 16, {1, renderer::Format::RGBA8, true});
    const auto retired = resources.RenderTargets().Create(16, 16, {1, renderer::Format::RGBA8, false});
    ASSERT_TRUE(other && smallerTarget && hdr && depth && retired);
    resources.Release(retired);
    using Attachment = renderer::RenderTargetColorAttachment;
    const std::array selected{Attachment{m_output, 0}, Attachment{other, 1}};
    const std::array duplicate{Attachment{m_output, 0}, Attachment{m_output, 0}};
    const std::array wrongSize{Attachment{m_output, 0}, Attachment{smallerTarget, 0}};
    const std::array wrongFormat{Attachment{m_output, 0}, Attachment{hdr, 0}};
    const std::array withDepth{Attachment{m_output, 0}, Attachment{depth, 0}};
    const std::array lost{Attachment{m_output, 0}, Attachment{retired, 0}};
    const std::array wrongIndex{Attachment{m_output, 0}, Attachment{other, 2}};
    const std::array<Attachment, 9> oversized{};
    Begin(1);
    r.SetRenderTarget(other, resources);
    r.Clear({0, 0, 1, 1});
    ASSERT_TRUE(r.SetRenderTargetColors(selected, resources));
    EXPECT_FALSE(r.SetRenderTargetColors({}, resources));
    EXPECT_FALSE(r.SetRenderTargetColors(duplicate, resources));
    EXPECT_FALSE(r.SetRenderTargetColors(wrongSize, resources));
    EXPECT_FALSE(r.SetRenderTargetColors(wrongFormat, resources));
    EXPECT_FALSE(r.SetRenderTargetColors(withDepth, resources));
    EXPECT_FALSE(r.SetRenderTargetColors(lost, resources));
    EXPECT_FALSE(r.SetRenderTargetColors(wrongIndex, resources));
    EXPECT_FALSE(r.SetRenderTargetColors(oversized, resources));
    r.Clear({0, 1, 0, 1});
    r.ClearDepth();
    r.SetRenderTarget({}, resources);
    End();
    const auto selectedColor = Read();
    EXPECT_NEAR(selectedColor.x, 0, 0.002f);
    EXPECT_NEAR(selectedColor.y, 1, 0.002f);
    std::vector<float> untouched;
    uint32_t width = 0, height = 0;
    ASSERT_TRUE(r.CaptureRenderTargetToLinearRGBA(other, resources, untouched, width, height));
    ASSERT_EQ(width, 16u);
    ASSERT_EQ(height, 16u);
    const auto center = (8u * width + 8u) * 4u;
    EXPECT_NEAR(untouched[center + 1], 0, 0.002f);
    EXPECT_NEAR(untouched[center + 2], 1, 0.002f);
    const auto copy = resources.Shaders().Load(std::string(FBZZ_GRAPHICS_SHADER_ROOT) + "/PostProcess/Color/CopyColor.hlsl");
    const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
    ASSERT_TRUE(copy && state);
    renderer::DrawCall draw;
    draw.shader = copy;
    draw.pipelineState = state;
    draw.vertexCount = 3;
    draw.textures[5] = resources.RenderTargets().GetColorTexture(other, 1);
    Begin(2);
    r.Submit(draw, resources);
    End();
    EXPECT_NEAR(Read().y, 1, 0.002f);
    Begin(3);
    ASSERT_TRUE(r.SetRenderTargetColors(selected, resources));
    r.Clear({1, 0, 0, 1});
    r.SetRenderTarget(m_output, resources);
    r.Clear({0, 0, 1, 1});
    End();
    EXPECT_NEAR(Read().z, 1, 0.002f);
    Begin(4);
    r.Submit(draw, resources);
    End();
    const auto retainedColor = Read();
    EXPECT_NEAR(retainedColor.x, 1, 0.002f);
    EXPECT_NEAR(retainedColor.z, 0, 0.002f);
}

/// @brief Recorded profiler views keep pixels and rejected view out of completed snapshot.
TEST_F(ThreadedRenderingTest, RecordedProfilerViewsKeepPixelsAndRejectedViewOutOfCompletedSnapshot)
{
    auto& r = *m_bundle.renderer;
    for (uint64_t frame = 1; frame <= 5; ++frame) {
        Begin(frame);
        renderer::GpuProfilerViewMetadata metadata;
        metadata.applicationFrameSerial = frame;
        metadata.sceneGeneration = 9;
        metadata.planGeneration = 3;
        metadata.resourceEpoch = m_resources->Lifetime().CurrentEpoch().GetGeneration();
        metadata.outputId = m_output.id;
        metadata.outputGeneration = m_output.gen;
        metadata.viewId = 101;
        metadata.width = metadata.height = 16;

        ASSERT_TRUE(r.GpuProfRecordView(metadata));
        metadata.viewId = 999;
        r.GpuProfBeginPass("first");
        r.Clear({0.25f, 0.5f, 0.75f, 1});
        r.GpuProfEndPass("first");
        r.GpuProfEndRecordedView();
        metadata.width = 0;
        ASSERT_TRUE(r.GpuProfRecordView(metadata));
        r.GpuProfBeginPass("rejected");
        r.Clear({0, 0, 0, 1});
        r.GpuProfEndPass("rejected");
        r.GpuProfEndRecordedView();
        metadata.viewId = 102;
        metadata.width = 16;
        ASSERT_TRUE(r.GpuProfRecordView(metadata));
        r.GpuProfBeginPass("second");
        r.Clear({0.75f, 0.5f, 0.25f, 1});
        r.GpuProfEndPass("second");
        r.GpuProfEndRecordedView();
        End();

        const auto pixel = Read();
        EXPECT_VEC3_NEAR(math::Vector3(pixel.x, pixel.y, pixel.z), math::Vector3(0.75f, 0.5f, 0.25f), 0.01f);
        if (frame >= 3) {
            const auto snapshot = r.GpuProfGetSnapshot();
            ASSERT_TRUE(snapshot.available && snapshot.complete);
            ASSERT_EQ(snapshot.passes.size(), 2u);
            EXPECT_EQ(snapshot.passes[0].name, "first");
            EXPECT_EQ(snapshot.passes[0].metadata.viewId, 101u);
            EXPECT_EQ(snapshot.passes[1].name, "second");
            EXPECT_EQ(snapshot.passes[1].metadata.viewId, 102u);
            for (const auto& pass : snapshot.passes) {
                EXPECT_TRUE(pass.available);
                EXPECT_EQ(pass.metadata.sceneGeneration, 9u);
                EXPECT_EQ(pass.metadata.planGeneration, 3u);
                EXPECT_EQ(pass.metadata.outputGeneration, m_output.gen);
            }
        }
    }
}

/// @brief ImGui frame survives next UI frame on producer.
TEST_F(ThreadedRenderingTest, ImGuiFrameSurvivesNextUiFrameOnProducer)
{
    m_context.reset(ImGui::CreateContext());
    ImGui::SetCurrentContext(m_context.get());
    ImGui::GetIO().IniFilename = nullptr;
    m_bundle.imguiRenderer->ImGuiInit(m_window);
    Begin(1);
    m_bundle.imguiRenderer->ImGuiNewFrame();
    ImGui::GetIO().DisplaySize = {16, 16};
    ImGui::NewFrame();
    ImGui::GetBackgroundDrawList()->AddRectFilled({0, 0}, {16, 16}, IM_COL32(255, 0, 0, 255));
    ImGui::Render();
    m_bundle.imguiRenderer->ImGuiRenderDrawData();
    End();
    m_bundle.renderer->BeginCpuFrame(2);
    m_bundle.imguiRenderer->ImGuiNewFrame();
    ImGui::GetIO().DisplaySize = {16, 16};
    ImGui::NewFrame();
    ImGui::GetBackgroundDrawList()->AddRectFilled({0, 0}, {16, 16}, IM_COL32(0, 0, 255, 255));
    const auto first = Read();
    EXPECT_NEAR(first.x, 1.0f, 0.02f);
    EXPECT_NEAR(first.z, 0.0f, 0.02f);
    m_bundle.renderer->BeginFrame();
    m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
    m_bundle.renderer->Clear({0, 0, 0, 1});
    m_open = true;
    ImGui::Render();
    m_bundle.imguiRenderer->ImGuiRenderDrawData();
    End();
    const auto second = Read();
    EXPECT_NEAR(second.x, 0.0f, 0.02f);
    EXPECT_NEAR(second.z, 1.0f, 0.02f);
}

/// @brief Additional native window can render resize and close.
TEST_F(ThreadedRenderingTest, AdditionalNativeWindowCanRenderResizeAndClose)
{
    m_context.reset(ImGui::CreateContext());
    ImGui::SetCurrentContext(m_context.get());
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    m_bundle.imguiRenderer->ImGuiInit(m_window);
    // 実 OS window と swap chain を検証するが、テスト用の追加 window は表示しない。
    ImGui::GetPlatformIO().Platform_ShowWindow = [](ImGuiViewport*) {};
    for (uint64_t frame = 1; frame <= 6; ++frame) {
        Begin(frame);
        m_bundle.imguiRenderer->ImGuiNewFrame();
        ImGui::NewFrame();
        if (frame <= 4) {
            ImGui::SetNextWindowPos({100, 100}, ImGuiCond_Always);
            ImGui::SetNextWindowSize(frame <= 2 ? ImVec2{100, 100} : ImVec2{120, 100}, ImGuiCond_Always);
            ImGui::Begin("Detached native test", nullptr, ImGuiWindowFlags_NoSavedSettings);
            ImGui::TextUnformatted("Owned viewport input");
            ImGui::End();
        }
        ImGui::Render();
        m_bundle.imguiRenderer->ImGuiRenderDrawData();
        m_bundle.imguiRenderer->ImGuiRenderPlatformWindows();
        if (frame == 2) {
            EXPECT_GT(ImGui::GetPlatformIO().Viewports.Size, 1);
        }
        End();
    }
    m_bundle.renderer->WaitForCpuFrame();
    EXPECT_EQ(ImGui::GetPlatformIO().Viewports.Size, 1);
}

} /// @note namespace
} /// @note namespace fbzz::tests
