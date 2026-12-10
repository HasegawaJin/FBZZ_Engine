/// @file    ComponentArray.cpp
/// @brief   ComponentChunkStorage の実装と、Component の寿命識別値の発行。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Engine/Scene/Components/ComponentArray.hpp>

#include <atomic>
#include <cassert>
#include <cstdlib>

namespace fbzz::scene {

namespace {
/// コンポーネントの寿命識別値を発行するプロセス共通のカウンター。
/// どのスレッド (メインスレッド・ワーカー) の ComponentArray からも同時に Add / Remove されうるので、atomic にして、同じ値が 2 つのコンポーネントへ渡るのを防ぐ。
/// 用語: データ競合は、複数のスレッドが同期なしに同じメモリを触り、1 つ以上が書くこと。atomic の操作はこれにならない。
std::atomic<uint64_t> s_componentLifetime{0};
}

uint64_t AllocateComponentLifetime()
{
    // 新しい寿命識別値を発行する。呼ばれるスレッド: 任意 (コンポーネントを追加・削除するスレッドすべて)。
    // 共有するのは s_componentLifetime だけ。値は 1 から増えるだけで、0 は「未割り当て」を表すので使わない。
    // fetch_add は読みと加算を不可分に行うので、2 つのスレッドが同時に呼んでも別の値を受け取る。
    // memory_order_relaxed にしている理由: 必要なのは「値が重ならない」ことだけで、この値を使って他のデータの書き込みを先に見せる必要は無い (コンポーネント本体の受け渡しは、呼び出し側のスレッド同期が担う)。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    const uint64_t lifetime = s_componentLifetime.fetch_add(1, std::memory_order_relaxed) + 1;
    // 64 ビットなので現実には尽きないが、0 に戻ると「未割り当て」と区別がつかず、古い参照が生きていると誤認するので、念のため止める。
    assert(lifetime != 0 && "Component lifetime identity exhausted");
    if (lifetime == 0) {
        std::abort();
    }
    return lifetime;
}

ComponentChunkStorage::ComponentChunkStorage() = default;
ComponentChunkStorage::~ComponentChunkStorage() = default;
ComponentChunkStorage::ComponentChunkStorage(ComponentChunkStorage&& other) noexcept = default;
ComponentChunkStorage& ComponentChunkStorage::operator=(ComponentChunkStorage&& other) noexcept = default;
void ComponentChunkStorage::Add(void* memory, void (*deleter)(void*))
{
    // ブロックの所有を引き取って末尾へ追加する。呼ばれるスレッド: この ComponentChunkStorage を持つ ComponentArray を更新するスレッド。内部の配列は同期しないので、同じ配列への追加と読み取りを別のスレッドで同時にしない (システムのスケジューラーが、同じコンポーネントを触るシステムを並列にしない)。
    m_chunks.emplace_back(memory, deleter);
}
void ComponentChunkStorage::Clear()
{
    // 所有するブロックをすべて解放する。Add と同じく、同時に他のスレッドが触っていないときだけ呼ぶ。
    m_chunks.clear();
}
size_t ComponentChunkStorage::Count() const
{
    // 確保済みのブロック数。
    return m_chunks.size();
}
void* ComponentChunkStorage::Get(size_t index) const
{
    // index 番目のブロックの先頭を返す。ブロックは増えても動かない (配列は unique_ptr の並びで、ブロック自体は再配置されない) ので、返したポインターは Clear までは有効。並列に読むだけなら複数スレッドから呼べる。
    return m_chunks[index].get();
}
}
