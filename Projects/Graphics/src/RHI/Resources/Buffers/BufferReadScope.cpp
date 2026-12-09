/// @file    BufferReadScope.cpp
/// @brief   BufferStateReadScope の実装。読み取り境界の再利用と、ResourceManager の実値読み取りへの切り替え。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Resources/Buffers/BufferReadScope.hpp>
#include "BufferStateReadScope.hpp"
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <algorithm>
#include <cassert>
#include <utility>

namespace fbzz::renderer {

namespace buffer_state_detail {
namespace {
// 今このスレッドで有効な読み取りスコープ。入れ子のスコープを作らせないために、現在のものを覚えておく。
// thread_local なのでスレッドごとに別の値を持ち、他のスレッドと干渉しない。
thread_local BufferStateReadScope* s_bufferReadScope = nullptr;
}

// バッファーの状態 (GPU 側の実体) を読む区間を開始する。自分をこのスレッドの現在のスコープとして登録し、直前のものは m_previous に退避する。
BufferStateReadScope::BufferStateReadScope(ResourceManager& resources, IRenderContext& expectedFacade) noexcept
    : m_resources(resources), m_facade(expectedFacade), m_previous(std::exchange(s_bufferReadScope, this)) {}

// 区間を終える。退避しておいた直前のスコープを現在のスコープへ戻す。
BufferStateReadScope::~BufferStateReadScope()
{
    s_bufferReadScope = m_previous;
}

// 描画器が「いまは変化しない」状態のうちに、複数バッファーの実体状態を読む。読めたら true。
// 描画スレッドが動いている最中は GPU 側のリソースが入れ替わりうるため、安定した瞬間にまとめて読む必要がある。
// 入れ子のスコープ・描画器の切り離し済み・別の描画器との組み合わせのときは、安全に読めないので false を返す。
bool BufferStateReadScope::TryReadStable(std::span<const ResourceHandle<BufferTag>> handles,
    std::span<BufferResourceState> out)
{
    // 入力のハンドル数と出力の領域数が違うのは呼び出し側のバグ。デバッグ時は止め、リリースでは false で返す。
    assert(handles.size() == out.size());
    if (handles.size() != out.size() || m_previous || s_bufferReadScope != this
        || m_resources.Lifetime().IsRendererDetached() || !m_resources.UsesRenderer(m_facade)) {
        return false;
    }
    // 読み取りの処理本体へ渡す情報の束。コールバックには void* しか渡せないので、構造体にまとめて受け渡す。
    struct ReadRequest {
        ResourceManager& resources; ///< 実値を所有する資源管理者。
        std::span<const ResourceHandle<BufferTag>> handles; ///< 読む頂点バッファー。
        std::span<BufferResourceState> out; ///< 読み取った実値の格納先。
    } request{m_resources, handles, out};
    // 安定した状態の間にだけ、渡した関数を実行する。関数の中で実際のバッファー状態を読み出す。
    return TryWithStableBufferStates(m_facade, [](void* context) {
        const auto& read = *static_cast<const ReadRequest*>(context);
        read.resources.Buffers().ReadNativeStates(read.handles, read.out);
    }, &request);
}

// 以前に記録した「読み取りの境界」が、今も有効かを確かめる。
// 境界とは、描画器が待機状態で、提出済みの命令数と更新番号が分かっている瞬間のこと。
// それが変わっていなければ、前回読んだ結果をそのまま使い回せる。
bool BufferStateReadScope::HasCurrentReadBoundary() const
{
    // 境界を取っていない、入れ子になっている、現在のスコープが自分でない場合は無効。
    if (!m_armed || m_previous || s_bufferReadScope != this) {
        return false;
    }
    // 描画器が切り離されている、または別の描画器に付け替わっているときも無効。
    if (m_resources.Lifetime().IsRendererDetached() || !m_resources.UsesRenderer(m_facade)) {
        return false;
    }
    // リソース管理の世代 (作り直しの回数) やフレームが変わっていれば、記録した境界は古いので無効。
    if (!m_epoch.IsCurrent(m_resources)
        || m_resources.Lifetime().FrameStamp() != m_frame) {
        return false;
    }

    // 最後に、描画器が今も待機状態で、提出数・更新番号が記録した値と同じかを確かめる。
    uint64_t submission = 0;
    uint64_t revision = 0;
    return TryObserveIdleReadBoundary(m_facade, submission, revision)
        && submission == m_submission && revision == m_revision;
}

// ハンドルの並びに対応するバッファー状態を out へ読み出す。前回の境界が有効なら、軽い読み取りで済ませる。
// 戻り値は「次回も境界を再利用できる状態になったか」。false でも out には正しい値が入る。
bool BufferStateReadScope::Read(std::span<const ResourceHandle<BufferTag>> handles, std::span<BufferResourceState> out)
{
    assert(handles.size() == out.size());
    if (handles.size() != out.size()) {
        return false;
    }

    // 読み取り中にキューが更新された場合は観測を破棄し、同期した結果で出力を上書きする。
    // 以後は境界を再利用しない (m_armed を下ろす) ので、次回は通常の同期読み取りから始まる。
    const auto readWithoutReuse = [&] {
        m_armed = false;
        m_resources.Buffers().GetStates(handles, out);
        return false;
    };

    // 既存の境界を再利用するときも、前後で同じ境界が見えていることを確認する。
    // 既存の境界を再利用できる場合。読む前後で同じ境界が見えていれば、その間に状態が変わっていないと言える。
    if (HasCurrentReadBoundary()) {
        // 計測用の目印。CPU 時間の内訳で、この読み取りを区別できるようにする。
        const cpu_trace::SourceScope source(cpu_trace::Source::BUFFER_GET, "BufferStore::ReadCurrentStates", true);
        if (std::any_of(handles.begin(), handles.end(), [](const auto handle) { return handle.IsValid(); })) {
            cpu_trace::Count(cpu_trace::Counter::BUFFER_PRODUCER);
        }
        m_resources.Buffers().ReadNativeStates(handles, out);
        if (HasCurrentReadBoundary()) {
            return true;
        }
        return readWithoutReuse();
    }

    // 通常の同期読み取りで境界を取得できたときだけ、次回の再利用を許可する。
    m_armed = false;
    // 通常の同期読み取り。この中で境界が取得できれば m_armed が立つ。
    m_resources.Buffers().ReadStates(handles, out, this);
    if (!m_armed || HasCurrentReadBoundary()) {
        return m_armed;
    }
    return readWithoutReuse();
}

// 1 つのバッファーを取得する。境界が有効なら軽い取得、そうでなければ通常の取得に切り替える。
IBuffer* BufferStateReadScope::Get(ResourceHandle<BufferTag> handle)
{
    if (HasCurrentReadBoundary()) {
        const cpu_trace::SourceScope source(cpu_trace::Source::BUFFER_GET, "BufferStore::GetAtCurrentReadBoundary", true);
        if (!handle.IsValid()) {
            cpu_trace::Count(cpu_trace::Counter::BUFFER_INVALID);
            return nullptr;
        }
        cpu_trace::Count(cpu_trace::Counter::BUFFER_PRODUCER);
        return m_resources.Buffers().GetAtReadBoundary(handle);
    }
    m_armed = false;
    return m_resources.Get(handle);
}

// 今の描画器の状態を「読み取りの境界」として記録する。以降の Read / Get が、この境界が有効な間は軽い経路を使える。
// 入れ子でない・描画器が切り離されていない・待機状態を観測できた、の条件がすべて揃ったときだけ記録する。
void BufferStateReadScope::CaptureReadBoundary()
{
    if (!m_previous && s_bufferReadScope == this && !m_resources.Lifetime().IsRendererDetached()
        && m_resources.UsesRenderer(m_facade)
        && TryObserveIdleReadBoundary(m_facade, m_submission, m_revision)) {
        m_epoch = m_resources.Lifetime().CurrentEpoch();
        m_frame = m_resources.Lifetime().FrameStamp();
        m_armed = true;
    }
}
} // namespace buffer_state_detail

} // namespace fbzz::renderer
