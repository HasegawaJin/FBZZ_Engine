/// @file    GpuValidation.cpp
/// @brief   GpuValidation の実装 (DXGI デバッグインターフェース越しの生存オブジェクト集計)。
/// @author  Hasegawa Jin
/// @date    2026-09-02
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d12sdklayers.h>
#include <cstddef>
#include <vector>
#include <d3d12.h>
#include <atomic>
#include "GpuValidation.hpp"

#if defined(FBZZ_GPU_VALIDATION)
/// @note DXGIGetDebugInterface1 は dxgi1_3.h、IDXGIDebug1 と RLO フラグは dxgidebug.h にある。
#include <dxgi1_3.h>
#include <dxgidebug.h>
#include <wrl/client.h>
#endif

namespace fbzz::renderer::gpuvalidation {
namespace {
// 検証レイヤー (D3D12 Debug Layer: API の誤用を検出して教えてくれる開発用の仕組み) が実際に有効化できたかを覚えておく旗。
// 複数スレッドから読まれるため atomic にしている。
std::atomic<bool> g_validationActive{false};
}

// 利用者が環境変数 FBZZ_GPU_VALIDATION=1 で「検証レイヤーを必ず使いたい」と明示したかを返す。
// 明示されたのに使えない場合はエラーにするために、通常の既定値 (IsEnabled) とは別に判定する。
bool IsExplicitlyRequested()
{
    // 環境変数は起動中に変わらないので、最初の 1 回だけ読んで使い回す。
    static const bool required = [] {
        wchar_t value[8]{};
        // 長さがちょうど 1 で値が '1' のときだけ明示要求とみなす (未設定や '0' は要求なし)。
        const DWORD length = GetEnvironmentVariableW(L"FBZZ_GPU_VALIDATION", value, 8);
        return length == 1 && value[0] == L'1';
    }();
    return required;
}

// 検証レイヤーが実際に有効になっているかを返す。InitializeD3D12 が成功してから true になる。
bool IsActive()
{
    return g_validationActive.load(std::memory_order_acquire);
}

// D3D12 のデバイスを作る前に呼び、検証レイヤーを有効化する。
// デバッグレイヤーはデバイス作成より前に EnableDebugLayer を呼ばないと効かないため、起動の早い段階で 1 回だけ実行する。
// 戻り値が false のときは「明示要求されたのに有効化できなかった」ことを表す。
bool InitializeD3D12()
{
    // 関数ローカル static は C++ の同期済み初期化で再生成・複数 context でも一度だけ実行される。
    static const bool success = [] {
        // どちらでもなければ検証は不要なので、何もせず成功として戻る。
        if (!IsEnabled() && !IsExplicitlyRequested()) {
            return true;
        }
#if defined(FBZZ_GPU_VALIDATION)
        // @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12sdklayers/nn-d3d12sdklayers-id3d12debug ID3D12Debug
        // ID3D12Debug はデバッグレイヤーを操作するためのインターフェース。取得できれば検証レイヤーを使える環境 (Graphics Tools が入っている) と分かる。
        Microsoft::WRL::ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
            // デバッグレイヤーを有効化する。以降に作るデバイスで、リソース状態の誤りや不正な引数などがデバッガー出力に警告として出るようになる。
            debug->EnableDebugLayer();
            g_validationActive.store(true, std::memory_order_release);
            FBZZ_LOG_INFO("GpuValidation: D3D12 debug layer active; GPU-based validation disabled");
            return true;
        }
#endif
        // ここへ来たのは検証レイヤーを有効化できなかったとき。明示要求されていたなら黙って続けず失敗として知らせる。
        if (IsExplicitlyRequested()) {
            FBZZ_LOG_ERROR("GpuValidation: FBZZ_GPU_VALIDATION=1 requires compiled validation support and matching SDK layers / Windows Graphics Tools");
            return false;
        }
        // 明示要求がなければ、検証なしで描画を続ける (既定値は「あれば使う」程度の扱い)。
        FBZZ_LOG_WARN("GpuValidation: default validation unavailable; rendering continues with validation inactive");
        return true;
    }();
    return success;
}

// 検証レイヤーが溜めたメッセージを全部ログへ出して、キューを空にする。
// メッセージは ID3D12InfoQueue に蓄積されるので、フレームの区切りなどで定期的に呼ばないとたまり続ける。
void DrainStoredMessages(ID3D12InfoQueue& queue, const char* tag)
{
    // 溜まっている件数を調べる。0 件なら出力するものがないので、キューを空にして戻る。
    const std::uint64_t count = queue.GetNumStoredMessages();
    if (count == 0) {
        queue.ClearStoredMessages();
        return;
    }

    FBZZ_LOG_WARN("%s: %llu validation layer message(s)", tag,
                  static_cast<unsigned long long>(count));

    // メッセージ本体は長さが可変の構造体なので、一度長さを問い合わせてからバッファーを確保して取り出す。
    // max_align_t の配列にしているのは、D3D12_MESSAGE を置くのに必要なアラインメントを満たすため。
    std::vector<std::max_align_t> buffer;
    for (std::uint64_t i = 0; i < count; ++i) {
        SIZE_T length = 0;
        // 1 回目の GetMessage は nullptr を渡して、必要なバイト数だけを受け取る。
        if (FAILED(queue.GetMessage(i, nullptr, &length)) || length == 0) {
            continue;
        }
        buffer.resize((length + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
        auto* message = static_cast<D3D12_MESSAGE*>(static_cast<void*>(buffer.data()));
        // 2 回目で実際の内容を受け取る。
        if (FAILED(queue.GetMessage(i, message, &length))) {
            continue;
        }

        FBZZ_LOG_WARN("  [%s] (id=%d) %s",
                      SeverityName(static_cast<int>(message->Severity)),
                      static_cast<int>(message->ID),
                      message->pDescription != nullptr ? message->pDescription : "(no description)");
    }
    // 出力済みのメッセージを捨てる。次回の呼び出しで同じものを二重に出さないため。
    queue.ClearStoredMessages();
}


// この構成で検証レイヤーを使うかどうかの既定値を決める。
// ビルドに検証コードが入っていなければ常に false。入っていれば環境変数 FBZZ_GPU_VALIDATION の値 (0 以外なら有効) を優先し、無ければ kDefaultOn に従う。
bool IsEnabled()
{
    if constexpr (!kBuiltIn) {
        return false;
    } else {
        // 起動中に変わるものではないので 1 回だけ読む。
        static const bool enabled = [] {
            wchar_t value[8]{};
            const DWORD length = GetEnvironmentVariableW(L"FBZZ_GPU_VALIDATION", value, 8);
            // 環境変数があれば (長さ 1〜7 の文字列) 利用者の指定として扱い、先頭が '0' なら無効、それ以外なら有効にする。
            const bool  hasOverride = (length > 0 && length < 8);
            const bool  on = hasOverride ? (value[0] != L'0') : kDefaultOn;

            if (on) {
                FBZZ_LOG_WARN("GpuValidation: enabling the D3D validation layer%s. "
                              "Every API call gets slower, so FPS will drop "
                              "(set FBZZ_GPU_VALIDATION=0 to turn it off)",
                              hasOverride ? " (FBZZ_GPU_VALIDATION=1)" : "");
            } else if (hasOverride) {
                FBZZ_LOG_INFO("GpuValidation: FBZZ_GPU_VALIDATION=0, so the validation layer is not enabled");
            } else {
                FBZZ_LOG_INFO("GpuValidation: the validation layer is disabled by default in this build "
                              "(set FBZZ_GPU_VALIDATION=1 to enable it)");
            }
            return on;
        }();
        return enabled;
    }
}

// 検証レイヤーがエラーを出したときに、デバッガーを止めてよいかを返す。
// デバッガーが付いていないのに止めると実行が止まったままになるため、付いているときだけ true にする。
bool ShouldBreakOnError()
{
    return IsActive() && IsDebuggerPresent() != FALSE;
}

// 終了時に、解放し忘れた DXGI/D3D12 オブジェクトの一覧をデバッガーの出力へ出す (リソースリークの調査用)。
// 検証レイヤーがビルドに入っていない構成では何もしない。
void ReportLiveObjects(const GUID& apiId, const char* label)
{
#if defined(FBZZ_GPU_VALIDATION)
    if (!IsActive()) {
        return;
    }

    // IDXGIDebug1 は DXGI/D3D の生存オブジェクトを列挙するためのデバッグ用インターフェース。取得できなければ一覧は出せない。
    Microsoft::WRL::ComPtr<IDXGIDebug1> dxgiDebug;
    if (FAILED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgiDebug)))) {
        FBZZ_LOG_WARN("GpuValidation: DXGIGetDebugInterface1 is unavailable (cannot report live objects)");
        return;
    }

    // DETAIL を付けると 1 件ごとに «誰が作ったか» まで出る。終了時の 1 回だけなので、
    // 内訳が要らない SUMMARY より «どのリソースが残ったか» が分かる方を採る。
    const auto flags = static_cast<DXGI_DEBUG_RLO_FLAGS>(
        DXGI_DEBUG_RLO_DETAIL | DXGI_DEBUG_RLO_IGNORE_INTERNAL);
    FBZZ_LOG_INFO("GpuValidation: reporting live COM objects (%s); output goes to the debugger output window",
                  label != nullptr ? label : "?");
    // apiId で指す API (DXGI や D3D12) の生存オブジェクトを出力する。
    dxgiDebug->ReportLiveObjects(apiId, flags);
#else
    (void)apiId;
    (void)label;
#endif
}

} // namespace fbzz::renderer::gpuvalidation
