/// @file    RenderCommandTransport.hpp
/// @brief   生産側スレッドのコマンド記録・公開と、描画スレッドの起動・同期・終了を担う受け渡し口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "CommandStoragePool.hpp"
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Commands/RenderThread.hpp>
#include <Core/Util/FunctionRef.hpp>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <source_location>
#include <thread>
#include <type_traits>
#include <utility>

namespace fbzz::renderer {

/// @brief 早期送信の結果。診断ラベルと、呼び出し側が再試行するかの判断に使う。
enum class ResourceSubmitOutcome : uint8_t { UNKNOWN, SUCCESS, MIXED, REENTRY, NO_QUEUED, WORKER, SERIAL_EXHAUSTED, BUSY };
/// @brief 早期送信の種類。
enum class EarlySubmitKind : uint8_t { CPU_SHADOW_TRANSFERS, SKINNING_READ_AHEAD };
/// @brief 記録する命令が頂点バッファーの内容を変えるか。
enum class VertexBufferAccess : uint8_t { UNKNOWN, PRESERVING };
/// @brief 記録する命令の由来。診断ラベルだけに使い、送信の可否には使わない。
enum class OpaqueQueueOrigin : uint8_t { OTHER, RESOURCE_UPDATE, IMGUI_GPU_PREPARE, BEGIN_FRAME, GPU_PROFILER };

/// @brief 実デバイスを知らずに、生産側のコマンド列を描画スレッドへ渡す受け渡し口。
/// @note 責務: コマンドの記録、CPU フレーム単位の公開 (パケット化)、描画スレッドの起動・停止、同期 (Sync) と待ち、
///       バッファー読み取り境界の観測、終了処理の順序。IRenderer のどの呼び出しをどう積むかは ThreadedRenderer が決める。
/// @note スレッド親和性: 生産側スレッド (構築したスレッド) が主な呼び出し元。描画スレッドから呼べるのは
///       IsRenderThread・Record・Sync (その場で実行する) だけ。待つ操作は描画スレッド自身から呼ばない。
///       m_commandsMutex はコマンド列と送信状態を、m_executionMutex は同期と送信の順序を守る。取得順は常に m_executionMutex → m_commandsMutex。
/// @note 所有: RenderThread と CommandStoragePool を単独所有する。コマンドが捕まえた参照は同期の間だけ有効で、キューへは持ち越さない。
/// @see Docs/design/render-thread.md
class RenderCommandTransport final {
public:
    /// @brief 描画スレッドを起動し、計測へ登録する。構築したスレッドが生産側スレッドになる。
    FBZZ_GRAPHICS_API RenderCommandTransport();
    /// @note 終了処理が済んでいなければ RenderThread の破棄が停止と join を行う。
    FBZZ_GRAPHICS_API ~RenderCommandTransport();
    RenderCommandTransport(const RenderCommandTransport&) = delete;
    RenderCommandTransport& operator=(const RenderCommandTransport&) = delete;

    /// @brief 描画スレッドで function を実行し、完了を待って結果を返す。描画スレッド上なら直接実行する。
    /// @param[in] function 描画スレッドで実行する処理。参照の引数は同期が戻るまで有効。
    /// @param[in] caller 診断用の呼び出し元。既定は呼び出し位置。
    /// @return function の戻り値。
    /// @note 生産側のコマンド列は function の前に描画スレッドへ流れ、実行順序を保つ。
    template<typename Function>
    auto Sync(Function&& function, std::source_location caller = std::source_location::current()) -> decltype(function())
    {
        using Result = decltype(function());
        if constexpr (std::is_void_v<Result>) {
            RunSynchronously([&function] { function(); }, caller);
        } else {
            Result result{};
            RunSynchronously([&result, &function] { result = function(); }, caller);
            return result;
        }
    }

    /// @brief 同期の実体。結果を返さない処理を描画スレッドで実行して完了を待つ。通常は Sync を使う。
    /// @param[in] operation 描画スレッドで実行する処理。完了を待つ間だけ借りるので、呼び出しの間は生きていること (std::function への変換と確保をしない)。
    /// @param[in] caller 診断用の呼び出し元。
    FBZZ_GRAPHICS_API void RunSynchronously(util::FunctionRef<void()> operation, std::source_location caller);

    /// @brief command を描画スレッド用のコマンド列へ積む。CPU フレームが閉じていれば同期へ切り替える。描画スレッド上ならその場で実行する。
    /// @param[in] command 描画スレッドで実行する処理。
    /// @param[in] cpuShadowTransfer CPU 側の影転送なら true。早期送信の可否に使う。
    /// @param[in] opaqueOrigin 診断ラベルの由来。送信の可否には使わない。
    /// @param[in] bufferAccess 頂点バッファーを変更しないと宣言するなら PRESERVING。
    /// @note command は RenderCommand へ置く。小さければ内部へ、大きければ置き場のブロックへ置くので、命令ごとのヒープ確保は起きない。
    template<typename Command>
    void Record(Command&& command, bool cpuShadowTransfer = false,
        OpaqueQueueOrigin opaqueOrigin = OpaqueQueueOrigin::OTHER,
        VertexBufferAccess bufferAccess = VertexBufferAccess::UNKNOWN)
    {
        RecordCommand(RenderCommand(m_commandStorage.Blocks(), std::forward<Command>(command)),
            cpuShadowTransfer, opaqueOrigin, bufferAccess);
    }

    /// @brief 頂点バッファーを変更しない命令を積む。
    template<typename Command>
    void RecordBufferStatePreserving(Command&& command, OpaqueQueueOrigin origin = OpaqueQueueOrigin::OTHER)
    {
        Record(std::forward<Command>(command), false, origin, VertexBufferAccess::PRESERVING);
    }

    /// @brief フレームの開始処理を積む。EndCpuFrame は、これが描画スレッドで終わるまで戻らない。
    /// @param[in] frameBegin 描画スレッドで実行する開始処理。GPU が前のフレームを描き終えるのを待つ処理を含む。頂点バッファーは変更しないこと。
    FBZZ_GRAPHICS_API void RecordFrameBegin(std::function<void()> frameBegin);

    /// @brief フレーム末尾へ回す操作を預ける。EndCpuFrame まで通常のコマンド列へ入れない。
    /// @return 預けられたら true。描画スレッド上、または CPU フレームが閉じていれば false。
    FBZZ_GRAPHICS_API bool RecordFrameTail(std::function<void()> operation);

    /// @brief CPU フレームを開く。未送信のコマンドが残っていてはならない。
    /// @param[in] serial アプリケーション側のフレーム番号。
    FBZZ_GRAPHICS_API void BeginCpuFrame(uint64_t serial);

    /// @brief 描画スレッドが空になるまで待つ。未送信のコマンドも流す。描画スレッド上では何もしない。
    FBZZ_GRAPHICS_API void WaitForCpuFrame();

    /// @brief 未送信のコマンドとフレーム末尾の操作を捨て、CPU フレームを閉じる。
    FBZZ_GRAPHICS_API void CancelCpuFrame();

    /// @brief フレーム末尾の操作を積み、frameEnd を最後に記録し、CPU フレームを閉じて公開する。
    /// @param[in] frameEnd フレーム終了処理。フレーム末尾の操作の後に描画スレッドで実行する。
    /// @note 順序: フレーム末尾の操作を移す → frameEnd を記録 → フレームを閉じる → 公開 → 開始処理の終わりを待つ。
    /// @note 前のフレームが処理中なら、終わるまで待つ。同じフレームの途中で渡したパケットだけが処理中なら、待たずに続きとして後ろへ並べる。
    /// @note 公開した後は、RecordFrameBegin で積んだ開始処理が終わるまで待つ。GPU が追い付かないときに、次の更新だけが先へ進まないようにするため。
    FBZZ_GRAPHICS_API void EndCpuFrame(std::function<void()> frameEnd);

    /// @brief 描画スレッドが空いていれば、積んだコマンド列をその時点までで渡す。CPU フレームが閉じている、または描画スレッド上なら何もしない。
    /// @note 前のパケットを処理中なら待たずに戻る。コマンドは列に残り、次の公開・同期・EndCpuFrame のどれかが順番どおりに運ぶ。
    FBZZ_GRAPHICS_API void PublishPendingCommands();

    /// @brief 溜まった記録を早期に描画スレッドへ公開する。ロックが取れなければ待たずに結果で返す。
    FBZZ_GRAPHICS_API ResourceSubmitOutcome TrySubmitPendingCommands(EarlySubmitKind kind);

    /// @brief 実行中の同期がなく描画スレッドが空のときだけ、読み取り境界の番号を得る。待たない。
    /// @param[out] submission 最後に送信したパケットの番号。
    /// @param[out] revision バッファー読み取りの版。
    /// @return 観測できたら true。生産側スレッド以外・描画スレッド上・競合時は false。
    FBZZ_GRAPHICS_API bool TryObserveIdleReadBoundary(uint64_t& submission, uint64_t& revision);

    /// @brief 頂点バッファーの状態が安定している間だけ read を呼ぶ。条件が揃わなければ待たずに false。
    FBZZ_GRAPHICS_API bool TryWithStableBufferStates(void (*read)(void*), void* context);

    /// @brief 描画スレッドが止まっている間に、operation を記録側で実行する。処理中のパケットがあれば、終わるまで待つ。
    /// @param[in] operation 描画スレッドも引く表 (資源のプールなど) の書き換え。戻るまでの間、新しいパケットは渡らない。
    /// @note 積んだだけの命令は流さない。operation の後で、書き換えた表を見て実行される。
    /// @pre 描画スレッド自身から呼ばないこと。
    FBZZ_GRAPHICS_API void RunWhileWorkerIsIdle(util::FunctionRef<void()> operation);

    /// @brief 渡したパケットがすべて終わっているか。待たない。
    /// @pre 描画スレッド自身から呼ばないこと。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsWorkerIdle();

    /// @brief 描画スレッドで workerTeardown を実行し、描画スレッドを止める。2 回目以降は何もしない。
    /// @param[in] workerTeardown 描画スレッドで行う実デバイスの終了処理。
    /// @note 順序: CPU フレーム待ち → workerTeardown を同期実行 → スレッド停止 → 計測出力 → 終了済みの印。
    FBZZ_GRAPHICS_API void Shutdown(std::function<void()> workerTeardown);

    /// @brief 呼び出しが描画スレッド上か。
    bool IsRenderThread() const { return m_thread.IsCurrentThread(); }
    /// @brief 完了待ちの間に呼ぶポンプを設定する。起動時に生産側が設定する。
    void SetWaitPump(void (*pump)())
    {
        m_waitPump = pump;
        m_thread.SetWaitPump(pump);
    }
    /// @brief BeginCpuFrame で受けたアプリケーション側のフレーム番号。生産側スレッドから読む。
    uint64_t ApplicationSerial() const { return m_applicationSerial; }

private:
    /// @brief Record の実体。置いた命令をコマンド列へ積む。CPU フレームが閉じていれば同期で実行する。
    FBZZ_GRAPHICS_API void RecordCommand(RenderCommand command, bool cpuShadowTransfer,
        OpaqueQueueOrigin opaqueOrigin, VertexBufferAccess bufferAccess);
    void ExecuteAndWait(util::FunctionRef<void()> operation);
    /// @brief パケットを渡す順番の守り方。
    enum class PacketOrder : uint8_t {
        AFTER_COMPLETION, ///< 前のパケットの完了を待ってから渡す。
        BEHIND_SAME_FRAME ///< 同じフレームのパケットの後ろへ、完了を待たずに並べる。
    };
    bool SubmitCommands(PacketOrder order);
    void WaitForSubmissionSlot();
    void WaitForFrameBegin();
    void Flush();

    /// @note 宣言順により worker の Stop/join が storage 破棄より先になる。
    CommandStoragePool m_commandStorage; ///< 送信済みコマンド列の容量を再利用する。
    std::mutex m_frameBeginMutex; ///< m_begunSerial を守る。
    std::condition_variable m_frameBegun; ///< 開始処理が終わったことを、待っている生産側へ知らせる。
    uint64_t m_begunSerial = 0; ///< 描画スレッドで終わった、最後の開始処理の番号。
    RenderThread m_thread; ///< コマンド列を実行する描画スレッド。
    CommandList m_commands; ///< 未送信のコマンド列。m_commandsMutex で守る。
    CommandList m_frameTailOperations; ///< EndCpuFrame まで同期操作へ渡さない遅延命令。
    uint64_t m_applicationSerial = 0; ///< BeginCpuFrame で受けたアプリケーション側のフレーム番号。
    uint64_t m_submissionSerial = 0; ///< 最後に送信したパケットの番号。
    uint64_t m_frameBeginSerial = 0; ///< 最後に積んだ開始処理の番号。フレーム番号は巻き戻ることがあるので、別に数える。
    void (*m_waitPump)() = nullptr; ///< 待っている間に呼ぶポンプ。
    std::atomic<uint64_t> m_bufferReadRevision{0}; ///< 呼び出しのたびに進む、バッファー読み取りの版。
    const std::thread::id m_producerThread = std::this_thread::get_id(); ///< 生産側スレッド。
    bool m_cpuFrameOpen = false; ///< BeginCpuFrame から EndCpuFrame までの間か。
    bool m_framePacketSent = false; ///< 開いている CPU フレームのパケットを渡したか。渡していれば、前のフレームの分は完了している。m_commandsMutex で守る。
    bool m_resourceUpdatesOnly = true; ///< 未送信のコマンドが CPU 影転送だけか。
    bool m_pendingBufferMutation = false; ///< 未送信のパケットが頂点バッファーを変更し得るか。
    uint64_t m_bufferMutationSerial = 0; ///< 頂点バッファーを変更し得る最新の送信番号。
    uint64_t m_skinningReadAheadSerial = 0; ///< 早期送信したスキニングのパケット番号。
    bool m_synchronousActive = false; ///< 同期処理の実行中か。
    bool m_shutdown = false; ///< Shutdown 済みか。
    std::mutex m_commandsMutex; ///< コマンド列と送信状態を守る。
    std::recursive_mutex m_executionMutex; ///< 同期と送信の順序を守る。
};

} // namespace fbzz::renderer
