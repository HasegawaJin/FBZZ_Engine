/// @file    NamedPipeServer.cpp
/// @brief   Win32 Named Pipe の待受・接続処理と、I/O 完了を含むワーカーの停止。
/// @author  Hasegawa Jin
/// @date    2026-07-20
#include <Editor/Ai/Bus/NamedPipeServer.hpp>

#include <algorithm>
#include <atomic>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace fbzz::editor::ai {
namespace {
constexpr std::size_t MAX_REQUEST_BYTES = 8 * 1024 * 1024;
constexpr DWORD PIPE_BUFFER_BYTES = 64 * 1024;

/// @note 完了前に OVERLAPPED・イベント・転送バッファを破棄しない。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/ioapiset/nf-ioapiset-cancelioex CancelIoEx remarks
int WaitOverlapped(HANDLE pipe, OVERLAPPED& overlapped, HANDLE stopEvent, DWORD& bytesTransferred)
{
    // WaitOverlapped: 非同期 I/O (OVERLAPPED) の完了か停止要求のどちらかが来るまで、呼び出した worker/listener スレッドを眠らせる。
    // OVERLAPPED とは、ReadFile などを「待たずに発行」し、完了をイベントで知らせてもらうための Win32 の構造体である。
    // 戻り値は 0 が完了、1 が停止要求、-1 が失敗。
    // stopEvent (Stop が立てる) と I/O 完了イベントの 2 つを同時に待つ。
    // I/O だけを待つと、クライアントが何も送らない間は Stop しても worker が眠ったままで join が終わらない。
    const HANDLE waits[] = {stopEvent, overlapped.hEvent};
    const DWORD result = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    // I/O が完了した: 転送バイト数を取り出す (bWait = FALSE: すでに完了しているので待たない)。
    if (result == WAIT_OBJECT_0 + 1)
        return GetOverlappedResult(pipe, &overlapped, &bytesTransferred, FALSE) ? 0 : -1;
    // 停止要求またはエラー: まだ走っている I/O を取り消す。
    // 取り消しは「依頼」であり即座には終わらないので、次の GetOverlappedResult(TRUE) で完全に終わるまで待つ。
    // 終わる前に呼び出し元が OVERLAPPED やバッファを破棄すると、OS が破棄後のメモリへ書き込んでしまう。
    CancelIoEx(pipe, &overlapped);
    GetOverlappedResult(pipe, &overlapped, &bytesTransferred, TRUE);
    return result == WAIT_OBJECT_0 ? 1 : -1;
}
} // namespace

/// @note スレッド構成: listener が接続を 1 件ずつ受け付け、接続ごとに worker を起動する。worker は 1 行読んで、メインへ処理を頼み、応答を 1 行返す。
/// @note シーンやオペレーターに触る処理は DrainRequests (メインスレッド) だけが行う。スレッド間で共有するのは queue・Pending・running・stopEvent だけである。
/// @note 用語: メモリオーダーとは、あるスレッドの書き込みが他スレッドからいつ見えるかを決める atomic の約束事である。
struct NamedPipeServer::Impl {
    /// @brief worker とメインスレッドが 1 件の要求を受け渡す箱。
    /// @note 所有権の流れ: worker が作って request を書く → queue に積む (以降 request を触るのはメインだけ) → メインが response を書いて ready を立てる → worker は ready を観測してから response を読む。
    /// @note shared_ptr なのは、Stop で worker が先に抜けても、メインが処理中の Pending が壊れないようにするため。
    struct Pending {
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr); ///< 応答が揃ったことを通知するイベント。
        std::string request; ///< 受け取った要求の本文。
        std::string response; ///< 返す応答の本文。
        /// @brief 応答の完了を通知するイベントを閉じる。
        ~Pending() {
            if (ready) {
                CloseHandle(ready);
            }
        }
    };

    /// @brief 1 接続を担当するスレッドと、その終了印。
    struct Worker {
        std::thread thread; ///< クライアントを処理するスレッド。
        /// @note finished は「この worker の仕事が終わった」を listener に知らせる印。書く側は release、読む側は acquire にしている。
        /// @note こうすると、finished が true と見えた時点で worker がそれ以前に行った書き込みも見える。他の変数の受け渡しには使わず join の前提確認だけなので、全順序の seq_cst までは要らない。
        std::atomic<bool> finished{false}; ///< 処理が終わったか。
    };

    std::wstring pipeName; ///< パイプの名前。
    std::thread listener; ///< 接続を待つ listener スレッド。
    /// @note running は「サーバーが動いてよいか」。Stop が false にし、全スレッドが読む。他のデータの公開には使わず、同期の本体は stopEvent と queueMutex が担う。
    /// @note そのため既定の seq_cst のままにして、メモリオーダーの検討を省いている。
    std::atomic<bool> running{false}; ///< 稼働中か。
    /// @note Stop が 1 度立てると、I/O 待ち・応答待ちの全スレッドが同時に起きる (手動リセットのため)。全スレッドが終わった後に閉じる。
    HANDLE stopEvent = nullptr; ///< 停止を通知するイベント。
    /// @note queueMutex が守るのは queue だけ。worker の push・メインの swap・Stop の clear が同時に deque を変更して壊れるのを防ぐ。
    /// @note ロックは 1 種類で、保持したまま別のロックや待ちに入らないので、ロック順の決まりは要らない。
    std::mutex queueMutex; ///< queue を守る排他。
    std::deque<std::shared_ptr<Pending>> queue; ///< メインスレッドが処理する待ち行列。
    /// @note listener だけが変更し、Stop は listener の join 後に全 worker を join する。
    std::vector<std::unique_ptr<Worker>> workers;

    bool ReadRequestLine(HANDLE pipe, std::string& out)
    {
        // ReadRequestLine: worker スレッドで、クライアントから改行 (\n) までの 1 行 (NDJSON の 1 要求) を読む。
        // stopEvent が立つ・サイズ超過・切断・エラーのときは false を返す。
        // パイプ 1 回の読み取り分を受ける作業領域。ループの外に置き、毎回確保し直さない。
        std::vector<char> chunk(PIPE_BUFFER_BYTES);
        while (running.load()) {
            OVERLAPPED overlapped{};
            // 1 回の I/O ごとに完了通知用のイベントを作る (OVERLAPPED は I/O ごとに専用のものを使う決まり)。
            overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!overlapped.hEvent) {
                return false;
            }
            DWORD bytesRead = 0;
            // ReadFile を発行する。FILE_FLAG_OVERLAPPED で開いたパイプなので、すぐ終わらなければ ERROR_IO_PENDING (受付済みで実行中) になる。
            // その場合だけ WaitOverlapped で完了か停止を待つ。
            const BOOL ok = ReadFile(pipe, chunk.data(), static_cast<DWORD>(chunk.size()), &bytesRead, &overlapped);
            int status = 0;
            if (!ok)
                status = GetLastError() == ERROR_IO_PENDING ? WaitOverlapped(pipe, overlapped, stopEvent, bytesRead) : -1;
            // WaitOverlapped が戻った時点で I/O は完了か取り消し済みなので、イベントを閉じてよい。
            CloseHandle(overlapped.hEvent);
            if (status != 0 || bytesRead == 0) {
                return false;
            }
            for (DWORD index = 0; index < bytesRead; ++index) {
                // 1 回の読み取りに複数行や行の途中が含まれうるため、1 バイトずつ改行を探す。
                if (chunk[index] == '\n') {
                    return true;
                }
                out.push_back(chunk[index]);
                // 改行が来ないまま巨大なデータを送られてもメモリを食い尽くさないよう、上限で打ち切る。
                if (out.size() > MAX_REQUEST_BYTES) {
                    return false;
                }
            }
        }
        return false;
    }

    bool WriteResponseLine(HANDLE pipe, const std::string& response)
    {
        // WriteResponseLine: worker スレッドで、応答 1 行を書き切る。
        // バッファより大きい応答は PIPE_BUFFER_BYTES ずつ分けて書く。停止要求・エラーなら false を返す。
        std::string line = response;
        line.push_back('\n');
        std::size_t written = 0;
        while (running.load() && written < line.size()) {
            OVERLAPPED overlapped{};
            overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!overlapped.hEvent) {
                return false;
            }
            DWORD bytesWritten = 0;
            const DWORD count = static_cast<DWORD>(std::min<std::size_t>(line.size() - written, PIPE_BUFFER_BYTES));
            const BOOL ok = WriteFile(pipe, line.data() + written, count, &bytesWritten, &overlapped);
            int status = 0;
            if (!ok)
                status = GetLastError() == ERROR_IO_PENDING ? WaitOverlapped(pipe, overlapped, stopEvent, bytesWritten) : -1;
            CloseHandle(overlapped.hEvent);
            if (status != 0 || bytesWritten == 0) {
                return false;
            }
            written += bytesWritten;
        }
        return written == line.size();
    }

    /// @note NDJSON クライアントは応答を読んで切断する。停止不能な FlushFileBuffers を使わず切断を待つ。
    /// @see https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipe-operations Named Pipe Operations
    void WaitForDisconnect(HANDLE pipe)
    {
        // WaitForDisconnect: worker スレッドで、クライアントが切断するまで待つ。
        // クライアントが切断すると ReadFile が 0 バイトかエラーで戻る。その合図だけ欲しいので、読んだ中身は捨てる。
        char ignored[256];
        while (running.load()) {
            OVERLAPPED overlapped{};
            overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!overlapped.hEvent) {
                return;
            }
            DWORD bytesRead = 0;
            const BOOL ok = ReadFile(pipe, ignored, sizeof(ignored), &bytesRead, &overlapped);
            int status = 0;
            if (!ok)
                status = GetLastError() == ERROR_IO_PENDING ? WaitOverlapped(pipe, overlapped, stopEvent, bytesRead) : -1;
            CloseHandle(overlapped.hEvent);
            if (status != 0 || bytesRead == 0) {
                return;
            }
        }
    }

    std::string DispatchOnMainThread(const std::string& request)
    {
        // DispatchOnMainThread: worker スレッドから呼ばれ、メインスレッドに要求の処理を頼み、応答が来るまで待って受け取る。
        // worker とメインで共有するのは Pending と queue。待っている間 worker は眠っていて CPU を使わない。
        // 空文字列を返したときは「応答なし」(停止中・イベント作成失敗) を意味する。
        // Pending を作る。イベントの作成に失敗したら待ち合わせできないので、頼まずに諦める。
        auto pending = std::make_shared<Pending>();
        if (!pending->ready) {
            return {};
        }
        pending->request = request;
        {
            // queue への積み込みを queueMutex で守る。メインの DrainRequests (swap) や Stop (clear) と同時に deque を変更すると壊れるため。
            // running の確認も同じロックの中に入れる: 確認と push の間に Stop が clear すると、誰も処理しない Pending が Stop 後の queue に残ってしまう。
            // ロックは push までで離す。待ちの間も持ち続けると、メインが swap できず全員が止まる。
            std::lock_guard<std::mutex> lock(queueMutex);
            if (!running.load()) {
                return {};
            }
            queue.push_back(pending);
        }
        // handler 内の Stop も待ちを解除する。Pending は handler と worker の両方が使い終わるまで生存する。
        // ここから、メインが応答を書いて ready を立てるのを待つ。誰が待つか: この worker。誰が起こすか: メインの DrainRequests (SetEvent) か Stop (stopEvent)。
        // Win32 のイベントは回数ではなく状態を持つので、待つ前に立っていても取りこぼさない。
        // 条件変数にある「偽の起床 (通知が無いのに起きること)」はこのイベント待ちには無く、戻り値で起きた理由を判別できる。
        const HANDLE waits[] = {stopEvent, pending->ready};
        // ready 以外 (= 停止) で起きたら応答を捨てる。
        // ready が立っているときは、メインは response を書き終えている (書いた後に SetEvent するため)。
        // よって以降の読み出しは、データ競合 (2 つ以上のスレッドが同じ変数を同時に触り、うち 1 つが書き込みである状態。C++ では未定義動作) にならない。
        if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
            return {};
        }
        return pending->response;
    }

    void HandleConnection(HANDLE pipe)
    {
        // HandleConnection: worker スレッドの本体。1 接続につき「要求を読む → メインで処理 → 応答を書く → 切断を待つ」を行い、最後にハンドルを閉じる。
        // pipe の所有者はこの関数だけである (listener は渡したあと触らない)。
        std::string request;
        if (ReadRequestLine(pipe, request)) {
            const std::string response = DispatchOnMainThread(request);
            if (!response.empty() && WriteResponseLine(pipe, response)) {
                WaitForDisconnect(pipe);
            }
        }
        // サーバー側の接続を切ってハンドルを閉じる。途中で諦めた場合も必ずここを通るので、ハンドルがリークしない。
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }

    void ReapWorkers()
    {
        // ReapWorkers: listener スレッドが、終わった worker を join して workers から取り除く。
        // 取り除かないと、接続のたびに終了済みスレッドと Worker が溜まり続ける。
        // workers を触るのは listener だけなので、ロックは要らない (Stop は listener を join した後に触る)。
        std::erase_if(workers, [](const auto& worker) {
            // release で書かれた finished を acquire で読む。true と見えたら worker の処理は完了しているので、join はすぐ戻る。
            if (!worker->finished.load(std::memory_order_acquire)) {
                return false;
            }
            worker->thread.join();
            return true;
        });
    }

    void ListenerLoop(std::promise<bool> started)
    {
        // ListenerLoop: listener スレッドの本体。待受インスタンスを作り、接続を待ち、worker を起動する。これを running が false になるまで繰り返す。
        // started (promise) は、Start を呼んだスレッドへ「待受を始められたか」を 1 回だけ返す。
        // promise/future は別スレッドから値を 1 つだけ受け取る仕組みで、future::get は値が届くまで呼び出し側を眠らせる。
        // started に値を入れたかの印。set_value は 2 回呼ぶと例外になるため、1 回だけにする。
        bool published = false;
        while (running.load()) {
            ReapWorkers();
            // クライアントが接続できる待受インスタンスを 1 つ作る。
            // PIPE_UNLIMITED_INSTANCES で同時に複数クライアントを受けられ、接続のたびに新しいインスタンスを作り直す。
            // FILE_FLAG_OVERLAPPED は、停止要求で待ちを中断できるよう非同期 I/O にするため。
            HANDLE pipe = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES,
                PIPE_BUFFER_BYTES, PIPE_BUFFER_BYTES, 0, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) {
                break;
            }
            OVERLAPPED overlapped{};
            overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!overlapped.hEvent) {
                CloseHandle(pipe);
                break;
            }
            if (!published) {
                // 待受インスタンスができた時点で Start へ成功を知らせる (クライアントが接続しに来られる状態になっている)。
                started.set_value(true);
                published = true;
            }

            // クライアントの接続を待つ。ERROR_PIPE_CONNECTED は、待ち始める前に接続済みだった正常なケース。
            bool connected = ConnectNamedPipe(pipe, &overlapped) != FALSE;
            if (!connected) {
                const DWORD error = GetLastError();
                if (error == ERROR_PIPE_CONNECTED) {
                    connected = true;
                } else if (error == ERROR_IO_PENDING) {
                    DWORD ignored = 0;
                    connected = WaitOverlapped(pipe, overlapped, stopEvent, ignored) == 0;
                }
            }
            CloseHandle(overlapped.hEvent);
            // 待っている間に Stop されていたら、このパイプを閉じてループを抜ける。
            if (!running.load()) {
                CloseHandle(pipe);
                break;
            }
            if (!connected) {
                CloseHandle(pipe);
                continue;
            }

            // 接続を担当する worker スレッドを起動する。pipe の所有権はスレッドへ移り、以降 listener は触らない。
            // state (生ポインタ) の実体は workers の unique_ptr が持ち、スレッド終了まで有効 (ReapWorkers か Stop が join してから破棄する)。
            auto worker = std::make_unique<Worker>();
            Worker* state = worker.get();
            state->thread = std::thread([this, pipe, state] {
                HandleConnection(pipe);
                // 処理の最後に終了印を立てる (release: ここまでの書き込みを listener に見せる)。
                state->finished.store(true, std::memory_order_release);
            });
            workers.push_back(std::move(worker));
        }
        // ループを抜けるまでに 1 度も値を入れていなければ失敗を知らせる (入れないと Start の future::get が永遠に戻らない)。
        if (!published) {
            started.set_value(false);
        }
    }
};

NamedPipeServer::NamedPipeServer() : m_impl(std::make_unique<Impl>()) {}
NamedPipeServer::~NamedPipeServer()
{
    Stop();
}

bool NamedPipeServer::Start(const std::wstring& pipeName)
{
    // Start: メインスレッドから呼ばれ、listener スレッドを 1 本起動して、待受が始まるまで待つ。
    // スレッドの寿命: ここで起動し、Stop (またはデストラクター) で必ず join する。
    if (m_impl->running.load()) {
        return true;
    }
    // 停止通知用のイベント。手動リセットなので、1 度立てれば待っている全スレッド (listener と全 worker) が起きる。
    m_impl->stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_impl->stopEvent) {
        return false;
    }
    m_impl->pipeName = pipeName;
    // listener を起動する前に running を true にする (起動直後のスレッドがすぐ終了しないように)。
    m_impl->running.store(true);
    std::promise<bool> started;
    // future はここで受け取り、promise は listener へ移す。
    auto ready = started.get_future();
    m_impl->listener = std::thread([this, started = std::move(started)]() mutable {
        m_impl->ListenerLoop(std::move(started));
    });
    // メインスレッドは、listener が set_value するまでここで眠る。起こすのは listener (待受の作成後、または失敗時)。
    // 成功ならそのまま戻る。失敗なら Stop で listener を片付けてから失敗を返す。
    if (ready.get()) {
        return true;
    }
    Stop();
    return false;
}

void NamedPipeServer::Stop()
{
    // Stop: メインスレッドから呼ばれ、listener と全 worker を止めて join する。
    // 取り残しが無い理由: (1) running=false と stopEvent で、I/O 待ち・応答待ちのスレッドが全て起きる。
    // (2) listener を先に join するので、その後は新しい worker が増えない。(3) 残りの worker を全員 join してから stopEvent を閉じる。
    // exchange は読み出しと書き込みを不可分に行う。true だったときだけ 1 回だけ停止処理に入るので、Stop の二重呼び出しやデストラクターとの重複を防げる。
    if (!m_impl || !m_impl->running.exchange(false)) {
        return;
    }
    // 寝ている全スレッドを起こす。
    SetEvent(m_impl->stopEvent);
    {
        std::lock_guard<std::mutex> lock(m_impl->queueMutex);
        // 処理されない要求を捨てる。worker は stopEvent で起きて空の応答を返すので、Pending を待ち続けることはない。
        m_impl->queue.clear();
    }
    // listener を先に join する。workers へ push するのは listener だけなので、join 後は workers が増えない。
    if (m_impl->listener.joinable()) {
        m_impl->listener.join();
    }
    // 残りの worker を全員 join する (各 worker は stopEvent で待ちから抜けるので、join は有限時間で終わる)。
    for (const auto& worker : m_impl->workers) {
        worker->thread.join();
    }
    m_impl->workers.clear();
    // 全スレッドが終わった後でイベントを閉じる (先に閉じると、待っているスレッドが無効なハンドルを使う)。
    CloseHandle(m_impl->stopEvent);
    m_impl->stopEvent = nullptr;
}

bool NamedPipeServer::IsRunning() const
{
    return m_impl && m_impl->running.load();
}

void NamedPipeServer::DrainRequests(const RequestHandler& handler)
{
    // DrainRequests: メインスレッドから呼ばれ、worker が積んだ要求を handler で処理して応答を返す。
    // handler (シーンなどを触る処理) は必ずメインスレッドで動く。その間、worker は応答が来るまで眠って待っている。
    std::deque<std::shared_ptr<Impl::Pending>> pendingList;
    {
        std::lock_guard<std::mutex> lock(m_impl->queueMutex);
        // ロックの中では queue を丸ごと取り出すだけにする。handler は時間がかかるので、ロックを持ったまま実行すると worker が push できず待たされる。
        // 取り出した後の pendingList はメインスレッドだけが持つので、ロック無しで触れる。
        pendingList.swap(m_impl->queue);
    }
    for (auto& pending : pendingList) {
        if (!m_impl->running.load()) {
            break;
        }
        // 停止中でなければ、ここで応答を書く。書くのはメインスレッドだけで、worker は ready を観測するまで読まない。
        pending->response = handler ? handler(pending->request) : std::string{};
        // response を書き終えてから ready を立てる。順序を逆にすると、worker が書きかけの response を読んでしまう。
        SetEvent(pending->ready);
    }
}

} // namespace fbzz::editor::ai
