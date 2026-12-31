/// @file    DX12DeviceRemovedReport.hpp
/// @brief   GPU が応答しなくなった・落ちたときの原因を D3D12 に記録させ (DRED)、読める行にしてログへ残す。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note DRED は Device Removed Extended Data の略。GPU がどの命令まで終えたかと、不正なアドレスの読み書きを、ドライバーと D3D12 が覚えておく。
/// @note 検証レイヤーと違い Release でも動く。クラッシュレポートはログの末尾を含むので、ログへ出せば配布先の記録にも残る。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/use-dred Use DRED to diagnose GPU faults
#pragma once
#include <Graphics/Api.hpp>

#include <chrono>
#include <cstdint>
#include <d3d12.h>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer::dred {

constexpr std::chrono::milliseconds RECORD_POLL_INTERVAL{20}; ///< 記録がまだ読めないときに、読み直すまで待つ時間。
constexpr uint32_t RECORD_POLL_LIMIT = 100; ///< 読み直す回数の上限。待ち時間の粒度しだいで 2〜3 秒で諦める。

/// @brief GPU の進み具合を、どの細かさで記録するか。
enum class Mode : uint8_t {
    OFF, ///< 記録しない。
    MARKERS, ///< PIX の区間の始まりと終わりだけを記録する。どのパスで止まったかが分かる。
    ALL_OPERATIONS, ///< 描画・ディスパッチ・コピー・バリアも 1 つずつ記録する。止まった命令まで分かるが、GPU の時間が延びる。
};

/// @brief 環境変数 FBZZ_DRED の値を読み替える。
/// @param[in] value 環境変数の値。未設定なら空。
/// @return "0" なら OFF、"full" なら ALL_OPERATIONS。それ以外と未設定は MARKERS。
[[nodiscard]] FBZZ_GRAPHICS_API Mode ParseMode(std::wstring_view value);

/// @brief 環境変数に従って記録を有効にする。2 回目以降の呼び出しは何もしない。
/// @pre プロセスで最初の D3D12 デバイスを作る前であること。作った後のデバイスには効かない。
void Enable();

/// @brief 記録が読めるようになるまで、間隔を空けて読み直す。
/// @param[in] tryRead 記録を 1 回読む。読めたとき、または待っても無駄なときに true を返す。
/// @param[in] sleep 渡した時間だけ待つ。
/// @return tryRead が true を返したら true。上限まで読めなければ false。
[[nodiscard]] FBZZ_GRAPHICS_API bool WaitForRecord(const std::function<bool()>& tryRead,
                                                   const std::function<void(std::chrono::milliseconds)>& sleep);

/// @brief 終わっていないコマンドリストについて、終わった数・止まった区間・前後の命令を行にする。
/// @param[in] head D3D12 が返した記録の先頭。記録が無ければ nullptr。
/// @return ログへ 1 行ずつ出す文。空にはならない。
[[nodiscard]] FBZZ_GRAPHICS_API std::vector<std::string> DescribeBreadcrumbs(const D3D12_AUTO_BREADCRUMB_NODE1* head);

/// @brief GPU が不正なアドレスを読み書きした記録を、そのアドレスにある (あった) 資源の名前と一緒に行にする。
/// @param[in] fault D3D12 が返したページフォルトの記録。
/// @return ログへ 1 行ずつ出す文。空にはならない。
[[nodiscard]] FBZZ_GRAPHICS_API std::vector<std::string> DescribePageFault(const D3D12_DRED_PAGE_FAULT_OUTPUT2& fault);

/// @brief 登録されている進み具合を集める。
/// @param[in] device 調べるデバイス。nullptr なら空を返す。
/// @return ログへ 1 行ずつ出す文。登録が無ければ空。
/// @note どのスレッドから呼んでもよい。デバイスを失う前でも呼べる。
[[nodiscard]] FBZZ_GRAPHICS_API std::vector<std::string> DescribeSources(ID3D12Device* device);

/// @brief D3D12 の記録とは別に覚えている進み具合を、報告へ加える登録。生きている間だけ報告に出る。
class RecordSource final {
public:
    using Describe = std::function<std::vector<std::string>()>; ///< ログへ 1 行ずつ出す文を返す関数。

    /// @param[in] device 進み具合を覚えているデバイス。
    /// @param[in] describe 報告のときに、気付いたスレッドから呼ぶ関数。中で RecordSource を作ったり壊したりしないこと。
    RecordSource(ID3D12Device* device, Describe describe);
    /// @note describe を呼んでいる最中なら、終わるまで待つ。戻った後は呼ばれない。
    ~RecordSource();
    RecordSource(const RecordSource&) = delete;
    RecordSource& operator=(const RecordSource&) = delete;

private:
    friend FBZZ_GRAPHICS_API std::vector<std::string> DescribeSources(ID3D12Device* device);

    const IUnknown* m_device = nullptr; ///< 同じデバイスかを見分ける印。中身は使わない。
    Describe m_describe; ///< 報告のときに呼ぶ関数。
};

/// @brief デバイスが失われていれば、理由と記録をログへ出す。詳しい記録はデバイスごとに 1 回だけ出す。
/// @param[in] device 調べるデバイス。nullptr なら何もしない。
/// @param[in] operation 失敗に気付いた操作の名前。
/// @return デバイスが失われていたら true。
/// @note どのスレッドから呼んでもよい。記録がまだ読めないときは、最大で約 3 秒待つ。
FBZZ_GRAPHICS_API bool ReportIfDeviceRemoved(ID3D12Device* device, const char* operation);

} // namespace fbzz::renderer::dred
