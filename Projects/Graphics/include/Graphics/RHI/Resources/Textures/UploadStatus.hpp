/// @file    UploadStatus.hpp
/// @brief   GPU 転送の完了確認で返す状態。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once
#include <cstdint>

namespace fbzz::renderer {

/// @brief 転送を待つか、結果を公開するか、候補を破棄するかを表す。
enum class UploadStatus : std::uint8_t {
    PENDING,  ///< GPU が転送を実行中。
    COMPLETE, ///< 転送が正常に完了した。
    FAILED,   ///< デバイス削除などにより転送結果を使えない。
};

} // namespace fbzz::renderer
