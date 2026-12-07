/// @file    RendererInterfaceSplitTests.cpp
/// @brief   ThreadedRendererCalls.hpp の表の所属列が、IRenderer を分けた 5 つのインターフェースの宣言と一致することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include "../../../../Graphics/src/Renderer/Commands/RenderCommandTransport.hpp"
#include "../../../../Graphics/src/Renderer/Commands/ThreadedRenderer.hpp"
#include "../../../../Graphics/src/Renderer/Commands/ThreadedRendererCalls.hpp"
#include <array>
#include <string>
#include <type_traits>

namespace fbzz::renderer {

/// @brief 表の各行について、所属の列が指すインターフェースがその名前のメソッドを宣言していることをコンパイル時に確かめる。
/// @note 資源生成の入口は IRenderResourceFactory の非公開メンバーなので、friend のこの型の中で名前を引く。
/// @note 宣言のないメソッドを所属に書く、またはメソッドを別のインターフェースへ移して表を直さないと、コンパイルが通らない。
struct RendererInterfaceProbe {
#define FBZZ_PROBE_RENDER_CONTEXT(name) static_assert(sizeof(&IRenderContext::name) != 0, #name " は IRenderContext の宣言ではない");
#define FBZZ_PROBE_RESOURCE_FACTORY(name) static_assert(sizeof(&IRenderResourceFactory::name) != 0, #name " は IRenderResourceFactory の宣言ではない");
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
#undef FBZZ_PROBE_RESOURCE_FACTORY
#undef FBZZ_PROBE_RENDER_CONTEXT
};

} // namespace fbzz::renderer

namespace fbzz::tests {
namespace {

using renderer::RendererCall;
using renderer::RendererInterface;

static_assert(std::is_base_of_v<renderer::IRenderContext, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRenderResourceFactory, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IGpuProfiler, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRenderFrameControl, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRendererInfo, renderer::IRenderer>);
static_assert(std::is_base_of_v<renderer::IRayTracingDevice, renderer::IRenderer>);
static_assert(std::is_abstract_v<renderer::IRenderContext>);
static_assert(std::is_abstract_v<renderer::IRenderFrameControl>);
static_assert(std::is_abstract_v<renderer::IRendererInfo>);

class RendererInterfaceSplitTest : public testkit::Fixture {};

/// @brief 5 つのインターフェース・IRayTracingDevice・ThreadedRenderer だけの入口・RenderCommandTransport だけの入口のそれぞれに、表の行が 1 つ以上ある。
TEST_F(RendererInterfaceSplitTest, EveryInterfaceOwnsAtLeastOneRow)
{
    std::array<size_t, 8> counts{};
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
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::CreateNativeTexture)), static_cast<int>(RendererInterface::RESOURCE_FACTORY));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::GpuProfBeginView)), static_cast<int>(RendererInterface::GPU_PROFILER));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::EndFrame)), static_cast<int>(RendererInterface::FRAME_CONTROL));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::GetCapabilities)), static_cast<int>(RendererInterface::RENDERER_INFO));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::BuildAccelerationStructure)), static_cast<int>(RendererInterface::RAY_TRACING_DEVICE));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::CreateNativeAccelerationStructure)), static_cast<int>(RendererInterface::RAY_TRACING_DEVICE));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::CullDraw)), static_cast<int>(RendererInterface::THREADED_ONLY));
    EXPECT_EQ(static_cast<int>(renderer::InterfaceOf(RendererCall::TrySubmitPendingCommands)), static_cast<int>(RendererInterface::TRANSPORT_ONLY));
}

/// @brief 資源生成・読み戻しの全行は同期で、描画スレッドの完了を待って結果を返す。
TEST_F(RendererInterfaceSplitTest, ResourceFactoryRowsAreSynchronousExceptResourceUpdateRecording)
{
    for (const auto& info : renderer::RENDERER_CALLS) {
        if (info.owner != RendererInterface::RESOURCE_FACTORY) {
            continue;
        }
        if (info.kind == renderer::RendererCallKind::RECORD) {
            EXPECT_EQ(std::string(info.name), "RecordResourceUpdate") << info.name << " は同期のはず";
            continue;
        }
        EXPECT_EQ(static_cast<int>(info.kind), static_cast<int>(renderer::RendererCallKind::SYNC)) << info.name;
    }
}

} // namespace
} // namespace fbzz::tests
