/// @file    DX12PassMarkerTrack.hpp
/// @brief   1 つのキューに記録したパスの区間を覚え、GPU が書いた番号から、止まったパスの名前を求める。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#pragma once
#include <Graphics/Api.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

/// @brief パスの区間の台帳。区間を開くたび・閉じるたびに通し番号を 1 つ進め、GPU に書かせる値として返す。
/// @note GPU は「到達した始まりの番号」と「終えた終わりの番号」だけを書く。始まりに到達し、終わりに届いていない区間が、止まった場所の候補になる。
/// @note D3D12 には依存しない。番号の書き込みと排他は DX12PassMarkers が受け持つ。
class DX12PassMarkerTrack final {
public:
    /// @brief 覚えておく区間の数。超えた分は古い方から上書きする。同時に GPU へ出している 2 フレーム分を大きく上回る数にする。
    static constexpr std::size_t SCOPE_CAPACITY = 4096;

    /// @param[in] lastSerial 通し番号の数え始め。次の区間は、この次の番号になる。試験で一周の近くから始めるために渡す。
    FBZZ_GRAPHICS_API explicit DX12PassMarkerTrack(uint64_t lastSerial = 0);

    /// @brief 区間を開く。
    /// @param[in] name 区間の名前。写しを持つ。
    /// @return 始まりとして GPU に書かせる値。
    [[nodiscard]] FBZZ_GRAPHICS_API uint32_t Begin(std::string_view name);
    /// @brief 最も内側の区間を閉じる。
    /// @param[out] value 終わりとして GPU に書かせる値。開いた区間が無ければ変更しない。
    /// @return 閉じる区間があったら true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool End(uint32_t& value);

    /// @brief GPU が書いた値から、止まった区間・最後に終わった区間・次の区間を行にする。
    /// @param[in] queueName キューの名前。
    /// @param[in] begun GPU が到達した、始まりの値。まだ 1 つも書いていなければ 0。
    /// @param[in] ended GPU が終えた、終わりの値。まだ 1 つも書いていなければ 0。
    /// @return ログへ 1 行ずつ出す文。1 度も記録していなければ空。
    [[nodiscard]] FBZZ_GRAPHICS_API std::vector<std::string> Describe(std::string_view queueName, uint32_t begun, uint32_t ended) const;

private:
    /// @brief 開いて閉じるまでの 1 区間。
    struct Scope {
        std::string name; ///< パスの名前。使い回して、毎フレームの確保を避ける。
        uint64_t beginSerial = 0; ///< 開いたときの通し番号。
        uint64_t endSerial = 0; ///< 閉じたときの通し番号。まだ閉じていなければ 0。
        uint64_t parent = 0; ///< 外側の区間の番号 (何番目に開いたか)。無ければ NO_SCOPE。
    };
    static constexpr uint64_t NO_SCOPE = UINT64_MAX; ///< 区間が無いことを表す番号。

    /// @return 何番目かで区間を引く。上書きされていれば nullptr。
    [[nodiscard]] const Scope* Find(uint64_t scopeNumber) const;
    /// @return GPU が書いた 32 bit の値を、一周した分を補った通し番号へ戻す。
    [[nodiscard]] uint64_t Expand(uint32_t value) const;
    /// @return 外側からの名前を " > " でつないだ文。
    [[nodiscard]] std::string PathOf(uint64_t scopeNumber) const;

    std::vector<Scope> m_scopes; ///< 区間の環状の記録。番号を SCOPE_CAPACITY で割った余りの位置に入る。
    std::vector<uint64_t> m_open; ///< 開いている区間の番号。末尾が最も内側。
    uint64_t m_scopeCount = 0; ///< これまでに開いた区間の数。次に開く区間の番号でもある。
    uint64_t m_lastSerial = 0; ///< 最後に渡した通し番号。
};

} // namespace fbzz::renderer
