/// @file    ThreadedRendererHooks.cpp
/// @brief   IRenderer から ThreadedRenderer を引き、他モジュールの記録・同期・早期送信のフックを描画スレッド付きの窓口へ渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ThreadedRendererHooks.hpp"
#include "../Materials/MaterialTransferPayload.hpp"
#include "../Resources/Buffers/BufferStateReadScope.hpp"
#include "GpuCullDrawQueue.hpp"
#include "NativeCommandExecution.hpp"
#include "QueuedComputeComposite.hpp"
#include "RenderCommandTransport.hpp"
#include "RenderFacadeRegistry.hpp"
#include "RenderThreadBoundary.hpp"
#include "ThreadedRenderer.hpp"
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/RHI/Geometry/SkinningReadAhead.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <algorithm>
#include <array>
#include <functional>
#include <utility>

namespace fbzz::renderer {
namespace {

/// @note この分類は Graphics DLL の内部専用。一度消費した印では、再入した処理を分類できない。
/// 「いま実行中の転送が、CPU 側の影コピーを伴うか / バッファーの状態を保つか」を、スレッドごとに覚える目印。
/// どの描画器向けの転送かを、ポインターで区別する。thread_local なので他のスレッドに影響しない。
///
/// thread_local のままでよい理由 (別スレッドから無効化しても複製が古いまま残る問題が起きない):
/// ・資源の複製ではなく、スコープ (CpuShadowTransferScope など) の間だけ立つ目印で、立てるのも戻すのも同じスレッドの RAII だけ。
/// ・デストラクターが入る前の値へ戻すので、描画器が先に壊れても目印はスコープの外へ残らない。
/// ・番地の比較にしか使わず、指す先を読み書きしない。
thread_local IRenderer* s_cpuShadowTransfer = nullptr;
thread_local IRenderer* s_bufferStatePreservingTransfer = nullptr;
/// 早期送信や状態観測の最中かを示す旗。処理の途中で同じ入口へ再入して、鍵を二重に取ろうとするのを防ぐ。
/// 再入はスレッド単位の現象 (同じスレッドが鍵を持ったまま戻ってくる) なので thread_local が正しい。ResourceSubmitScope が入れ子を元の値へ戻す。
/// 別スレッドの旗とは独立で、共有するデータは無い (データ競合しない)。
thread_local bool s_resourceSubmitActive = false;

// 早期送信の結果の種類ごとの計測ラベル。ResourceSubmitOutcome の値をそのまま添字に使うので、並びを変えてはいけない。
constexpr std::array<const char*, 8> RESOURCE_SUBMIT_LABELS{
    "AsyncResourceSubmit::Unknown", "AsyncResourceSubmit::Success", "AsyncResourceSubmit::Mixed",
    "AsyncResourceSubmit::Reentry", "AsyncResourceSubmit::NoQueued", "AsyncResourceSubmit::Worker",
    "AsyncResourceSubmit::SerialExhausted", "AsyncResourceSubmit::Busy"};

/// @brief 早期送信・観測の再入を防ぐ旗を、スコープの間だけ立てる。入れ子では元の値へ戻す。
class ResourceSubmitScope final {
public:
    explicit ResourceSubmitScope(bool& active) : m_active(active), m_previous(std::exchange(active, true)) {}
    ~ResourceSubmitScope() { m_active = m_previous; }

private:
    bool& m_active; ///< 旗の実体。
    bool m_previous; ///< 入る前の値。
};

} // namespace

// 「CPU の影コピー転送が予告されていたか」を調べて、予告を消す (1 回限り)。この描画器向けの予告だったときだけ true。
bool threaded_renderer_hooks::ConsumeCpuShadowTransfer(const IRenderer& renderer)
{
    return std::exchange(s_cpuShadowTransfer, nullptr) == &renderer;
}

// 「バッファーの状態を保つ転送が予告されていたか」を調べて、予告を消す (1 回限り)。
bool threaded_renderer_hooks::ConsumeBufferStatePreservingTransfer(const IRenderer& renderer)
{
    return std::exchange(s_bufferStatePreservingTransfer, nullptr) == &renderer;
}

// GPU カリング付きの描画を提出する。描画スレッドへ渡す構成なら窓口経由で記録し、そうでなければその場で直接実行する。
void gpu_cull_detail::SubmitCullDraw(IRenderContext& renderer, ResourceManager& resources,
    const ComputeCall& compute, const DrawCall& indirect, const DrawCall& fallback, const ComputeCall* setup)
{
    if (auto* owner = RenderFacadeRegistry::Find(renderer)) {
        owner->CullDraw(compute, indirect, fallback, resources, setup);
        return;
    }
    native_command_execution::CullDraw(renderer, resources, compute, indirect, fallback, setup);
}

// 計算シェーダーの起動を順に記録する。結果は receipts へ書く。数が合わないときは全件を失敗にする。
// 描画スレッド構成なら窓口経由、そうでなければその場で実行する。
void gpu_cull_detail::TryDispatchSequence(IRenderContext& renderer, ResourceManager& resources,
    std::span<const ComputeCall> calls, std::span<uint8_t> receipts, bool stopOnFailure)
{
    if (calls.size() != receipts.size()) {
        std::fill(receipts.begin(), receipts.end(), uint8_t{0});
        return;
    }
    if (calls.empty()) {
        return;
    }
    if (auto* owner = RenderFacadeRegistry::Find(renderer)) {
        owner->TryDispatchSequence(calls, receipts, resources, stopOnFailure);
    }
    else {
        native_command_execution::DispatchSequence(renderer, resources, calls, receipts, stopOnFailure);
    }
}

/// @brief 計算シェーダーで描いた結果を、描画先へ合成する一連の処理を提出する。
/// @note 描画スレッド構成なら窓口経由で記録し、そうでなければその場で直接実行する。
void compute_composite_detail::Submit(IRenderContext& renderer, ResourceManager& resources,
    const ComputeCall& compute, ResourceHandle<RenderTargetTag> target, const DrawCall& composite,
    std::shared_ptr<ComputeCompositeReceipt> receipt)
{
    if (auto* owner = RenderFacadeRegistry::Find(renderer)) {
        owner->ComputeComposite(compute, target, composite, resources, std::move(receipt));
        return;
    }
    native_command_execution::ComputeComposite(renderer, resources, compute, target, composite, receipt.get());
}

// 呼び出し元が、描画スレッドとは別のスレッドで描画命令を記録する側 (producer) かを返す。
// 鍵が取れない・登録されていない場合は false。
bool material_transfer_detail::IsRegisteredOwnedTransferProducer(IRenderer& renderer)
{
    // 任意の早期送信は、確保の間このレジストリを保持している。入れ子の問い合わせは、自分自身への try_lock に入る前に失敗させる。
    // 再入 (送信の最中にもう一度ここへ来た) は、鍵の二重取得になるので何もしない。
    if (s_resourceSubmitActive) {
        return false;
    }
    const ResourceSubmitScope queryScope(s_resourceSubmitActive);
    const auto lookup = RenderFacadeRegistry::TryFind(renderer);
    if (!lookup.lock.owns_lock() || !lookup.owner) {
        return false;
    }
    return !lookup.owner->Transport().IsRenderThread();
}

// 描画スレッドが待機中なら、その時点の提出数と更新番号を取得する。観測できたら true。
// バッファーの読み取りを再利用できるかの判断材料になる。
bool buffer_state_detail::TryObserveIdleReadBoundary(IRenderContext& renderer, uint64_t& submission, uint64_t& revision)
{
    if (s_resourceSubmitActive) {
        return false;
    }
    const ResourceSubmitScope queryScope(s_resourceSubmitActive);
    const auto lookup = RenderFacadeRegistry::TryFind(renderer);
    if (!lookup.lock.owns_lock() || !lookup.owner) {
        return false;
    }
    return lookup.owner->Transport().TryObserveIdleReadBoundary(submission, revision);
}

// 描画スレッドが落ち着いている間に関数 read を実行する。実行できたら true。
bool buffer_state_detail::TryWithStableBufferStates(IRenderContext& renderer, void (*read)(void*), void* context)
{
    if (s_resourceSubmitActive) {
        return false;
    }
    const ResourceSubmitScope queryScope(s_resourceSubmitActive);
    auto lookup = RenderFacadeRegistry::TryFind(renderer);
    if (!lookup.lock.owns_lock() || !lookup.owner) {
        return false;
    }
    // read は登録簿のミューテックスを保持したまま呼ばない。
    // 登録簿の鍵を先に手放す。read の中でまた登録簿を引くと、同じ鍵を二重に取ってしまうため。
    auto* owner = lookup.owner;
    lookup.lock.unlock();
    return owner->Transport().TryWithStableBufferStates(read, context);
}

/// @brief 描画スレッドが引く表の書き換えを、描画スレッドが止まっている間に行う。
void render_thread_boundary::RunWhileIdle(IRenderContext& renderer, util::FunctionRef<void()> operation)
{
    auto* owner = RenderFacadeRegistry::Find(renderer);
    if (!owner || owner->Transport().IsRenderThread()) {
        operation();
        return;
    }
    owner->Transport().RunWhileWorkerIsIdle(operation);
}

/// @brief 描画スレッドが止まっているか。描画スレッドが無い構成では、いつでも書き換えられる。
bool render_thread_boundary::IsIdle(IRenderContext& renderer)
{
    auto* owner = RenderFacadeRegistry::Find(renderer);
    return !owner || owner->Transport().IsRenderThread() || owner->Transport().IsWorkerIdle();
}

/// @brief 描画スレッドが空いていれば、積んだ命令をここまでで渡す。
void render_thread_boundary::PublishPendingCommands(IRenderContext& renderer)
{
    if (auto* owner = RenderFacadeRegistry::Find(renderer)) {
        owner->Transport().PublishPendingCommands();
    }
}

// 範囲の間だけ「この描画器のバッファー状態を保つ転送」という目印を立てる。前の値は覚えておく。
buffer_state_detail::BufferStatePreservingTransferScope::BufferStatePreservingTransferScope(IRenderer& renderer) noexcept
    : m_previous(std::exchange(s_bufferStatePreservingTransfer, &renderer)) {}

// 目印を元の値に戻す。
buffer_state_detail::BufferStatePreservingTransferScope::~BufferStatePreservingTransferScope()
{
    s_bufferStatePreservingTransfer = m_previous;
}

// 範囲の間だけ「CPU 影コピーを伴う転送」という目印を立てる。
CpuShadowTransferScope::CpuShadowTransferScope(IRenderer& renderer) noexcept
    : m_previous(std::exchange(s_cpuShadowTransfer, &renderer)) {}
// 目印を元の値に戻す。
CpuShadowTransferScope::~CpuShadowTransferScope()
{
    s_cpuShadowTransfer = m_previous;
}

// 溜まっているリソース更新 (CPU から GPU へのコピー) を、待たずに早めに提出してみる。提出できたら true。
// 描画スレッドを待たせたくないので、鍵が取れなければ諦める。結果の種類は計測ラベルに残す。
bool TrySubmitPendingResourceUpdates(IRenderer& renderer)
{
    // 計測用。試行したこと自体を記録する。
    const cpu_trace::SourceScope traceAttempt(cpu_trace::Source::UNKNOWN, "AsyncResourceSubmit::Attempt");
    if (s_resourceSubmitActive) {
        const cpu_trace::SourceScope traceOutcome(cpu_trace::Source::UNKNOWN, "AsyncResourceSubmit::Reentry");
        return false;
    }
    const ResourceSubmitScope attemptScope(s_resourceSubmitActive);
    const auto lookup = RenderFacadeRegistry::TryFind(renderer);
    // 登録簿の鍵が取れなければ「混雑」、取れて担当が分かれば実際に送信を試み、その結果を記録する。
    auto outcome = ResourceSubmitOutcome::UNKNOWN;
    if (!lookup.lock.owns_lock()) {
        outcome = ResourceSubmitOutcome::BUSY;
    }
    else if (lookup.owner) {
        outcome = lookup.owner->Transport().TrySubmitPendingCommands(EarlySubmitKind::CPU_SHADOW_TRANSFERS);
    }
    const cpu_trace::SourceScope traceOutcome(cpu_trace::Source::UNKNOWN,
        RESOURCE_SUBMIT_LABELS[static_cast<size_t>(outcome)]);
    return outcome == ResourceSubmitOutcome::SUCCESS;
}

// スキニング結果の先読み (後で CPU が読む結果を先に GPU から取り出す) の提出を、待たずに試みる。提出できたら true。
bool TryStartSkinningReadAhead(IRenderer& renderer)
{
    if (s_resourceSubmitActive) {
        return false;
    }
    const ResourceSubmitScope attemptScope(s_resourceSubmitActive);
    const auto lookup = RenderFacadeRegistry::TryFind(renderer);
    if (!lookup.lock.owns_lock() || !lookup.owner) {
        return false;
    }
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::UNKNOWN, "SkinningReadAhead::Submit");
    return lookup.owner->Transport().TrySubmitPendingCommands(EarlySubmitKind::SKINNING_READ_AHEAD) == ResourceSubmitOutcome::SUCCESS;
}

// フレームの終わりに実行したい処理を記録する。担当の描画スレッドが見つからなければ false。
bool RecordFrameTailOperation(IRenderContext& renderer, std::function<void()> operation)
{
    auto* owner = RenderFacadeRegistry::Find(renderer);
    return owner && owner->Transport().RecordFrameTail(std::move(operation));
}

} // namespace fbzz::renderer
