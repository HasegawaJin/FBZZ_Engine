/// @file    ThreadedRendererCallKindTests.cpp
/// @brief   ThreadedRenderer の分類表 (記録・同期) と、実際の描画スレッドへの渡し方が一致することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "../../../../Graphics/src/RHI/Commands/PrecompiledDraw.hpp"
#include "../../../../Graphics/src/RHI/Commands/ThreadedRendererCalls.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <semaphore>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace fbzz::tests {
namespace {

using renderer::RendererCall;
using renderer::RendererCallKind;

/// @note 束縛できるかの問い合わせを同期にすると、TAA が毎フレーム、積んだ全命令の完了までゲームを止める。
static_assert(renderer::KindOf(RendererCall::CanSetRenderTargetColors) == RendererCallKind::LOCAL);

/// @brief 実デバイス側で呼び出しごとに数える。描画スレッドから書き、生産側から読む。
class CallHits {
public:
    void Hit(RendererCall call) { m_counts[static_cast<size_t>(call)].fetch_add(1); }
    int Get(RendererCall call) const { return m_counts[static_cast<size_t>(call)].load(); }

private:
    std::array<std::atomic<int>, renderer::RENDERER_CALL_COUNT> m_counts{}; ///< 呼び出しごとの到達回数。
};

/// @brief 大きさだけを持つ定数バッファー。
class SizedConstantBuffer final : public renderer::IConstantBuffer {
public:
    explicit SizedConstantBuffer(size_t bytes) : m_bytes(bytes) {}
    void Update(const void*, size_t) override {}
    size_t GetSize() const override { return m_bytes; }

private:
    size_t m_bytes; ///< 大きさ [byte]。
};

/// @brief 要素の数と大きさだけを持つ構造化バッファー。
class SizedStructuredBuffer final : public renderer::IStructuredBuffer {
public:
    SizedStructuredBuffer(uint32_t count, uint32_t stride) : m_count(count), m_stride(stride) {}
    void Update(const void*, size_t) override {}
    uint32_t GetElementCount() const override { return m_count; }
    uint32_t GetStride() const override { return m_stride; }
    size_t GetSize() const override { return static_cast<size_t>(m_count) * m_stride; }

private:
    uint32_t m_count; ///< 要素の数。
    uint32_t m_stride; ///< 要素 1 つの大きさ [byte]。
};

class CountingRhi final : public renderer::IRenderer {
public:
    explicit CountingRhi(CallHits& hits) : m_hits(hits) {}
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override { m_presentStatus = nextPresentStatus; }
    renderer::PresentStatus GetPresentStatus() const override
    {
        m_hits.Hit(RendererCall::GetPresentStatus);
        return m_presentStatus;
    }
    renderer::PresentStatus nextPresentStatus = renderer::PresentStatus::PRESENTED; ///< 次の EndFrame で確定する表示結果。
    void Clear(const math::Vector4&) override { m_hits.Hit(RendererCall::Clear); }
    void Submit(const renderer::DrawCall&, renderer::ResourceManager&) override { m_hits.Hit(RendererCall::Submit); }
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override { m_hits.Hit(RendererCall::Dispatch); }
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 1; }
    uint32_t GetHeight() const override { return 1; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&) override
    {
        m_hits.Hit(RendererCall::SetRenderTarget);
    }
    void ClearDepth() override { m_hits.Hit(RendererCall::ClearDepth); }
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override { m_hits.Hit(RendererCall::SetViewport); }
    void SetRenderWhenOccluded(bool) override { m_hits.Hit(RendererCall::SetRenderWhenOccluded); }
    void BeginComputeBatch() override { m_hits.Hit(RendererCall::BeginComputeBatch); }
    void EndComputeBatch() override { m_hits.Hit(RendererCall::EndComputeBatch); }
    void PrecompileDraw(const renderer::DrawCall&, const renderer::DrawTargetBinding& target, renderer::ResourceManager&) override
    {
        m_hits.Hit(RendererCall::PrecompileDraw);
        lastPrecompileTarget = target;
    }
    void SetVSync(bool) override { m_hits.Hit(RendererCall::SetVSync); }
    void ClearDepthRegion(uint32_t, uint32_t, uint32_t, uint32_t) override { m_hits.Hit(RendererCall::ClearDepthRegion); }
    void SetRenderTargetFace(renderer::ResourceHandle<renderer::RenderTargetTag>, uint32_t, uint32_t,
        renderer::ResourceManager&) override
    {
        m_hits.Hit(RendererCall::SetRenderTargetFace);
    }
    void SubmitGraphBarriers(std::span<const renderer::GraphBarrierCommand>, renderer::ResourceManager&) override
    {
        m_hits.Hit(RendererCall::SubmitGraphBarriers);
    }
    void GpuProfBeginFrame() override { m_hits.Hit(RendererCall::GpuProfBeginFrame); }
    void GpuProfEndFrame() override { m_hits.Hit(RendererCall::GpuProfEndFrame); }
    void GpuProfBeginPass(const char*) override { m_hits.Hit(RendererCall::GpuProfBeginPass); }
    void GpuProfEndPass(const char*) override { m_hits.Hit(RendererCall::GpuProfEndPass); }
    void GpuProfCollect() override { m_hits.Hit(RendererCall::GpuProfCollect); }
    void GpuProfEndView() override { m_hits.Hit(RendererCall::GpuProfEndView); }
    bool GpuProfBeginView(const renderer::GpuProfilerViewMetadata&) override
    {
        m_hits.Hit(RendererCall::GpuProfBeginView);
        return true;
    }
    bool RenderDebugPreview(const renderer::DrawCall&, renderer::ResourceHandle<renderer::RenderTargetTag>,
        renderer::ResourceManager&) override
    {
        m_hits.Hit(RendererCall::RenderDebugPreview);
        return true;
    }
    bool TryDispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override
    {
        m_hits.Hit(RendererCall::TryDispatch);
        return true;
    }
    uint64_t GetLatePipelineBuildCount() const override
    {
        m_hits.Hit(RendererCall::GetLatePipelineBuildCount);
        return 0;
    }
    bool BuildAccelerationStructure(renderer::ResourceHandle<renderer::AccelerationStructureTag>,
        renderer::ResourceManager&) override
    {
        m_hits.Hit(RendererCall::BuildAccelerationStructure);
        return true;
    }
    bool CanSetRenderTargetColors(std::span<const renderer::RenderTargetColorAttachment>, renderer::ResourceManager&) const override
    {
        return true;
    }
    bool SetRenderTargetColors(std::span<const renderer::RenderTargetColorAttachment>, renderer::ResourceManager&) override
    {
        m_hits.Hit(RendererCall::SetRenderTargetColors);
        return true;
    }
    renderer::DrawTargetBinding lastPrecompileTarget; ///< 最後に PrecompileDraw へ渡った描画先。生産側スレッドで書く。
    std::array<std::thread::id, 2> bufferThreads; ///< 最後に定数バッファー (0) と構造化バッファー (1) を作ったスレッド。

private:
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t bytes) override
    {
        bufferThreads[0] = std::this_thread::get_id();
        return std::make_unique<SizedConstantBuffer>(bytes);
    }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t count, uint32_t stride) override
    {
        bufferThreads[1] = std::this_thread::get_id();
        return std::make_unique<SizedStructuredBuffer>(count, stride);
    }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    CallHits& m_hits; ///< 到達回数の記録先。
    renderer::PresentStatus m_presentStatus = renderer::PresentStatus::NOT_PRESENTED; ///< 実デバイス側で確定した表示結果。
};

class StubGui final : public renderer::IImGuiRenderer {
public:
    void ImGuiInit(void*) override {}
    void ImGuiShutdown() override {}
    void ImGuiNewFrame() override {}
    void ImGuiRenderDrawData() override {}
    void ImGuiRenderPlatformWindows() override {}
    void* GetImTextureID(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&, int) override { return nullptr; }
    void* GetImTextureID(renderer::ResourceHandle<renderer::TextureTag>, renderer::ResourceManager&) override { return nullptr; }
};

/// @brief IRenderer の入口から 1 回だけ呼ぶ操作と、表で期待する分類。
struct CallProbe {
    RendererCall call; ///< 表の行。実デバイスに届いた回数もこの行で数える。
    RendererCallKind expected; ///< このテストが期待する分類。表と食い違えば表の更新漏れ。
    std::function<void(renderer::IRenderer&, renderer::ResourceManager&)> invoke; ///< 呼び出し。
};

std::vector<CallProbe> MakeProbes()
{
    constexpr auto RECORD = RendererCallKind::RECORD;
    constexpr auto PRESERVING = RendererCallKind::RECORD_BUFFER_PRESERVING;
    constexpr auto SYNC = RendererCallKind::SYNC;
    using R = renderer::IRenderer;
    using M = renderer::ResourceManager;
    return {
        {RendererCall::SetRenderWhenOccluded, RECORD, [](R& r, M&) { r.SetRenderWhenOccluded(true); }},
        {RendererCall::Submit, RECORD, [](R& r, M& m) { r.Submit(renderer::DrawCall{}, m); }},
        {RendererCall::Dispatch, RECORD, [](R& r, M& m) { r.Dispatch(renderer::ComputeCall{}, m); }},
        {RendererCall::BeginComputeBatch, RECORD, [](R& r, M&) { r.BeginComputeBatch(); }},
        {RendererCall::EndComputeBatch, RECORD, [](R& r, M&) { r.EndComputeBatch(); }},
        {RendererCall::SetVSync, RECORD, [](R& r, M&) { r.SetVSync(true); }},
        {RendererCall::ClearDepth, RECORD, [](R& r, M&) { r.ClearDepth(); }},
        {RendererCall::ClearDepthRegion, RECORD, [](R& r, M&) { r.ClearDepthRegion(0, 0, 1, 1); }},
        {RendererCall::SetViewport, RECORD, [](R& r, M&) { r.SetViewport(0, 0, 1, 1); }},
        {RendererCall::SetRenderTargetFace, RECORD, [](R& r, M& m) { r.SetRenderTargetFace({}, 0, 0, m); }},
        {RendererCall::SubmitGraphBarriers, RECORD, [](R& r, M& m) { r.SubmitGraphBarriers({}, m); }},
        {RendererCall::GpuProfBeginFrame, RECORD, [](R& r, M&) { r.GpuProfBeginFrame(); }},
        {RendererCall::GpuProfEndFrame, RECORD, [](R& r, M&) { r.GpuProfEndFrame(); }},
        {RendererCall::GpuProfBeginPass, RECORD, [](R& r, M&) { r.GpuProfBeginPass("Probe"); }},
        {RendererCall::GpuProfEndPass, RECORD, [](R& r, M&) { r.GpuProfEndPass("Probe"); }},
        {RendererCall::GpuProfEndView, RECORD, [](R& r, M&) { r.GpuProfEndView(); }},
        {RendererCall::GpuProfCollect, RECORD, [](R& r, M&) { r.GpuProfCollect(); }},
        {RendererCall::Clear, PRESERVING, [](R& r, M&) { r.Clear(math::Vector4{}); }},
        {RendererCall::SetRenderTarget, PRESERVING, [](R& r, M& m) { r.SetRenderTarget({}, m); }},
        {RendererCall::SetRenderTargetColors, PRESERVING, [](R& r, M& m) {
            const std::array<renderer::RenderTargetColorAttachment, 1> colors{};
            (void)r.SetRenderTargetColors(colors, m);
        }},
        {RendererCall::RenderDebugPreview, SYNC, [](R& r, M& m) { (void)r.RenderDebugPreview(renderer::DrawCall{}, {}, m); }},
        {RendererCall::TryDispatch, SYNC, [](R& r, M& m) { (void)r.TryDispatch(renderer::ComputeCall{}, m); }},
        {RendererCall::GetLatePipelineBuildCount, SYNC, [](R& r, M&) { (void)r.GetLatePipelineBuildCount(); }},
        {RendererCall::BuildAccelerationStructure, SYNC, [](R& r, M& m) { (void)r.BuildAccelerationStructure({}, m); }},
        {RendererCall::GpuProfBeginView, SYNC, [](R& r, M&) { (void)r.GpuProfBeginView(renderer::GpuProfilerViewMetadata{}); }},
    };
}

class ThreadedRendererCallKindTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        auto rhi = std::make_unique<CountingRhi>(m_hits);
        m_rhi = rhi.get();
        renderer::RendererBundle native{std::move(rhi), std::make_unique<StubGui>()};
        m_bundle = renderer::EnableRenderThread(std::move(native));
        ASSERT_TRUE(m_bundle.renderer != nullptr);
        m_resources = std::make_unique<renderer::ResourceManager>(*m_bundle.renderer);
    }
    void TearDown() override
    {
        if (m_bundle.renderer) {
            m_bundle.renderer->WaitForCpuFrame();
        }
        m_resources.reset();
        m_bundle.imguiRenderer.reset();
        m_bundle.renderer.reset();
        testkit::Fixture::TearDown();
    }
    CallHits m_hits; ///< 実デバイスへ届いた呼び出しの回数。
    CountingRhi* m_rhi = nullptr; ///< 描画スレッド付きの描画器が所有する実デバイス。先回りの描画先を読む。
    renderer::RendererBundle m_bundle; ///< 描画スレッド付きの描画器。
    std::unique_ptr<renderer::ResourceManager> m_resources; ///< 描画器へ紐づく資源管理者。
};

class RendererCallTableTest : public testkit::Fixture {};

/// @brief 表の呼び出し名は重複せず、列挙値と添字が一致する。
TEST_F(RendererCallTableTest, NamesAreUniqueAndIndexedByEnumeration)
{
    std::set<std::string> names;
    for (size_t index = 0; index < renderer::RENDERER_CALL_COUNT; ++index) {
        const std::string name = renderer::RENDERER_CALLS[index].name;
        EXPECT_FALSE(name.empty());
        EXPECT_TRUE(names.insert(name).second) << name << " が表に二度ある";
        EXPECT_EQ(static_cast<int>(renderer::KindOf(static_cast<RendererCall>(index))),
            static_cast<int>(renderer::RENDERER_CALLS[index].kind));
    }
    EXPECT_EQ(names.size(), renderer::RENDERER_CALL_COUNT);
    EXPECT_EQ(std::strcmp(renderer::RENDERER_CALLS[static_cast<size_t>(RendererCall::TryDispatch)].name, "TryDispatch"), 0);
}

/// @brief 表の全ての分類に 1 行以上ある。
TEST_F(RendererCallTableTest, EveryKindIsUsed)
{
    std::array<size_t, static_cast<size_t>(RendererCallKind::FRAME) + 1> counts{};
    for (const auto& info : renderer::RENDERER_CALLS) {
        ++counts[static_cast<size_t>(info.kind)];
    }
    for (size_t kind = 0; kind < counts.size(); ++kind) {
        EXPECT_GT(counts[kind], 0u) << "分類 " << kind << " の行がない";
    }
}

/// @brief 記録は CPU フレームの送信まで実デバイスへ届かず、同期は戻る前に実デバイスで完了する。
TEST_F(ThreadedRendererCallKindTest, ProbedCallsFollowTheirDeclaredKind)
{
    auto& renderer = *m_bundle.renderer;
    uint64_t frame = 0;
    for (const auto& probe : MakeProbes()) {
        const std::string name = renderer::RENDERER_CALLS[static_cast<size_t>(probe.call)].name;
        SCOPED_TRACE(name);
        ASSERT_EQ(static_cast<int>(renderer::KindOf(probe.call)), static_cast<int>(probe.expected)) << name << " の分類が表と違う";
        const int before = m_hits.Get(probe.call);
        renderer.BeginCpuFrame(++frame);
        renderer.BeginFrame();
        probe.invoke(renderer, *m_resources);
        if (probe.expected == RendererCallKind::SYNC) {
            EXPECT_EQ(m_hits.Get(probe.call), before + 1) << name << " は戻る前に描画スレッドで完了する";
        } else {
            EXPECT_EQ(m_hits.Get(probe.call), before) << name << " は送信まで描画スレッドへ届かない";
        }
        renderer.EndFrame();
        renderer.WaitForCpuFrame();
        EXPECT_EQ(m_hits.Get(probe.call), before + 1) << name << " は送信後に 1 回だけ実行される";
    }
}

/// @brief WHILE_IDLE の生成は、積んだ命令を描画スレッドへ流さず、呼んだスレッドで済む。
TEST_F(ThreadedRendererCallKindTest, BuffersAreCreatedWithoutRunningPendingCommands)
{
    auto& renderer = *m_bundle.renderer;
    renderer.BeginCpuFrame(1);
    renderer.BeginFrame();
    const int before = m_hits.Get(RendererCall::ClearDepth);
    renderer.ClearDepth();

    const auto constants = m_resources->Buffers().CreateConstant(256);
    const auto structured = m_resources->Buffers().CreateStructured(nullptr, 4, sizeof(uint32_t));

    EXPECT_NE(m_resources->Get(constants), nullptr);
    EXPECT_NE(m_resources->Get(structured), nullptr);
    EXPECT_EQ(m_rhi->bufferThreads[0], std::this_thread::get_id());
    EXPECT_EQ(m_rhi->bufferThreads[1], std::this_thread::get_id());
    EXPECT_EQ(m_hits.Get(RendererCall::ClearDepth), before) << "バッファーを作るために、積んだ命令の完了まで待った";

    renderer.EndFrame();
    renderer.WaitForCpuFrame();
    EXPECT_EQ(m_hits.Get(RendererCall::ClearDepth), before + 1);
    m_resources->Release(constants);
    m_resources->Release(structured);
}

/// @brief WHILE_IDLE の生成も、渡し済みのパケットが終わるまでは待つ。描画スレッドが引いている最中の表は書き換えない。
TEST_F(ThreadedRendererCallKindTest, BufferCreationWaitsForThePacketInFlight)
{
    auto& renderer = *m_bundle.renderer;
    std::binary_semaphore entered{0};
    std::binary_semaphore returned{0};
    bool waited = false;
    renderer.BeginCpuFrame(1);
    renderer.BeginFrame();
    EXPECT_TRUE(renderer.RecordResourceUpdate([&] {
        entered.release();
        // 待たない実装なら、すぐに作り終えて合図が来る。待つ実装でも、テストが止まらないように諦める。
        waited = !returned.try_acquire_for(std::chrono::milliseconds(300));
    }));
    renderer.EndFrame();
    entered.acquire();

    renderer.BeginCpuFrame(2);
    const auto constants = m_resources->Buffers().CreateConstant(256);
    returned.release();
    renderer.BeginFrame();
    renderer.EndFrame();
    renderer.WaitForCpuFrame();

    EXPECT_TRUE(waited);
    EXPECT_NE(m_resources->Get(constants), nullptr);
    m_resources->Release(constants);
}

/// @brief 表示結果は描画スレッドの EndFrame 後に更新され、問い合わせでは実デバイスに同期しない。
TEST_F(ThreadedRendererCallKindTest, PresentStatusReportsCompletedFramesWithoutExtraDeviceCalls)
{
    using renderer::PresentStatus;
    auto& facade = *m_bundle.renderer;
    EXPECT_EQ(renderer::KindOf(RendererCall::GetPresentStatus), RendererCallKind::LOCAL);
    EXPECT_EQ(facade.GetPresentStatus(), PresentStatus::NOT_PRESENTED);
    EXPECT_EQ(m_hits.Get(RendererCall::GetPresentStatus), 0);

    int frames = 0;
    for (const auto result : {PresentStatus::OCCLUDED, PresentStatus::PRESENTED,
                              PresentStatus::NOT_PRESENTED, PresentStatus::FAILED}) {
        m_rhi->nextPresentStatus = result;
        facade.BeginCpuFrame(++frames);
        facade.BeginFrame();
        facade.EndFrame();
        facade.WaitForCpuFrame();

        EXPECT_EQ(facade.GetPresentStatus(), result);
        EXPECT_EQ(facade.GetPresentStatus(), result);
        EXPECT_EQ(m_hits.Get(RendererCall::GetPresentStatus), frames);
    }
}

TEST_F(ThreadedRendererCallKindTest, SubmitPrecompilesEachDrawCombinationOnceBeforeRecording)
{
    auto& renderer = *m_bundle.renderer;
    renderer.BeginCpuFrame(1);
    renderer.BeginFrame();
    const int before = m_hits.Get(RendererCall::PrecompileDraw);

    renderer::DrawCall draw;
    draw.shader.id = 1;
    draw.shader.gen = 1;
    draw.pipelineState.id = 2;
    draw.pipelineState.gen = 1;

    // 先回りは積む時点 (生産側) で起き、同じ組み合わせは 2 回目から回さない。描画そのものは送信まで届かない。
    renderer.Submit(draw, *m_resources);
    renderer.Submit(draw, *m_resources);
    EXPECT_EQ(m_hits.Get(RendererCall::PrecompileDraw), before + 1);
    EXPECT_TRUE(m_rhi->lastPrecompileTarget == renderer::DrawTargetBinding{});

    // 描画先が変われば鍵も変わるので、もう一度先回りする。束縛した描画先を一緒に渡す。
    renderer::ResourceHandle<renderer::RenderTargetTag> target;
    target.id = 3;
    target.gen = 1;
    renderer.SetRenderTarget(target, *m_resources);
    renderer.Submit(draw, *m_resources);
    EXPECT_EQ(m_hits.Get(RendererCall::PrecompileDraw), before + 2);
    EXPECT_EQ(m_rhi->lastPrecompileTarget.target.id, 3u);
    EXPECT_EQ(m_rhi->lastPrecompileTarget.explicitColorCount, 0u);

    // MRT を束縛したら、色面の枚数も鍵に入る。
    std::array<renderer::RenderTargetColorAttachment, 2> colors{};
    colors[0].target = target;
    colors[1].target = target;
    colors[1].colorIndex = 1;
    ASSERT_TRUE(renderer.SetRenderTargetColors(colors, *m_resources));
    renderer.Submit(draw, *m_resources);
    EXPECT_EQ(m_hits.Get(RendererCall::PrecompileDraw), before + 3);
    EXPECT_EQ(m_rhi->lastPrecompileTarget.explicitColorCount, 2u);

    // トポロジーが違えば別の PSO。
    draw.topology = renderer::PrimitiveTopology::LINE_LIST;
    renderer.Submit(draw, *m_resources);
    EXPECT_EQ(m_hits.Get(RendererCall::PrecompileDraw), before + 4);

    renderer.EndFrame();
    renderer.WaitForCpuFrame();
}

/// @brief 種類の多いシーンでも、先回りは描画の組み合わせごとに 1 回だけ。次のフレームでは、もう回さない。
TEST_F(ThreadedRendererCallKindTest, ManyDrawCombinationsArePrecompiledOnceEach)
{
    constexpr uint32_t SHADERS = 40;
    constexpr uint32_t STATES = 5;
    auto& renderer = *m_bundle.renderer;
    const int before = m_hits.Get(RendererCall::PrecompileDraw);

    for (int frame = 1; frame <= 2; ++frame) {
        SCOPED_TRACE(frame);
        renderer.BeginCpuFrame(frame);
        renderer.BeginFrame();
        for (uint32_t index = 0; index < SHADERS * STATES; ++index) {
            renderer::DrawCall draw;
            draw.shader.id = index % SHADERS + 1;
            draw.shader.gen = 1;
            draw.pipelineState.id = index / SHADERS + 1;
            draw.pipelineState.gen = 1;
            renderer.Submit(draw, *m_resources);
        }
        renderer.EndFrame();
        renderer.WaitForCpuFrame();

        EXPECT_EQ(m_hits.Get(RendererCall::PrecompileDraw), before + static_cast<int>(SHADERS * STATES));
    }
}

/// @brief 番号だけが違う描画を、先回り済みの集合の入れ物へ散らす。1 か所に集まると、描画を積むたびに端から比べることになる。
TEST_F(ThreadedRendererCallKindTest, DrawsThatDifferOnlyInIdsSpreadOverTheRememberedSet)
{
    constexpr uint32_t SHADERS = 64;
    constexpr uint32_t STATES = 16;
    constexpr uint32_t TARGETS = 4;
    constexpr size_t BUCKETS = 1024;
    std::array<int, BUCKETS> used{};
    for (uint32_t index = 0; index < SHADERS * STATES * TARGETS; ++index) {
        renderer::PrecompiledDraw draw;
        draw.shader.id = index % SHADERS + 1;
        draw.shader.gen = 1;
        draw.state.id = index / SHADERS % STATES + 1;
        draw.state.gen = 1;
        draw.target.target.id = index / (SHADERS * STATES) + 1;
        draw.target.target.gen = 1;
        draw.resources = m_resources.get();
        // 入れ物の数は 2 のべき乗で、std::unordered_set はハッシュの下の桁で選ぶ。
        ++used[renderer::PrecompiledDrawHash{}(draw) % BUCKETS];
    }

    // 4,096 個を 1,024 の入れ物へ入れるので、平均は 4 個。
    EXPECT_LT(*std::max_element(used.begin(), used.end()), 24);
}

} // namespace
} // namespace fbzz::tests
