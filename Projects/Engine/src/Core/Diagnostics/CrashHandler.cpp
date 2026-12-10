/// @file    CrashHandler.cpp
/// @brief   未処理例外でミニダンプとログの末尾を書き、次回起動時に知らせる。
/// @author  Hasegawa Jin
/// @date    2026-09-19
/// @see Docs/design/crash-report.md
#include "Engine/Core/Diagnostics/CrashHandler.hpp"
#include "CrashLogTail.hpp"
#include "Engine/Core/Platform/DeveloperMode.hpp"
#include <Core/Logger/ILogSink.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/StringUtils.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <DbgHelp.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>

namespace fbzz::core {
namespace {

using util::StringUtils;

/// このファイルの全体像: プロセスが落ちる瞬間 (未処理の例外・abort など) に、落ちたスレッド上のフックが呼ばれ、ミニダンプ (落ちた時点のメモリとスレッドの状態の記録) と report.txt を書いてプロセスを終える。
/// 落ちた瞬間のプロセスは壊れている可能性がある (ヒープが壊れている、ロックを持ったまま、スタックを使い切った、など)。
/// そのため落下時の経路はヒープ確保を避け、固定長の静的バッファーと Win32 API の直接呼び出しだけで書く。
/// スレッドの役割: 落ちたスレッド (どのスレッドでもよい) がフックを実行し、ダンプ書き出し用の別スレッドを作って終わるまで待つ。2 つ目以降に落ちたスレッドは眠って待つだけ。
constexpr size_t kCrashPathChars    = 1024;
constexpr size_t kCrashReasonBytes  = 256;
/// 書き出しスレッドのスタックサイズ。vsnprintf と DbgHelp が使う分だけあればよく、落ちたスレッドのスタックが枯れていても確保できる小ささにする。
constexpr DWORD  kCrashWriterStackBytes = 256 * 1024;
/// @note ローダーロックを持ったまま落ちると書き出しスレッドが始まらない。そのときは落ちたスレッドで書く。
/// 落ちたスレッドが書き出しスレッドの完了を待つ上限。ダンプが終わらないまま永遠に待つことを避ける。
constexpr DWORD  kCrashWriterTimeoutMs  = 30 * 1000;
/// @note スタックオーバーフロー後もスレッドを作れるだけのスタックを残す。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadstackguarantee SetThreadStackGuarantee
constexpr ULONG  kCrashStackGuaranteeBytes = 64 * 1024;
/// @brief SEH 例外ではない落ち方 (abort・purecall・不正引数・WriteReport) をダンプの例外ストリームに載せるときのコード。
constexpr DWORD  kCrashSoftwareCode = 0xE046425Au;
/// @brief abort() と同じ終了コード。
constexpr UINT   kCrashAbortExitCode = 3;

/// @brief スタックと、スタックから指されるメモリまで。全メモリは含めず数 MB に収める。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/minidumpapiset/ne-minidumpapiset-minidump_type MINIDUMP_TYPE
/// ダンプに含める情報の種類 (フラグの OR)。IndirectlyReferencedMemory はスタック上のポインターが指す先を、ThreadInfo は各スレッドの状態を、UnloadedModules は解放済み DLL の記録を足す。
constexpr MINIDUMP_TYPE kCrashDumpType = static_cast<MINIDUMP_TYPE>(
    MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);

#ifdef FBZZ_ENGINE_VERSION_STRING
constexpr const char* kCrashEngineVersion = FBZZ_ENGINE_VERSION_STRING;
#else
constexpr const char* kCrashEngineVersion = "unknown";
#endif
#ifdef FBZZ_CMAKE_CONFIG
constexpr const char* kCrashBuildConfig = FBZZ_CMAKE_CONFIG;
#else
constexpr const char* kCrashBuildConfig = "unknown";
#endif

/// @brief 1 回の書き出しの入出力。落ちたときは静的領域のものを使い、落ちたスタックに置かない。
/// ダンプ書き出し 1 回分の入出力。落ちたスレッドが埋め、書き出しスレッドが読む。
/// 共有の仕方: 書き込みは (1) 落ちたスレッドが CreateThread の前に済ませる、(2) 書き出しスレッドが written を最後に書く、の順。
/// CreateThread より前の書き込みはスレッド開始に対して先に見えるので (スレッド作成が同期点になる)、書き出しスレッドは完全な内容を読める。
/// written は書き出しスレッドの終了を WaitForSingleObject で待ってから読むので、これも同期済み。
struct CrashRequest {
    EXCEPTION_POINTERS* exception = nullptr; ///< 落ちた例外の情報。例外が無い書き出しでは null。
    DWORD               threadId  = 0; ///< 落ちたスレッドの ID。
    char                reason[kCrashReasonBytes] = {}; ///< 空なら例外コードから «何が起きたか» を作る
    wchar_t             outDir[kCrashPathChars]   = {}; ///< 出力先ディレクトリ。
    std::atomic<bool>   claimed{false}; ///< 書く役を取る早い者勝ちの印。exchange(true) が false を返した 1 者だけが書く (不可分なので二重書きは起きない)。
    bool                written = false; ///< 書き出しが完了したか。
};

/// クラッシュ処理全体で共有する状態。静的に 1 個だけ持つ。Install / Uninstall はメインスレッドから呼ぶ前提で同期しておらず、落下フックから読むのは Install 後に変わらないパスと atomic だけ。
struct CrashState {
    bool     installed = false; ///< ハンドラーを設置済みか。
    wchar_t  savedDir[kCrashPathChars] = {}; ///< `<根>\Saved`
    wchar_t  crashDir[kCrashPathChars] = {}; ///< `<根>\Saved\Crashes`
    char     appName[128] = {}; ///< アプリケーション名。

    LPTOP_LEVEL_EXCEPTION_FILTER prevFilter   = nullptr; ///< 設置前の未処理例外フィルター。終了時に戻す。
    _invalid_parameter_handler   prevInvalid  = nullptr; ///< 設置前の不正引数ハンドラー。
    _purecall_handler            prevPurecall = nullptr; ///< 設置前の純粋仮想関数呼び出しハンドラー。
    _crt_signal_t                prevAbort    = SIG_DFL; ///< 設置前の abort シグナルハンドラー。
    unsigned int                 prevAbortBehavior = 0; ///< 設置前の abort の動作フラグ。

    std::atomic<bool> handling{false}; ///< すでに誰かが落下処理中かの印。最初に落ちたスレッドだけが処理を続け、2 つ目以降は眠る。一度立てたら戻さない。
    std::atomic<long> serial{0}; ///< ダンプのディレクトリ名の連番。同時に書き出しても別の名前になる。一意性だけ要り順序は要らない。
    CrashRequest      crashRequest; ///< 書き出し 1 回分の入出力。落ちたスタックに置かないよう状態へ持つ。
};

CrashState& GetCrashState()
{
    // 関数内 static で状態を 1 個作る。C++11 以降、初期化は最初の呼び出しのスレッドだけが行い他は終わるまで待つ。落下フックの時点で初めて作ると危険なので、Install で必ず先に呼んで作っておく。
    static CrashState state;
    return state;
}

CrashLogTail& GetCrashLogTail()
{
    // 直近のログ行を溜めるリングバッファー。ログ出力側 (全スレッド) が追記し、落下時の書き出しスレッドが読む。同期の方法は CrashLogTail 側にある。
    static CrashLogTail tail;
    return tail;
}

void CrashWrite(HANDLE file, const char* text, size_t length)
{
    // ファイルへ生のバイト列を書く。ヒープを使わない Win32 の WriteFile を直接呼ぶ (落下時は malloc が使えるとは限らないため)。失敗は無視する (ここで失敗しても、できることが無い)。
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
}

void CrashPrintf(HANDLE file, const char* fmt, ...)
{
    // 書式付きで書く。2048 バイトのスタック上のバッファーに整形してから CrashWrite へ渡す。vsnprintf は切り詰めた場合でも元の長さを返すので、バッファーの大きさで切る。
    char buffer[2048];
    va_list args;
    va_start(args, fmt);
    const int length = vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (length > 0) {
        CrashWrite(file, buffer, std::min(static_cast<size_t>(length), sizeof(buffer) - 1));
    }
}

/// @see https://learn.microsoft.com/en-us/windows/win32/debug/getexceptioncode GetExceptionCode (例外コードの一覧)
const char* CrashExceptionName(DWORD code)
{
    // 例外コード → 読める名前。SEH (Windows の構造化例外) のコードは数値なので、report.txt を読んだ人が分かるように文字列にする。
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
        return "EXCEPTION_ACCESS_VIOLATION";
    case EXCEPTION_STACK_OVERFLOW:
        return "EXCEPTION_STACK_OVERFLOW";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
        return "EXCEPTION_INT_DIVIDE_BY_ZERO";
    case EXCEPTION_INT_OVERFLOW:
        return "EXCEPTION_INT_OVERFLOW";
    case EXCEPTION_ILLEGAL_INSTRUCTION:
        return "EXCEPTION_ILLEGAL_INSTRUCTION";
    case EXCEPTION_PRIV_INSTRUCTION:
        return "EXCEPTION_PRIV_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR:
        return "EXCEPTION_IN_PAGE_ERROR";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_DATATYPE_MISALIGNMENT:
        return "EXCEPTION_DATATYPE_MISALIGNMENT";
    case EXCEPTION_BREAKPOINT:
        return "EXCEPTION_BREAKPOINT";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_FLT_INVALID_OPERATION:
        return "EXCEPTION_FLT_INVALID_OPERATION";
    case EXCEPTION_FLT_OVERFLOW:
        return "EXCEPTION_FLT_OVERFLOW";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION:
        return "EXCEPTION_NONCONTINUABLE_EXCEPTION";
    case 0xC0000374u:
        return "STATUS_HEAP_CORRUPTION";
    case 0xE06D7363u:
        return "C++ exception";
    default:
        return "unknown exception";
    }
}

/// @brief アドレスを `モジュール名+オフセット` で書く。PDB と突き合わせれば行が分かる。
void CrashDescribeAddress(const void* address, char* out, size_t capacity)
{
    // アドレスがどの DLL / EXE の中かを調べ、「名前+オフセット」に整形する。落下時は DbgHelp の記号解決 (重く、ロックを取る) を使わず、軽い Win32 API だけで済ませる。
    HMODULE module = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    wchar_t modulePath[MAX_PATH] = {};
    // UNCHANGED_REFCOUNT: モジュールの参照カウントを増やさない (増やすと解放が止まる)。どのモジュールにも属さないアドレス (壊れたポインターなど) は生のアドレスで書く。
    if (!GetModuleHandleExW(flags, static_cast<LPCWSTR>(address), &module) || !module
        || GetModuleFileNameW(module, modulePath, MAX_PATH) == 0) {
        snprintf(out, capacity, "0x%016llX", static_cast<unsigned long long>(std::bit_cast<uintptr_t>(address)));
        return;
    }
    const wchar_t* slash = std::wcsrchr(modulePath, L'\\');
    const wchar_t* name  = slash ? slash + 1 : modulePath;
    char nameUtf8[MAX_PATH * 3] = {};
    WideCharToMultiByte(CP_UTF8, 0, name, -1, nameUtf8, static_cast<int>(sizeof(nameUtf8)), nullptr, nullptr);
    // モジュールのハンドルはロードされたベースアドレスと同じ値なので、引くとモジュール内のオフセット (RVA) になる。PDB と突き合わせて行を特定する。
    const uintptr_t offset = std::bit_cast<uintptr_t>(address) - std::bit_cast<uintptr_t>(module);
    snprintf(out, capacity, "%s+0x%llX", nameUtf8, static_cast<unsigned long long>(offset));
}

/// @brief «何が起きたか» の 1 行。report.txt の `what:` と次回起動時の通知に使う。
void CrashDescribeWhat(const CrashRequest& request, char* out, size_t capacity)
{
    // 「何が起きたか」の 1 行を作る。reason が指定されていればそれを使い (abort など)、無ければ例外コードと発生アドレスから作る。
    if (request.reason[0] != '\0') {
        snprintf(out, capacity, "%s", request.reason);
        return;
    }
    if (!request.exception || !request.exception->ExceptionRecord) {
        snprintf(out, capacity, "unknown");
        return;
    }
    const EXCEPTION_RECORD& record = *request.exception->ExceptionRecord;
    char where[MAX_PATH * 3 + 32] = {};
    CrashDescribeAddress(record.ExceptionAddress, where, sizeof(where));
    snprintf(out, capacity, "%s (0x%08lX) at %s",
             CrashExceptionName(record.ExceptionCode), record.ExceptionCode, where);
}

HANDLE CrashCreateFile(const wchar_t* dir, const wchar_t* name)
{
    // 出力先ディレクトリに新しいファイルを作る (既存なら上書き)。共有モード 0 で開くので、書いている間は他のプロセスが開けない。
    wchar_t path[kCrashPathChars + 32] = {};
    swprintf_s(path, L"%s\\%s", dir, name);
    return CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

/// @brief ダンプとレポートを書く。ヒープを使わない。
/// @note in-process の MiniDumpWriteDump は呼んだスレッドのスタックを正しく残せないので、別スレッドから呼ぶ。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/minidumpapiset/nf-minidumpapiset-minidumpwritedump MiniDumpWriteDump (Remarks)
void CrashWriteFiles(CrashRequest& request)
{
    // ダンプと report.txt を書き出す本体。呼ばれるスレッド: 書き出しスレッド (CrashWriterThread)、またはそれが始まらなかったときの落ちたスレッド。
    // 同時に実行されるのは 1 者だけ (CrashRequest::claimed が保証)。ヒープを使わないので、ヒープが壊れていても進める。
    // 共有するのは request (落ちたスレッドが埋めて待っている) と、ログ末尾のバッファー。
    CrashState& state = GetCrashState();

    SYSTEMTIME now = {};
    GetLocalTime(&now);
    // 連番を取る。最初の 1 件はディレクトリ名に番号を付けず、2 件目以降 (WriteReport の手動書き出しなど) は番号を付けて名前の衝突を避ける。
    const long serial = ++state.serial;
    const DWORD pid = GetCurrentProcessId();
    if (serial == 1) {
        swprintf_s(request.outDir, L"%s\\%04u-%02u-%02u_%02u-%02u-%02u_%lu", state.crashDir,
                   now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, pid);
    } else {
        swprintf_s(request.outDir, L"%s\\%04u-%02u-%02u_%02u-%02u-%02u_%lu_%ld", state.crashDir,
                   now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, pid, serial);
    }
    // 親から順にディレクトリを作る。すでにあるときの失敗は無視してよい。最後の outDir だけ、ALREADY_EXISTS 以外のエラーなら書き出しを諦める。
    CreateDirectoryW(state.savedDir, nullptr);
    CreateDirectoryW(state.crashDir, nullptr);
    if (!CreateDirectoryW(request.outDir, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return;
    }

    bool dumpWritten = false;
    DWORD dumpError = 0;
    const HANDLE dump = CrashCreateFile(request.outDir, L"crash.dmp");
    if (dump != INVALID_HANDLE_VALUE) {
        // ダンプへ例外の情報を添える。ThreadId は「落ちたスレッド」の ID で、いま動いている書き出しスレッドの ID ではない。ClientPointers が FALSE なのは、例外ポインターが同じプロセス内のアドレスだから。
        // MiniDumpWriteDump は呼んだスレッド以外の全スレッドを一時停止して記録する。落ちたスレッドは待機中なので、そのスタックが正しく残る。
        MINIDUMP_EXCEPTION_INFORMATION exceptionInfo = {};
        exceptionInfo.ThreadId          = request.threadId;
        exceptionInfo.ExceptionPointers = request.exception;
        exceptionInfo.ClientPointers    = FALSE;
        // 例外が無い (手動のレポートなど) ときは例外情報を渡さない。
        dumpWritten = MiniDumpWriteDump(GetCurrentProcess(), pid, dump, kCrashDumpType,
                                        request.exception ? &exceptionInfo : nullptr, nullptr, nullptr) != FALSE;
        if (!dumpWritten) {
            dumpError = GetLastError();
        }
        CloseHandle(dump);
    } else {
        dumpError = GetLastError();
    }

    // ダンプの後にテキストのレポートを書く。ダンプに失敗しても、原因 (dumpError) を report に残せるよう、レポートは必ず書く。
    const HANDLE report = CrashCreateFile(request.outDir, L"report.txt");
    if (report == INVALID_HANDLE_VALUE) {
        return;
    }

    // スタック上の固定バッファー。理由 256 バイトに、モジュール名とオフセットが入る余白を足してある。
    char what[kCrashReasonBytes + MAX_PATH * 3 + 64] = {};
    CrashDescribeWhat(request, what, sizeof(what));

    char commandLine[4096] = {};
    WideCharToMultiByte(CP_UTF8, 0, GetCommandLineW(), -1, commandLine, static_cast<int>(sizeof(commandLine)), nullptr, nullptr);

    CrashPrintf(report, "FBZZ crash report\r\n");
    CrashPrintf(report, "app:     %s\r\n", state.appName);
    CrashPrintf(report, "time:    %04u-%02u-%02u %02u:%02u:%02u\r\n",
                now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    CrashPrintf(report, "engine:  %s (%s)\r\n", kCrashEngineVersion, kCrashBuildConfig);
    CrashPrintf(report, "what:    %s\r\n", what);
    if (request.exception && request.exception->ExceptionRecord) {
        const EXCEPTION_RECORD& record = *request.exception->ExceptionRecord;
        // アクセス違反の ExceptionInformation は [0] = 0 読み / 1 書き / 8 DEP、[1] = 触ったアドレス。
        /// @see https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record EXCEPTION_RECORD
        if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2) {
            const ULONG_PTR kind = record.ExceptionInformation[0];
            const char* verb = kind == 0 ? "read from" : kind == 1 ? "write to" : kind == 8 ? "execute at" : "access";
            CrashPrintf(report, "detail:  %s 0x%016llX\r\n", verb,
                        static_cast<unsigned long long>(record.ExceptionInformation[1]));
        }
    }
    CrashPrintf(report, "thread:  %lu\r\n", request.threadId);
    CrashPrintf(report, "command: %s\r\n", commandLine);
    if (dumpWritten) {
        CrashPrintf(report, "dump:    crash.dmp\r\n");
    }
    else {
        CrashPrintf(report, "dump:    failed (error %lu)\r\n", dumpError);
    }

    // ログの末尾を古い順に書く。ログ側が別スレッドで追記し続けていても、CrashLogTail が固定長のバッファーを使うので、ここでヒープ確保やロック待ちは起きない (詳細は CrashLogTail.hpp)。
    CrashPrintf(report, "\r\n--- log (oldest first, last %u lines) ---\r\n", static_cast<unsigned>(CrashLogTail::LINE_COUNT));
    GetCrashLogTail().ForEachLine([report](const char* line) {
        CrashWrite(report, line, std::strlen(line));
        CrashWrite(report, "\r\n", 2);
    });
    CloseHandle(report);
    // 書き終えた印。WriteReport はスレッドの終了を待ってからこれを読むので、書き込みは先に見えている。
    request.written = true;
}

DWORD WINAPI CrashWriterThread(LPVOID param)
{
    // 書き出しスレッドの入口。claimed を取れたとき (落ちたスレッドより先に動けたとき) だけ書く。取れなければ、落ちたスレッド側がすでに書いているので何もしない。
    CrashRequest& request = *static_cast<CrashRequest*>(param);
    if (!request.claimed.exchange(true)) {
        CrashWriteFiles(request);
    }
    return 0;
}

/// @brief 別スレッドで書き、終わるまで待つ。スレッドが始まらなければ呼んだスレッドで書く。
void CrashRunWriter(CrashRequest& request, DWORD timeoutMs)
{
    // 別スレッドで書き、終わるまで待つ。呼ばれるスレッド: 落ちたスレッド、または WriteReport を呼んだスレッド。
    // 別スレッドにするのは、ダンプを書く API が自分のスレッドのスタックを正しく保存できないため。落ちたスレッドは WaitForSingleObject で眠って待ち、書き出しスレッドが終了するとハンドルが signaled になって起きる。
    // ローダーロックなどで書き出しスレッドが始まらず、待ちがタイムアウトした場合も、claimed を取れれば呼んだスレッドで書く。
    // スレッドに &request を渡す。request の寿命は呼び出し側が保証し、待ち終えるまで破棄しない (WriteReport は INFINITE で待つ)。
    // claimed の exchange は既定の seq_cst。落下時に 1 回しか通らない処理で、速度より「どの順序でも 2 者が同時に書かない」ことの分かりやすさを優先する。
    const HANDLE thread = CreateThread(nullptr, kCrashWriterStackBytes, &CrashWriterThread, &request, 0, nullptr);
    if (thread) {
        WaitForSingleObject(thread, timeoutMs);
        CloseHandle(thread);
    }
    // 書き出しスレッドが始まらなかった、または間に合わなかったときの保険。claimed は 1 者しか取れないので、書き出しスレッドが書いている最中なら、ここでは何もしない。
    if (!request.claimed.exchange(true)) {
        CrashWriteFiles(request);
    }
}

/// @brief 呼んだ地点の CONTEXT を例外レコードに包む。ダンプを開くとこの地点で止まって見える。
/// abort などの「例外ではない落ち方」では、落ちた地点の CPU の状態 (CONTEXT) が無い。RtlCaptureContext で自分で取り、例外レコードで包む。
struct CrashCapturedContext {
    CONTEXT            context = {}; ///< 呼んだ地点のスレッドコンテキスト。
    EXCEPTION_RECORD   record  = {}; ///< 例外レコード。
    EXCEPTION_POINTERS pointers = {}; ///< context と record を束ねた例外ポインター。

    void Capture()
    {
        RtlCaptureContext(&context);
        record.ExceptionCode = kCrashSoftwareCode;
#ifdef _M_X64
        record.ExceptionAddress = std::bit_cast<PVOID>(static_cast<uintptr_t>(context.Rip));
#endif
        pointers.ExceptionRecord = &record;
        pointers.ContextRecord   = &context;
    }
};

/// @brief 1 つ目の落ちたスレッドだけが書き、終わったらプロセスを終える。2 つ目以降は終わるまで眠らせる。
[[noreturn]] void CrashHandleFatal(EXCEPTION_POINTERS* exception, const char* reason, UINT exitCode)
{
    // 致命的な落ち方の共通の入口。呼ばれるスレッド: 落ちたスレッド (どれでもよい)。
    // 1 つ目のスレッドだけが request を埋めて書き出し、TerminateProcess で終える。2 つ目以降は書き出しの完了 = プロセス終了まで眠る。
    // exit ではなく TerminateProcess にするのは、他のスレッドや静的デストラクターの後始末を走らせない (壊れた状態で動かさない) ため。
    CrashState& state = GetCrashState();
    // すでに誰かが処理中なら、自分は何もせず眠る。プロセスが終わるときに一緒に消える。
    if (state.handling.exchange(true)) {
        for (;;) {
            Sleep(INFINITE);
        }
    }
    // 落ちたスレッドのスタックは壊れている可能性があるので、request は静的領域のものを使う。1 つ目のスレッドだけがここへ来るので、書き込みは重ならない。
    CrashRequest& request = state.crashRequest;
    request.exception = exception;
    request.threadId  = GetCurrentThreadId();
    if (reason) {
        strncpy_s(request.reason, reason, _TRUNCATE);
    }
    CrashRunWriter(request, kCrashWriterTimeoutMs);
    TerminateProcess(GetCurrentProcess(), exitCode);
    for (;;) {
        Sleep(INFINITE);
    }
}

/// @see https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter SetUnhandledExceptionFilter
LONG WINAPI CrashUnhandledFilter(EXCEPTION_POINTERS* exception)
{
    // SEH の未処理例外フィルター。OS が落ちたスレッド上で呼ぶ。戻ってこない (CrashHandleFatal が noreturn) ので、戻り値は形だけ。終了コードは例外コードにして、親プロセスから落ち方が分かるようにする。
    CrashHandleFatal(exception, nullptr, exception && exception->ExceptionRecord
                                             ? exception->ExceptionRecord->ExceptionCode
                                             : kCrashAbortExitCode);
}

/// @note この 3 つは CRT が既定で WER を直接呼び、SetUnhandledExceptionFilter を通らない。
[[noreturn]] void CrashHandleSoftware(const char* reason)
{
    // 例外を伴わない落ち方 (abort・純粋仮想関数・不正引数) の入口。呼ばれるスレッド: 落ちたスレッド。
    // CRT は SEH 経由でなく直接 WER (Windows エラー報告) へ渡すので、フィルターに来ない。そこで専用ハンドラーを差して、ここへ集める。
    // static にするのは、落ちたスレッドのスタックが危ない場合でも、書き出しスレッドが読むまで生きているため。
    // 複数のスレッドが同時にここへ来ると、CrashHandleFatal の handling で弾かれるのは Capture の後になる。
    // そのままだと、後から来たスレッドが static の captured を上書きし、先に来たスレッドの書き出しが読むコンテキストが、別のスレッドのものや書きかけの値になる。
    // そこで Capture の前に専用の印 (s_capturing) で排他を取る。exchange は「読んで true を書く」を 1 命令で行うので、同時に呼んでも最初の 1 スレッドだけが false を受け取る。
    // 2 つ目以降は CrashHandleFatal と同じく、プロセスが終わるまで眠る (先のスレッドが書き出して TerminateProcess で終わらせる)。
    // 順序指定は既定の seq_cst。落下処理は 1 回きりで性能は関係なく、他に受け渡すデータも無い (排他の勝者だけが captured を書く) ので、最も単純な指定にしている。
    static std::atomic<bool> s_capturing{false};
    if (s_capturing.exchange(true)) {
        for (;;) {
            Sleep(INFINITE);
        }
    }
    static CrashCapturedContext captured;
    captured.Capture();
    CrashHandleFatal(&captured.pointers, reason, kCrashAbortExitCode);
}

/// @see https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/signal signal
void __cdecl CrashOnAbort(int)
{
    // std::abort() が送る SIGABRT のハンドラー。
    CrashHandleSoftware("abort()");
}

/// @see https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/get-purecall-handler-set-purecall-handler _set_purecall_handler
void __cdecl CrashOnPurecall()
{
    // 純粋仮想関数が呼ばれたときのハンドラー。
    CrashHandleSoftware("pure virtual function call");
}

/// @see https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/set-invalid-parameter-handler-set-thread-local-invalid-parameter-handler _set_invalid_parameter_handler
void __cdecl CrashOnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t)
{
    // CRT 関数へ不正な引数が渡されたときのハンドラー (引数の詳細は使わず、理由だけ残す)。
    CrashHandleSoftware("invalid parameter passed to a CRT function");
}

/// @name わざと落とす
/// @note 最適化で消されないよう、どれも volatile か noinline を通す。

__declspec(noinline) void CrashTriggerStackOverflow(volatile unsigned depth)
{
    // スタックを使い切って EXCEPTION_STACK_OVERFLOW を起こす。1 フレームで 4 KB 使い、再帰を最適化で消されないように volatile を通す。
    volatile char frame[4096];
    frame[0] = static_cast<char>(depth);
    // 終わらない再帰に見せない (C4717) ための番兵。実際には届かない。
    if (depth == 0xFFFFFFFFu) {
        return;
    }
    CrashTriggerStackOverflow(depth + 1);
    frame[1] = frame[0];
}

/// @brief 構築中の基底から純粋仮想関数を呼ぶと、vtable が基底のものなので _purecall へ落ちる。
/// コンストラクターの中では派生側の vtable がまだ無く、基底の vtable で動く。そこから純粋仮想関数を呼ぶと _purecall が呼ばれる。
struct CrashPureCallBase {
    CrashPureCallBase() { CallPure(); }
    virtual ~CrashPureCallBase() = default;
    virtual void Pure() = 0;
    __declspec(noinline) void CallPure() { Pure(); }
};

struct CrashPureCallDerived final : CrashPureCallBase {
    void Pure() override {}
};

std::string CrashReadSummary(const std::filesystem::path& report)
{
    // report.txt から「what:」の行だけを読み、次回起動時の通知に使う 1 行を返す。通常のスレッド (起動処理) で動き、落下とは無関係。
    std::ifstream in(report);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("what:", 0) != 0) {
            continue;
        }
        line.erase(0, 5);
        // 前後を同じ集合で削り、空白だけの値で npos から巨大な長さを算出することを避ける。
        const size_t begin = line.find_first_not_of(" \r");
        const size_t end   = line.find_last_not_of(" \r");
        if (begin == std::string::npos) {
            return {};
        }
        return line.substr(begin, end - begin + 1);
    }
    return {};
}

}

bool CrashHandler::Install(const std::filesystem::path& root, std::string_view appName)
{
    // 落下ハンドラーを設置する。呼ばれるスレッド: メインスレッド (起動時に 1 回)。
    // 先にパスと状態を作り (落下フックが読むのはこれらだけ)、その後で各フックを差す。フックを先に差すと、状態が未初期化のまま落ちる窓ができるため。
    CrashState& state = GetCrashState();

    const std::filesystem::path saved   = root / L"Saved";
    const std::filesystem::path crashes = saved / L"Crashes";
    // パスは固定長のバッファーへコピーするので、収まらなければ無効にする (落下時に動的確保をしないための制約)。
    if (crashes.native().size() + 64 >= kCrashPathChars) {
        FBZZ_LOG_WARN("CrashHandler: disabled because the path is too long: %s", StringUtils::PathToUtf8(crashes).c_str());
        return false;
    }
    wcsncpy_s(state.savedDir, saved.c_str(), _TRUNCATE);
    wcsncpy_s(state.crashDir, crashes.c_str(), _TRUNCATE);
    strncpy_s(state.appName, std::string(appName).c_str(), _TRUNCATE);

    // 2 回目以降の Install は出力先とアプリ名の更新だけして、フックの二重登録はしない (二重にすると、prev* に自分自身を保存して Uninstall で戻せなくなる)。
    if (state.installed) {
        return true;
    }

    // ログの流れを CrashLogTail にも流し、直近の行を保持させる。
    Logger::AddSink(&GetCrashLogTail());
    state.prevFilter      = SetUnhandledExceptionFilter(&CrashUnhandledFilter);
    state.prevInvalid       = _set_invalid_parameter_handler(&CrashOnInvalidParameter);
    state.prevPurecall      = _set_purecall_handler(&CrashOnPurecall);
    state.prevAbort         = signal(SIGABRT, &CrashOnAbort);
    // _CALL_REPORTFAULT が立っていると abort() が SIGABRT より先に WER へ渡してしまう。
    state.prevAbortBehavior = _set_abort_behavior(0, _CALL_REPORTFAULT);

    // 呼んだスレッド (メインスレッド) のスタックに「オーバーフロー後も使える余白」を確保する。他のスレッドには効かないので、そのスレッドがオーバーフローしたときは書き出しスレッドを作れない可能性がある。
    ULONG guarantee = kCrashStackGuaranteeBytes;
    SetThreadStackGuarantee(&guarantee);

    state.installed = true;
    return true;
}

void CrashHandler::Uninstall()
{
    // 設置前のハンドラーを戻す。呼ばれるスレッド: メインスレッド (終了時)。他のスレッドがログを出していても、RemoveSink が内部で同期する前提。実行中に別のスレッドが落ちるとフックが外れているため、通常のクラッシュ報告になる。
    CrashState& state = GetCrashState();
    if (!state.installed) {
        return;
    }

    SetUnhandledExceptionFilter(state.prevFilter);
    _set_invalid_parameter_handler(state.prevInvalid);
    _set_purecall_handler(state.prevPurecall);
    signal(SIGABRT, state.prevAbort == SIG_ERR ? SIG_DFL : state.prevAbort);
    _set_abort_behavior(state.prevAbortBehavior, _CALL_REPORTFAULT);
    Logger::RemoveSink(&GetCrashLogTail());
    GetCrashLogTail().Clear();
    state.installed = false;
}

bool CrashHandler::IsInstalled()
{
    // 設置済みか。installed は通常の bool でロックしていないので、Install / Uninstall と別のスレッドから呼ばない (呼ぶのはメインスレッド)。
    return GetCrashState().installed;
}

std::filesystem::path CrashHandler::WriteReport(std::string_view reason)
{
    // 落ちていないが同じ形式のレポートを書く (診断用)。呼ばれるスレッド: 任意だが、通常はメインスレッド。
    // 落下と同じく別スレッドでダンプを書くので、呼んだスレッドは終わるまで待つ。
    // request をヒープへ置くのは、待ち終えるまで必ず生きている (関数を抜けるときに破棄) ため。
    if (!IsInstalled()) {
        return {};
    }

    // 呼んだ地点の CPU の状態を取る。ダンプを開くと、この関数の呼び出し位置で止まって見える。
    CrashCapturedContext captured;
    captured.Capture();

    auto request = std::make_unique<CrashRequest>();
    request->exception = &captured.pointers;
    request->threadId  = GetCurrentThreadId();
    strncpy_s(request->reason, std::string(reason).c_str(), _TRUNCATE);
    // 落ちていないのでローダーロックの心配は無い。request を先に捨てないよう書き終わるまで待つ。
    CrashRunWriter(*request, INFINITE);
    if (!request->written) {
        return {};
    }
    return std::filesystem::path(request->outDir);
}

std::vector<CrashRecord> CrashHandler::FindUnreported(const std::filesystem::path& root)
{
    // まだ通知していないクラッシュの記録を新しい順に探す。起動時にメインスレッドが呼ぶ。「reported」というマーカーファイルが無いものが対象。
    std::vector<CrashRecord> records;
    std::error_code ec;
    const std::filesystem::path crashes = root / L"Saved" / L"Crashes";
    std::filesystem::directory_iterator it(crashes, ec);
    for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        const std::filesystem::path& dir = it->path();
        std::error_code entryError;
        if (!std::filesystem::is_regular_file(dir / L"report.txt", entryError)) {
            continue;
        }
        if (std::filesystem::exists(dir / L"reported", entryError)) {
            continue;
        }
        records.push_back({ dir, CrashReadSummary(dir / L"report.txt") });
    }
    std::sort(records.begin(), records.end(), [](const CrashRecord& a, const CrashRecord& b) {
        // ディレクトリ名は時刻で始まるので、名前の降順が新しい順。
        return a.directory.filename() > b.directory.filename();
    });
    return records;
}

void CrashHandler::MarkReported(const CrashRecord& record)
{
    // 通知済みのマーカー (空のファイル) を置く。以後 FindUnreported はこの記録を返さない。
    std::ofstream marker(record.directory / L"reported");
}

const std::vector<std::string>& CrashHandler::TriggerNames()
{
    // わざと落とす種類の名前一覧。CrashTrigger の並びと一致させる (添字で対応づけるため)。
    // CrashTrigger の並びと同じ順。
    static const std::vector<std::string> names = {
        "access_violation", "stack_overflow", "abort", "pure_call", "invalid_parameter", "report",
    };
    return names;
}

bool CrashHandler::ParseTrigger(std::string_view name, CrashTrigger& out)
{
    // 名前から CrashTrigger を引く。一致が無ければ false で、out は変えない。
    const std::vector<std::string>& names = TriggerNames();
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i] == name) {
            out = static_cast<CrashTrigger>(i);
            return true;
        }
    }
    return false;
}

bool CrashHandler::Trigger(CrashTrigger kind)
{
    // 開発者モードでだけ、わざとクラッシュを起こして、ハンドラーが動くかを確かめる。呼ばれるスレッド: 任意 (どのスレッドで落ちても同じ経路になるのを確かめるため)。本番ビルドで誤って落とさないよう、DeveloperMode が有効なときだけ許す。
    if (!DeveloperMode::IsEnabled() || !IsInstalled()) {
        FBZZ_LOG_WARN("CrashHandler: refused the deliberate crash because developer mode is off or the handler is not installed");
        return false;
    }
    FBZZ_LOG_WARN("CrashHandler: crashing deliberately (%s)", TriggerNames()[static_cast<size_t>(kind)].c_str());

    switch (kind) {
    // null への書き込みでアクセス違反を起こす。volatile で最適化に消されない。
    case CrashTrigger::AccessViolation: {
        volatile int* target = nullptr;
        *target = 1;
        break;
    }
    case CrashTrigger::StackOverflow:
        CrashTriggerStackOverflow(0);
        break;
    case CrashTrigger::Abort:
        std::abort();
    case CrashTrigger::PureCall: {
        CrashPureCallDerived derived;
        break;
    }
    case CrashTrigger::InvalidParameter: {
        char tooShort[2] = {};
        strcpy_s(tooShort, sizeof(tooShort), "does not fit");
        break;
    }
    // 落ちずに、レポートだけを書く経路の確認。
    case CrashTrigger::Report:
        return !WriteReport("developer mode: report test").empty();
    }
    return false;
}

size_t CrashHandler::NotifyUnreported(const std::filesystem::path& root, std::string_view appName, bool interactive)
{
    // 前回の異常終了を、ログと (対話モードなら) メッセージボックスで知らせる。呼ばれるスレッド: メインスレッド (起動時)。MessageBoxW はユーザーが閉じるまで戻らないので、他のスレッドに依存する処理を待たせないよう、起動の早い段階で呼ぶ。
    const std::vector<CrashRecord> records = FindUnreported(root);
    if (records.empty()) {
        return 0;
    }

    const CrashRecord& latest = records.front();
    const std::string app = std::string(appName);
    const std::string dir = StringUtils::PathToUtf8(latest.directory);
    FBZZ_LOG_WARN("CrashHandler: the previous run of %s ended abnormally (%zu records). Latest: %s (%s)",
                  app.c_str(), records.size(), latest.summary.c_str(), dir.c_str());
    if (!interactive) {
        return records.size();
    }

    std::string message = "The previous run of " + app + " ended abnormally.\n\n" + latest.summary + "\n\nRecorded at:\n" + dir;
    if (records.size() > 1) {
        message += "\n(and " + std::to_string(records.size() - 1) + " more)";
    }
    message += "\n\nOpen the folder?";

    const int answer = MessageBoxW(nullptr, StringUtils::ToWide(message).c_str(), StringUtils::ToWide(app).c_str(),
                                   MB_YESNO | MB_ICONWARNING | MB_SETFOREGROUND);
    if (answer == IDYES) {
        ShellExecuteW(nullptr, L"open", latest.directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    for (const CrashRecord& record : records) {
        MarkReported(record);
    }
    return records.size();
}

}
