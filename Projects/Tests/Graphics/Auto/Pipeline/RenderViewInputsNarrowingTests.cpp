/// @file    RenderViewInputsNarrowingTests.cpp
/// @brief   RenderViewInputs が IRenderer 全体を公開せず、狭い窓口だけを持つことをコンパイル時に固定する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
///
/// @note パスが IRenderer を直接触れる状態へ戻すと、この翻訳単位がコンパイルできなくなる。
/// @note 実行時の検査は、4 つの窓口が構築に渡した 1 つのデバイスを指すことだけを見る。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/IRenderResourceOperations.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/IRendererInfo.hpp>
#include <Graphics/RHI/IRayTracingDevice.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <type_traits>

namespace {

namespace r = fbzz::renderer;
namespace tk = fbzz::testkit;

/// @brief メンバー renderer を持つ型だけ true。
template <typename T>
concept HasRendererMember = requires(T& value) { value.renderer; };
/// @brief メンバー device を持つ型だけ true。
template <typename T>
concept HasDeviceMember = requires(T& value) { value.device; };
/// @brief フレーム制御 (BeginFrame) を呼べる型だけ true。
template <typename T>
concept CanControlFrame = requires(T& value) { value.BeginFrame(); };
/// @brief GPU 計測のビュー設定 (GpuProfRecordView) を呼べる型だけ true。
template <typename T>
concept CanRecordProfilerView = requires(T& value) { value.GpuProfEndRecordedView(); };

static_assert(!HasRendererMember<r::RenderViewInputs>, "RenderViewInputs must not expose the whole IRenderer");
static_assert(!HasRendererMember<r::RenderPassBinding>, "RenderPassBinding must not expose the whole IRenderer");
static_assert(!HasDeviceMember<r::RenderPassBinding>, "the Graphics pass context holds no device reference");
static_assert(std::is_same_v<decltype(r::RenderPassBinding::commands), r::IRenderContext&>);
static_assert(std::is_same_v<decltype(r::RenderPassBinding::info), const r::IRendererInfo&>);
static_assert(std::is_same_v<decltype(r::RenderPassBinding::resourceOps), r::IRenderResourceOperations&>);
static_assert(std::is_same_v<decltype(r::RenderPassBinding::rayTracing), r::IRayTracingDevice&>);
static_assert(!std::is_convertible_v<r::IRenderContext&, r::IRenderer&>);
static_assert(!CanControlFrame<r::IRenderContext>, "frame control stays in the composition layer");
static_assert(!CanRecordProfilerView<r::IRenderContext>, "profiler view setup stays in the composition layer");

TEST(RenderViewInputsNarrowing, NarrowHandlesPointAtTheConstructedDevice) {
    tk::ResourceTrackingRenderer device;
    r::ResourceManager resources(device);
    r::Camera camera;
    r::RenderSettings settings;
    r::RenderPassHandles handles;
    r::RenderViewInputs context{{}, {device, resources, camera, settings, {}, ~0u, handles}};
    EXPECT_EQ(static_cast<const void*>(&context.commands), static_cast<const void*>(static_cast<r::IRenderContext*>(&device)));
    EXPECT_EQ(static_cast<const void*>(&context.info), static_cast<const void*>(static_cast<const r::IRendererInfo*>(&device)));
    EXPECT_EQ(static_cast<const void*>(&context.resourceOps),
              static_cast<const void*>(static_cast<r::IRenderResourceOperations*>(&device)));
    EXPECT_EQ(static_cast<const void*>(&context.rayTracing),
              static_cast<const void*>(static_cast<r::IRayTracingDevice*>(&device)));
}

}
