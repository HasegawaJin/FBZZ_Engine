/// @file    RenderFacadeRegistry.cpp
/// @brief   IRenderer の窓口から ThreadedRenderer を引く登録簿の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RenderFacadeRegistry.hpp"
#include <Graphics/RHI/IRenderer.hpp>
#include <array>

namespace fbzz::renderer {
namespace {

/// @brief 登録簿の 1 行。
struct RendererRegistryEntry {
    const IRenderContext* facade = nullptr; ///< 呼び出し側が持つ IRenderer の記録の窓口。空きなら nullptr。
    ThreadedRenderer* owner = nullptr; ///< facade を実装する ThreadedRenderer。
};

/// @brief 登録簿の実体。ミューテックスが全エントリーを守る。
struct RendererRegistry {
    std::mutex mutex; ///< entries を守る。
    std::array<RendererRegistryEntry, 16> entries{}; ///< 登録は最大 16 件。
};

RendererRegistry& Registry()
{
    static RendererRegistry registry;
    return registry;
}

} // namespace

void RenderFacadeRegistry::Register(IRenderer& facade, ThreadedRenderer& owner)
{
    auto& registry = Registry();
    std::lock_guard lock(registry.mutex);
    for (auto& entry : registry.entries) {
        if (!entry.facade) {
            entry = {static_cast<const IRenderContext*>(&facade), &owner};
            return;
        }
    }
}

void RenderFacadeRegistry::Unregister(const IRenderer& facade)
{
    auto& registry = Registry();
    std::lock_guard lock(registry.mutex);
    for (auto& entry : registry.entries) {
        if (entry.facade == static_cast<const IRenderContext*>(&facade)) {
            entry = {};
            return;
        }
    }
}

ThreadedRenderer* RenderFacadeRegistry::Find(const IRenderContext& facade)
{
    auto& registry = Registry();
    std::lock_guard lock(registry.mutex);
    for (const auto& entry : registry.entries) {
        if (entry.facade == &facade) {
            return entry.owner;
        }
    }
    return nullptr;
}

RenderFacadeRegistry::TryLookup RenderFacadeRegistry::TryFind(const IRenderContext& facade)
{
    auto& registry = Registry();
    TryLookup result;
    result.lock = std::unique_lock(registry.mutex, std::try_to_lock);
    if (!result.lock.owns_lock()) {
        return result;
    }
    for (const auto& entry : registry.entries) {
        if (entry.facade == &facade) {
            result.owner = entry.owner;
            break;
        }
    }
    return result;
}

} // namespace fbzz::renderer
