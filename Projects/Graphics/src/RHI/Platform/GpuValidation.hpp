/// @file    GpuValidation.hpp
/// @brief   検証レイヤーを使うかの判定と、メッセージのログへの書式。
/// @author  Hasegawa Jin
/// @date    2026-09-02
/// @note メッセージは、起きた瞬間に DX12ValidationMessages がログへ出す。毎フレーム InfoQueue を読み出す方法は採らない。
/// @note       取り出しは 1 件ごとに 2 回の COM 呼び出しになり、Editor のように 1 フレームで 2 面描くところでは体感できるほど落ちる。
#pragma once
#include <Graphics/Api.hpp>

#include <Core/Logger/Logger.hpp>

#include <cstdint>
struct _GUID;
struct ID3D12InfoQueue;
namespace fbzz::renderer::gpuvalidation {

/// @note この構成に検証レイヤーのコードが入っているか (Debug / Development のみ)。
inline constexpr bool kBuiltIn =
#if defined(FBZZ_GPU_VALIDATION)
    true;
#else
    false;
#endif

/// @note 何も指定しないときに立てるか (Debug のみ true)。
inline constexpr bool kDefaultOn =
#if defined(FBZZ_GPU_VALIDATION_DEFAULT)
    true;
#else
    false;
#endif

/// @note 実際に立ち上げるか。環境変数 `FBZZ_GPU_VALIDATION` (0/1) が既定より優先される。
/// @note 環境変数で上書きできる理由: 検証レイヤーは常時 ON だと «遊べる速さ» と両立しないが、
/// @note       じわじわ漏れる類は Debug 速度では再現しない。Development (Release 相当の最適化) に
/// @note       1 を渡して追う日だけ立てられ、Debug で検証レイヤー自身を疑うときは 0 で外せる。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsEnabled();

/// @return 明示要求を満たせなければ false。既定 ON の失敗は警告で続行する。
/// @note 最初の D3D12 デバイス生成前に呼ぶ。プロセス中一度だけ検証設定を確定する。
/// @see https://learn.microsoft.com/windows/win32/api/d3d12sdklayers/nf-d3d12sdklayers-id3d12debug-enabledebuglayer
[[nodiscard]] FBZZ_GRAPHICS_API bool InitializeD3D12();
[[nodiscard]] FBZZ_GRAPHICS_API bool IsExplicitlyRequested();
[[nodiscard]] FBZZ_GRAPHICS_API bool IsActive();

/// @note 検証エラーでデバッガーへ落とすか。
/// @note デバッガー接続時だけに絞る理由: SetBreakOnSeverity はブレークポイント例外を投げるため、
/// @note       デバッガーが居ない実行 (エディターを直接起動した場合) では «原因不明のクラッシュ» に
/// @note       なる。止めて調べられる状況でだけ止める。
[[nodiscard]] FBZZ_GRAPHICS_API bool ShouldBreakOnError();

/// @note InfoQueue に溜める件数の上限。
/// @note 無制限にしない理由: 毎フレーム出る警告が 1 つでもあると、リークを探しているこちらが
/// @note       メモリを食い続けることになる。原因を掴むには先頭の数百件で足りる。
inline constexpr std::uint64_t kMaxStoredMessages = 1024;

/// @note D3D11 / D3D12 で値の並びが同じ severity を 1 か所で文字にする。
[[nodiscard]] inline const char* SeverityName(int severity)
{
    switch (severity) {
    case 0:
        return "CORRUPTION";
    case 1:
        return "ERROR";
    case 2:
        return "WARNING";
    case 3:
        return "INFO";
    default:
        return "MESSAGE";
    }
}

/// @brief 検証メッセージ 1 件を、決まった書式でログへ出す。
/// @param[in] severity D3D12_MESSAGE_SEVERITY の値。
/// @param[in] id D3D12_MESSAGE_ID の値。
/// @param[in] text 本文。
FBZZ_GRAPHICS_API void LogMessage(int severity, int id, const char* text);

/// @note 溜まったメッセージを全部ログへ出し、キューを空にする。随時の受け取りができない検証レイヤーで、終了時にだけ呼ぶ。
FBZZ_GRAPHICS_API void DrainStoredMessages(ID3D12InfoQueue& queue, const char* tag);

/// @note デバイスを手放した後に呼ぶ。まだ生きている COM オブジェクトを OutputDebugString へ出す。
/// @param[in] apiId 集計対象の DXGI デバッグ ID。DXGI_DEBUG_D3D11 / DXGI_DEBUG_D3D12 を渡す。
/// @param[in] label ログに出す名前 ("D3D11" など)。
/// @note GUID で受ける理由: DXGI_DEBUG_D3D11/D3D12 は dxgidebug.h でなく d3d11sdklayers.h/
/// @note       d3d12sdklayers.h が持つため、両方 include すると片方しか使わない TU まで相手側の
/// @note       SDK ヘッダーを抱える。
FBZZ_GRAPHICS_API void ReportLiveObjects(const _GUID& apiId, const char* label);

} // namespace fbzz::renderer::gpuvalidation
