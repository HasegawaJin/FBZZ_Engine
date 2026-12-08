/// @file    EngineRenderPassContextNarrowingTests.cpp
/// @brief   Engine の scene::RenderPassContext が IRenderer 全体を保持せず、狭い窓口だけを持つことをコンパイル時に固定する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
///
/// @note Graphics 側の RenderPassContextNarrowingTests は基底 (renderer::RenderPassContext) を検査する。ここは Engine の派生型を検査する。
/// @note フレーム制御・GPU 計測・準備済みスキニングの backend 照合が要る組み立て側は、IRenderer& を引数で別に受け取る。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/IRendererInfo.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <type_traits>

namespace {

namespace tk = fbzz::testkit;
namespace sc = fbzz::scene;
namespace r = fbzz::renderer;

/// @brief メンバー device を持つ型だけ true。
template <typename T>
concept HasDeviceMember = requires(T& value) { value.device; };
/// @brief メンバー renderer を持つ型だけ true。
template <typename T>
concept HasRendererMember = requires(T& value) { value.renderer; };
/// @brief メンバーを IRenderer& へ変換して取り出せる型だけ true (名前に依らない検査)。
template <typename T>
concept CanBindWholeRenderer = requires(T& value) { { value.commands } -> std::convertible_to<r::IRenderer&>; };

static_assert(!HasDeviceMember<sc::RenderPassContext>, "scene::RenderPassContext must not hold the whole IRenderer");
static_assert(!HasRendererMember<sc::RenderPassContext>, "scene::RenderPassContext must not hold the whole IRenderer");
static_assert(!CanBindWholeRenderer<sc::RenderPassContext>, "commands is the narrow IRenderContext");
static_assert(std::is_same_v<decltype(sc::RenderPassContext::commands), r::IRenderContext&>);
static_assert(std::is_same_v<decltype(sc::RenderPassContext::info), const r::IRendererInfo&>);

TEST(EngineRenderPassContextNarrowing, NarrowHandlesPointAtTheConstructedDevice) {
    tk::ResourceTrackingRenderer device;
    r::ResourceManager resources(device);
    sc::Scene scene;
    r::Camera camera;
    r::RenderSettings settings;
    r::RenderPassHandles handles;
    sc::RenderPassContext context(scene, device, resources, camera, settings, {}, ~0u, handles);
    EXPECT_EQ(static_cast<const void*>(&context.commands), static_cast<const void*>(static_cast<r::IRenderContext*>(&device)));
    EXPECT_EQ(static_cast<const void*>(&context.info), static_cast<const void*>(static_cast<const r::IRendererInfo*>(&device)));
}

}
