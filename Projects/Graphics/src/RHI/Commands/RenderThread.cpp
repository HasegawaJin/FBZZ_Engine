/// @file    RenderThread.cpp
/// @brief   有界フレーム入力の受付、実行、破棄と終了時の完了待ち。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/RHI/Commands/RenderThread.hpp>
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <cassert>
#include <chrono>
#include <utility>

namespace fbzz::renderer {
namespace {

// 描画スレッド用のミューテックス (同時に 1 つのスレッドしか入れなくする鍵) を取る。
// 鍵を待った時間を計測用に記録し、フレームの遅れの原因が鍵待ちかどうかを後から分かるようにしている。
std::unique_lock<std::mutex> AcquireRenderThreadMutex(std::mutex& mutex)
{
    cpu_trace::AcquireScope traceAcquire(cpu_trace::AcquireKind::THREAD_MUTEX);
    const auto timelineMutex = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::THREAD_MUTEX);
    std::unique_lock lock(mutex);
    profiler::frame_timeline::End(timelineMutex);
    traceAcquire.Acquired();
    return lock;
}

} // namespace

// 描画専用の作業スレッドを起動する。起動したスレッドは Run() で、提出されたフレームを待つ。
// スレッド ID を覚えておき、自分のスレッドから呼ばれたかを後で判定できるようにする。
RenderThread::RenderThread()
    : m_thread([this] { Run(); }), m_workerId(m_thread.get_id())
{
    cpu_trace::RegisterThread(this);
}

// スレッドを止めて終了を待ってから、計測の登録を外す。
RenderThread::~RenderThread()
{
    Stop();
    cpu_trace::UnregisterThread(this);
}

// 今のスレッドが、この描画スレッド自身かを返す。自分を待つとデッドロックするので、各 API の入口で確かめる。
bool RenderThread::CalledFromWorker() const
{
    return std::this_thread::get_id() == m_workerId;
}

// 条件 ready が満たされるまで待つ。完了の通知 (m_completed) を待ち、条件が満たされたら返る。
// 待機ポンプが設定されているときは 1 ミリ秒ごとに起きて、OS のメッセージ処理などをその場で進める (待っている間もウィンドウが固まらないようにするため)。
void RenderThread::Wait(std::unique_lock<std::mutex>& lock, util::FunctionRef<bool()> ready)
{
    // 条件式はミューテックスで守られた完了状態だけを読む。診断用の判定が、待ちの成否を変えることはない。
    // 計測用。待ち時間を CPU トレースに記録する。条件の判定は状態を変えない。
    const cpu_trace::WaitScope traceWait(cpu_trace::HasSelectedFrame() && !ready());
    if (!m_waitPump) {
        m_completed.wait(lock, ready);
        return;
    }

    while (!ready() && !m_completed.wait_for(lock, std::chrono::milliseconds(1), ready)) {
        // ポンプは描画待ちへ再入し得るため、呼び出し前に mutex を解放する (持ったままだと自分で自分を待つ)。
        lock.unlock();
        {
            const cpu_trace::PumpScope tracePump;
            const profiler::frame_timeline::Scope timelinePump(profiler::frame_timeline::Event::WAIT_PUMP);
            m_waitPump();
        }
        lock.lock();
    }
}

// 描画フレーム (1 フレーム分の描画命令の束) を描画スレッドへ渡す。前のフレームが実行中なら終わるまで待つ。
// serial はフレームの通し番号で、前より小さい・同じ番号は拒否する。止まっている最中なら false。
bool RenderThread::Submit(uint64_t serial, std::unique_ptr<IRenderFrame> frame)
{
    // 描画スレッド自身から呼ぶと自分を待ってしまうので、呼び出し側のバグとして検出する。
    assert(!CalledFromWorker());
    if (CalledFromWorker() || !frame || serial == 0) {
        return false;
    }
    auto lock = AcquireRenderThreadMutex(m_mutex);
    Wait(lock, [this] { return m_unfinished == 0 || m_stopping; });
    if (m_stopping || serial <= m_submittedSerial) {
        return false;
    }
    return SubmissionReservation(*this, serial, std::move(lock)).Publish(std::move(frame));
}

/// @brief 先に渡した入力の完了を待たずに、その続きを後ろへ 1 個だけ並べる。
/// @note 上限に達していれば待たずに断る。同じフレームの続きにだけ使うので、未完了のフレームは 1 つのまま変わらない。
bool RenderThread::SubmitFollowUp(uint64_t serial, std::unique_ptr<IRenderFrame> frame)
{
    // 描画スレッド自身から渡すと、自分の後ろに自分の続きを並べることになるので、呼び出し側のバグとして検出する。
    assert(!CalledFromWorker());
    if (CalledFromWorker() || !frame || serial == 0) {
        return false;
    }
    auto lock = AcquireRenderThreadMutex(m_mutex);
    if (m_stopping || m_unfinished >= MAX_UNFINISHED || serial <= m_submittedSerial) {
        return false;
    }
    return SubmissionReservation(*this, serial, std::move(lock)).Publish(std::move(frame));
}

// 待たずに「フレームを渡す権利」を取ろうとする。今すぐ渡せる状態なら予約を返し、忙しければ空の予約を返す。
RenderThread::SubmissionReservation RenderThread::TryReserveSubmission(uint64_t serial)
{
    if (CalledFromWorker() || serial == 0) {
        return {};
    }
    std::unique_lock lock(m_mutex, std::try_to_lock);
    if (!lock.owns_lock() || m_unfinished != 0 || m_stopping || serial <= m_submittedSerial) {
        return {};
    }
    return SubmissionReservation(*this, serial, std::move(lock));
}

/// @brief 予約した権利を使って、フレームを描画スレッドへ公開し、起こす。
/// @note 通し番号と計測用の文脈を添えて列の最後へ置き、「未完了」として数える。
bool RenderThread::SubmissionReservation::Publish(std::unique_ptr<IRenderFrame> frame)
{
    if (!IsValid() || !frame) {
        return false;
    }

    auto* owner = m_owner;
    owner->m_submittedSerial = m_serial;
    auto timeline = profiler::frame_timeline::CurrentContext();
    timeline.submissionSerial = m_serial;
    profiler::frame_timeline::Mark(profiler::frame_timeline::Event::PACKET_ACCEPT, timeline);
    owner->m_queue.push_back({std::move(frame), m_serial, timeline});
    ++owner->m_unfinished;

    m_owner = nullptr;
    // 鍵を放してから描画スレッドを起こす。起きた側がすぐ鍵を取れるようにするため。
    m_lock.unlock();
    owner->m_wakeup.notify_one();
    return true;
}

// 通し番号 serial のフレームの実行が終わるまで待つ。まだ提出されていない番号なら false。
bool RenderThread::WaitUntilCompleted(uint64_t serial)
{
    assert(!CalledFromWorker());
    if (CalledFromWorker() || serial == 0) {
        return false;
    }
    auto lock = AcquireRenderThreadMutex(m_mutex);
    if (serial > m_submittedSerial) {
        return false;
    }
    Wait(lock, [this, serial] { return m_completedSerial >= serial; });
    return true;
}

// 待たずに、描画スレッドが何も実行しておらず、渡されたフレームも無いかを確かめる。鍵が取れなければ false。
bool RenderThread::TryIsIdle()
{
    if (CalledFromWorker()) {
        return false;
    }
    std::unique_lock lock(m_mutex, std::try_to_lock);
    return lock.owns_lock() && m_unfinished == 0;
}

/// @brief 描画スレッドが何も実行しておらず、渡されたフレームも無いかを確かめる。
/// @note 鍵は待つが、実行中のフレームは待たない。
bool RenderThread::IsIdle()
{
    assert(!CalledFromWorker());
    if (CalledFromWorker()) {
        return false;
    }
    const auto lock = AcquireRenderThreadMutex(m_mutex);
    return m_unfinished == 0;
}

// 待たずに、通し番号 serial のフレームが完了済みかを確かめる。鍵が取れなければ false。
bool RenderThread::TryHasCompleted(uint64_t serial)
{
    std::unique_lock lock(m_mutex, std::try_to_lock);
    return lock.owns_lock() && m_completedSerial >= serial;
}

/// @brief 受け付けたフレームが、並べた続きも含めてすべて終わるまで待つ。
void RenderThread::WaitIdle()
{
    assert(!CalledFromWorker());
    if (CalledFromWorker()) {
        return;
    }
    auto lock = AcquireRenderThreadMutex(m_mutex);
    Wait(lock, [this] { return m_unfinished == 0; });
}

// 描画スレッドを止める。停止の印を立てて起こし、実行中のフレームが終わるのを待ってからスレッドを合流 (join) させる。
void RenderThread::Stop()
{
    assert(!CalledFromWorker());
    if (CalledFromWorker()) {
        return;
    }
    {
        std::lock_guard lock(m_mutex);
        m_stopping = true;
    }
    m_wakeup.notify_one();
    m_completed.notify_all();
    WaitIdle();
    if (m_thread.joinable()) {
        m_thread.join();
    }
    cpu_trace::ThreadStopped(this);
}

// 描画スレッドの本体。フレームが渡されるまで眠り、渡されたら実行して完了を通知する、を繰り返す。停止の印が立ち、フレームも無ければ終了する。
void RenderThread::Run()
{
    for (;;) {
        std::unique_ptr<IRenderFrame> frame;
        uint64_t serial = 0;
        profiler::frame_timeline::Context timelineContext;
        {
            std::unique_lock lock(m_mutex);
            // フレームが渡されるか、停止の指示が来るまで眠る。
            m_wakeup.wait(lock, [this] { return !m_queue.empty() || m_stopping; });
            if (m_queue.empty()) {
                return;
            }
            // 渡された順に、先頭から 1 つ取り出す。
            auto& next = m_queue.front();
            frame = std::move(next.frame);
            serial = next.serial;
            timelineContext = next.timeline;
            m_queue.erase(m_queue.begin());
        }
        cpu_trace::PacketScope tracePacket(this, serial);
        const profiler::frame_timeline::ContextScope timelineOrigin(timelineContext);
        const profiler::frame_timeline::Scope timelinePacket(profiler::frame_timeline::Event::PACKET);
        {
            const profiler::frame_timeline::Scope timelineExecute(profiler::frame_timeline::Event::PACKET_EXECUTE);
            // フレームの描画命令を実際に実行する。GPU への命令を作るのはここ。
            frame->Execute();
        }
        // 実行が終わったフレームを破棄する。
        tracePacket.BeginDestruction();
        // 完了通知より先に破棄し、producer が次の入力や資源寿命へ進んでも参照を残さない。
        {
            const profiler::frame_timeline::Scope timelineDestroy(profiler::frame_timeline::Event::PACKET_DESTROY);
            frame.reset();
        }
        tracePacket.FinishedDestruction();
        {
            std::lock_guard lock(m_mutex);
            // 完了した通し番号を記録して「未完了」から外し、待っているスレッドを全員起こす。
            m_completedSerial = serial;
            --m_unfinished;
        }
        m_completed.notify_all();
    }
}

} // namespace fbzz::renderer
