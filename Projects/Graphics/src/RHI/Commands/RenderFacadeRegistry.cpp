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

/// 登録簿の唯一のインスタンスを返す。初めて呼ばれたときに作られる (関数内 static)。
/// 関数内 static の初期化は C++11 以降スレッド安全で、複製を持たない (全スレッドが同じ 1 つを見る) ので、thread_local の複製が古いまま残る問題は起きない。
/// 全エントリーの読み書きは mutex の下で行う (Find は鍵の下で owner を読み、鍵を手放してから返す)。
/// 初回の呼び出しは ThreadedRenderer のコンストラクター内の Register なので、登録簿は ThreadedRenderer より後に破棄される (Unregister が破棄後の登録簿を触らない)。
/// Find が返した owner は、呼び出し側が ThreadedRenderer の破棄と同じ生産側スレッドで使う前提。別スレッドが使う入口は鍵を保持する TryFind を使う。
RendererRegistry& Registry()
{
    static RendererRegistry registry;
    return registry;
}

} // namespace

// 描画の窓口 (facade: 呼び出し側が使う IRenderer) と、その実体を担当する ThreadedRenderer の組を登録する。
// 窓口から担当の ThreadedRenderer を後で逆引きできるようにするための表で、複数スレッドから触られるので mutex で守る。
// 空きが無い (16 件を超える) 場合は何も登録しない。
void RenderFacadeRegistry::Register(IRenderer& facade, ThreadedRenderer& owner)
{
    auto& registry = Registry();
    std::lock_guard lock(registry.mutex);
    // 先頭から空き (facade が nullptr の行) を探して書き込む。
    for (auto& entry : registry.entries) {
        if (!entry.facade) {
            entry = {static_cast<const IRenderContext*>(&facade), &owner};
            return;
        }
    }
}

// 窓口の登録を外す。窓口が壊れる前に呼び、古いポインターが表に残らないようにする。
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

// 窓口から、担当の ThreadedRenderer を探す。ロックが取れるまで待つ。見つからなければ nullptr。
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

// Find の待たない版。ロックが取れなければ待たずに「取れなかった」結果を返す。
// 取れたときはロックを結果に持たせたまま返すので、呼び出し側が使い終わるまで登録が消されない。
// 他スレッドが登録を更新中でも、こちらが固まらないようにするために使う。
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
