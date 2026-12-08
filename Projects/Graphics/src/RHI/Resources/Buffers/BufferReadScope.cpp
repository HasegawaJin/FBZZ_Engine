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
thread_local BufferStateReadScope* s_bufferReadScope = nullptr;
}

BufferStateReadScope::BufferStateReadScope(ResourceManager& resources, IRenderContext& expectedFacade) noexcept
    : m_resources(resources), m_facade(expectedFacade), m_previous(std::exchange(s_bufferReadScope, this)) {}

BufferStateReadScope::~BufferStateReadScope()
{
    s_bufferReadScope = m_previous;
}

bool BufferStateReadScope::TryReadStable(std::span<const ResourceHandle<BufferTag>> handles,
    std::span<BufferResourceState> out)
{
    assert(handles.size() == out.size());
    if (handles.size() != out.size() || m_previous || s_bufferReadScope != this
        || m_resources.Lifetime().IsRendererDetached() || !m_resources.UsesRenderer(m_facade)) {
        return false;
    }
    struct ReadRequest {
        ResourceManager& resources; ///< 実値を所有する資源管理者。
        std::span<const ResourceHandle<BufferTag>> handles; ///< 読む頂点バッファー。
        std::span<BufferResourceState> out; ///< 読み取った実値の格納先。
    } request{m_resources, handles, out};
    return TryWithStableBufferStates(m_facade, [](void* context) {
        const auto& read = *static_cast<const ReadRequest*>(context);
        read.resources.Buffers().ReadNativeStates(read.handles, read.out);
    }, &request);
}

bool BufferStateReadScope::HasCurrentReadBoundary() const
{
    if (!m_armed || m_previous || s_bufferReadScope != this) {
        return false;
    }
    if (m_resources.Lifetime().IsRendererDetached() || !m_resources.UsesRenderer(m_facade)) {
        return false;
    }
    if (!m_epoch.IsCurrent(m_resources)
        || m_resources.Lifetime().FrameStamp() != m_frame) {
        return false;
    }

    uint64_t submission = 0;
    uint64_t revision = 0;
    return TryObserveIdleReadBoundary(m_facade, submission, revision)
        && submission == m_submission && revision == m_revision;
}

bool BufferStateReadScope::Read(std::span<const ResourceHandle<BufferTag>> handles, std::span<BufferResourceState> out)
{
    assert(handles.size() == out.size());
    if (handles.size() != out.size()) {
        return false;
    }

    // 読み取り中にキューが更新された場合は観測を破棄し、同期した結果で出力を上書きする。
    const auto readWithoutReuse = [&] {
        m_armed = false;
        m_resources.Buffers().GetStates(handles, out);
        return false;
    };

    // 既存の境界を再利用するときも、前後で同じ境界が見えていることを確認する。
    if (HasCurrentReadBoundary()) {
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
    m_resources.Buffers().ReadStates(handles, out, this);
    if (!m_armed || HasCurrentReadBoundary()) {
        return m_armed;
    }
    return readWithoutReuse();
}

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
