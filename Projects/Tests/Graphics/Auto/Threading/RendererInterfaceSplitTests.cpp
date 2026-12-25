/// @file    RendererInterfaceSplitTests.cpp
/// @brief   ThreadedRendererCalls.hpp の表の所属列が、IRenderer を分けたインターフェースの宣言と一致することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include "../../../../Graphics/src/RHI/Commands/RenderCommandTransport.hpp"
#include "../../../../Graphics/src/RHI/Commands/ThreadedRenderer.hpp"
#include "../../../../Graphics/src/RHI/Commands/ThreadedRendererCalls.hpp"
#include <array>
#include <set>
#include <string>
#include <type_traits>

namespace fbzz::renderer {

/// @brief 表の各行について、所属の列が指すインターフェースがその名前のメソッドを宣言していることをコンパイル時に確かめる。
/// @note 資源生成の入口は資源の種類ごとの生成インターフェースの非公開メンバーなので、friend のこの型の中で名前を引く。
/// @note 宣言のないメソッドを所属に書く、またはメソッドを別のインターフェースへ移して表を直さないと、コンパイルが通らない。
struct RendererInterfaceProbe {
#define FBZZ_PROBE_RENDER_CONTEXT(name) static_assert(sizeof(&IRenderContext::name) != 0, #name " は IRenderContext の宣言ではない");
#define FBZZ_PROBE_RENDER_GRAPH_COMMANDS(name) static_assert(sizeof(&IRenderGraphCommands::name) != 0, #name " は IRenderGraphCommands の宣言ではない");
#define FBZZ_PROBE_PIPELINE_PRECOMPILER(name) static_assert(sizeof(&IPipelinePrecompiler::name) != 0, #name " は IPipelinePrecompiler の宣言ではない");
#define FBZZ_PROBE_RESOURCE_OPERATIONS(name) static_assert(sizeof(&IRenderResourceOperations::name) != 0, #name " は IRenderResourceOperations の宣言ではない");
#define FBZZ_PROBE_BUFFER_FACTORY(name) static_assert(sizeof(&IBufferFactory::name) != 0, #name " は IBufferFactory の宣言ではない");
#define FBZZ_PROBE_TEXTURE_FACTORY(name) static_assert(sizeof(&ITextureFactory::name) != 0, #name " は ITextureFactory の宣言ではない");
#define FBZZ_PROBE_RENDER_TARGET_FACTORY(name) static_assert(sizeof(&IRenderTargetFactory::name) != 0, #name " は IRenderTargetFactory の宣言ではない");
#define FBZZ_PROBE_SHADER_FACTORY(name) static_assert(sizeof(&IShaderFactory::name) != 0, #name " は IShaderFactory の宣言ではない");
#define FBZZ_PROBE_PIPELINE_STATE_FACTORY(name) static_assert(sizeof(&IPipelineStateFactory::name) != 0, #name " は IPipelineStateFactory の宣言ではない");
#define FBZZ_PROBE_GPU_PROFILER(name) static_assert(sizeof(&IGpuProfiler::name) != 0, #name " は IGpuProfiler の宣言ではない");
#define FBZZ_PROBE_FRAME_CONTROL(name) static_assert(sizeof(&IRenderFrameControl::name) != 0, #name " は IRenderFrameControl の宣言ではない");
#define FBZZ_PROBE_RENDERER_INFO(name) static_assert(sizeof(&IRendererInfo::name) != 0, #name " は IRendererInfo の宣言ではない");
#define FBZZ_PROBE_RAY_TRACING_DEVICE(name) static_assert(sizeof(&IRayTracingDevice::name) != 0, #name " は IRayTracingDevice の宣言ではない");
#define FBZZ_PROBE_THREADED_ONLY(name) static_assert(sizeof(&ThreadedRenderer::name) != 0, #name " は ThreadedRenderer の入口ではない");
#define FBZZ_PROBE_TRANSPORT_ONLY(name) static_assert(sizeof(&RenderCommandTransport::name) != 0, #name " は RenderCommandTransport の入口ではない");
#define FBZZ_PROBE_ROW(name, kind, owner) FBZZ_PROBE_##owner(name)
    /// @brief 全行の宣言を確かめる。呼ぶ必要はなく、コンパイルが通ることが検証。
    static void VerifyEveryRow()
    {
        FBZZ_THREADED_RENDERER_CALLS(FBZZ_PROBE_ROW)
    }
#undef FBZZ_PROBE_ROW
#undef FBZZ_PROBE_TRANSPORT_ONLY
#undef FBZZ_PROBE_THREADED_ONLY
#undef FBZZ_PROBE_RAY_TRACING_DEVICE
#undef FBZZ_PROBE_RENDERER_INFO
#undef FBZZ_PROBE_FRAME_CONTROL
#undef FBZZ_PROBE_GPU_PROFILER
#undef FBZZ_PROBE_PIPELINE_STATE_FACTORY
#undef FBZZ_PROBE_SHADER_FACTORY
#undef FBZZ_PROBE_RENDER_TARGET_FACTORY
#undef FBZZ_PROBE_TEXTURE_FACTORY
#undef FBZZ_PROBE_BUFFER_FACTORY
#undef FBZZ_PROBE_RESOURCE_OPERATIONS
#undef FBZZ_PROBE_PIPELINE_PRECOMPILER
#undef FBZZ_PROBE_RENDER_GRAPH_COMMANDS
#undef FBZZ_PROBE_RENDER_CONTEXT
};

} // namespace fbzz::renderer

namespace fbzz::tests {
namespace {

using renderer::RendererCall;
using renderer::RendererInterface;

static_assert(std::is_base_of_v<renderer::IRenderContext, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRenderGraphCommands, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IPipelinePrecompiler, renderer::IRenderer>);
/// @note 描画パスが使う窓口 (IRenderContext) は、グラフの仕組みだけが呼ぶ入口と、PSO の先回りの入口を持たない。
static_assert(!std::is_base_of_v<renderer::IRenderGraphCommands, renderer::IRenderContext>);
static_assert(!std::is_base_of_v<renderer::IPipelinePrecompiler, renderer::IRenderContext>);
static_assert(std::is_base_of_v<renderer::IRenderResourceOperations, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IBufferFactory, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::ITextureFactory, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRenderTargetFactory, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IShaderFactory, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IPipelineStateFactory, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IGpuProfiler, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRenderFrameControl, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRendererInfo, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRayTracingDevice, renderer::IRenderer>);
static_assert(std::is_abstract_v<renderer::IRenderContext>);
static_assert(std::is_abstract_v<renderer::IRenderFrameControl>);
static_assert(std::is_abstract_v<renderer::IRendererInfo>);

/// @brief 資源の生成・読み戻し・資源更新の直列化を受け持つインターフェース (種類ごとの生成と IRenderResourceOperations) か。
bool IsResourceInterface(RendererInterface owner)
{
    return owner == RendererInterface::RESOURCE_OPERATIONS || owner == RendererInterface::BUFFER_FACTORY
        || owner == RendererInterface::TEXTURE_FACTORY || owner == RendererInterface::RENDER_TARGET_FACTORY
        || owner == RendererInterface::SHADER_FACTORY || owner == RendererInterface::PIPELINE_STATE_FACTORY;
}

class RendererInterfaceSplitTest : public testkit::Fixture {};

/// @brief 資源の種類ごとの生成を含む各インターフェース・IRayTracingDevice・ThreadedRenderer だけの入口・RenderCommandTransport だけの入口のそれぞれに、表の行が 1 つ以上ある。
TEST_F(RendererInterfaceSplitTest, EveryInterfaceOwnsAtLeastOneRow)
{
    // 所属の数は列挙の最後 (TRANSPORT_ONLY) から求める。数を手で書くと、インターフェースを足したときに配列の外へ書き込む。
    std::array<size_t, static_cast<size_t>(RendererInterface::TRANSPORT_ONLY) + 1> counts{};
    for (const auto& info : renderer::RENDERER_CALLS) {
        ++counts[static_cast<size_t>(info.owner)];
    }
    for (size_t owner = 0; owner < counts.size(); ++owner) {
        EXPECT_GT(counts[owner], 0u) << "所属 " << owner << " の行がない";
    }
}

/// @brief 代表的な呼び出しの所属が、用途の説明どおりである。
TEST_F(RendererInterfaceSplitTest, RepresentativeCallsBelongToTheirPurpose)
{
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::Submit)), static_cast<int>(RendererInterface::RENDER_CONTEXT));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::SubmitGraphBarriers)), static_cast<int>(RendererInterface::RENDER_GRAPH_COMMANDS));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::RenderDebugPreview)), static_cast<int>(RendererInterface::RENDER_GRAPH_COMMANDS));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::PrecompileDraw)), static_cast<int>(RendererInterface::PIPELINE_PRECOMPILER));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::GetLatePipelineBuildCount)), static_cast<int>(RendererInterface::PIPELINE_PRECOMPILER));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::CreateNativeTexture)), static_cast<int>(RendererInterface::TEXTURE_FACTORY));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::GpuProfBeginView)), static_cast<int>(RendererInterface::GPU_PROFILER));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::EndFrame)), static_cast<int>(RendererInterface::FRAME_CONTROL));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::GetCapabilities)), static_cast<int>(RendererInterface::RENDERER_INFO));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::BuildAccelerationStructure)), static_cast<int>(RendererInterface::RAY_TRACING_DEVICE));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::CreateNativeAccelerationStructure)), static_cast<int>(RendererInterface::RAY_TRACING_DEVICE));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::CullDraw)), static_cast<int>(RendererInterface::THREADED_ONLY));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::TrySubmitPendingCommands)), static_cast<int>(RendererInterface::TRANSPORT_ONLY));
}

/// @brief 資源生成・読み戻しの行は同期で、描画スレッドの完了を待って結果を返す。例外は、下に挙げた名前だけ。
/// @note コマンドリストを使わない生成は、空くのを待って呼んだスレッドで作る。デバイスやファイルだけを使う準備は、何も待たない。
TEST_F(RendererInterfaceSplitTest, ResourceFactoryRowsAreSynchronousExceptResourceUpdateRecording)
{
    using renderer::RendererCallKind;
    const std::set<std::string> whileIdle{"CreateNativeVertexBuffer", "CreateNativeGpuWritableVertexBuffer", "CreateNativeIndexBuffer",
        "CreateNativeConstantBuffer", "CreateNativeStructuredBuffer", "CreateNativeDynamicTexture"};
    const std::set<std::string> local{"LoadCompiledShader", "CanStageTextures", "StageNativeTexture",
        "QueryNativeRenderTargetAllocation", "QueryNativeComputeTextureAllocation"};
    const auto expectedKind = [&](const std::string& name) {
        if (whileIdle.contains(name)) {
            return RendererCallKind::WHILE_IDLE;
        }
        if (local.contains(name)) {
            return RendererCallKind::LOCAL;
        }
        return name == "RecordResourceUpdate" ? RendererCallKind::RECORD : RendererCallKind::SYNC;
    };
    for (const auto& info : renderer::RENDERER_CALLS) {
        if (IsResourceInterface(info.owner)) {
            EXPECT_EQ(static_cast<int>(info.kind), static_cast<int>(expectedKind(info.name))) << info.name;
        }
    }
}

} // namespace
} // namespace fbzz::tests
