/// @file    ValidationMessages.hpp
/// @brief   ログの本文から、D3D12 の検証メッセージを見分ける。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note GPU を使うテストは、ILogSink::OnLog でこの関数に本文を渡し、当たったら失敗にする。書式を各テストへ書き写すと、ログの書式が変わったときに気付かないまま当たらなくなる。
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace fbzz::testkit {

/// @brief 失敗として扱う検証メッセージの重大さ。
enum class ValidationSeverity {
    WARNING, ///< 動きは決まっているが、遅い・意図と違う疑いがある。
    INVALID_CALL, ///< API の誤用 (D3D12 の ERROR)。
    CORRUPTION, ///< メモリの破壊。
};

/// @brief ログの本文から読み取った、検証メッセージ 1 件。
struct ValidationMessage {
    ValidationSeverity severity = ValidationSeverity::WARNING; ///< 重大さ。
    int id = 0; ///< D3D12 のメッセージ番号 (D3D12_MESSAGE_ID)。
    std::string_view text; ///< 番号より後ろの本文。渡されたログの本文を指す。

    /// @brief API の誤用かメモリの破壊か。警告だけを見逃すテストが使う。
    [[nodiscard]] bool IsError() const { return severity != ValidationSeverity::WARNING; }

    /// @brief 色の描画先を、作成時に伝えた色と違う色で消去した、という警告か (820)。遅くなるだけで、消去の結果は変わらない。
    /// @note 作成時に色を伝え忘れたという警告も、番号は同じ 820。そちらはエンジンの誤りなので、本文で分けて false を返す。
    [[nodiscard]] bool IsClearColorMismatch() const;

    /// @brief ピクセルシェーダーが outputSlot 番へ出す色に、描画先が無い、という警告か (679)。出した色は捨てられる。
    /// @param[in] outputSlot 描画先の無い出力の番号 (SV_Target の番号)。
    [[nodiscard]] bool IsUnboundOutput(uint32_t outputSlot) const;
};

/// @brief ログの本文が検証メッセージなら、中身を読み取る。
/// @param[in] logText core::LogEntry::message。先頭の `[ファイル名:行番号] ` は、あっても無くてもよい。
/// @return 警告以上の検証メッセージ。それ以外のログなら nullopt。
/// @note 書式を決めているのは gpuvalidation::LogMessage と Logger::WarnAt。
[[nodiscard]] std::optional<ValidationMessage> ParseValidationMessage(std::string_view logText);

} // namespace fbzz::testkit
