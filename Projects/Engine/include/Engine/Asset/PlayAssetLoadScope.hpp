/// @file    PlayAssetLoadScope.hpp
/// @brief   一時シーンが同期で取得した描画アセットの固定を、編集シーンから区別する。
/// @author  Hasegawa Jin
/// @date    2026-12-13
#pragma once
#include <Engine/Api.hpp>

namespace fbzz::asset {

/// @brief メインスレッドの Play の複製・実行・描画抽出だけを囲む。破棄で直前の状態に戻す。
/// @note 同期 Load のハンドルが有効なのは Play の終了まで。編集側でも取得すると通常の固定に昇格する。
class PlayAssetLoadScope final {
public:
    /// @param[in] enabled false なら入れ子の編集処理の間だけ通常の取得に戻す。
    FBZZ_ENGINE_API explicit PlayAssetLoadScope(bool enabled = true) noexcept;
    FBZZ_ENGINE_API ~PlayAssetLoadScope();
    PlayAssetLoadScope(const PlayAssetLoadScope&) = delete;
    PlayAssetLoadScope& operator=(const PlayAssetLoadScope&) = delete;

    /// @brief Play の全シーンと描画入力を破棄した後、ストリーミングの利用権を返す前に一度呼ぶ。
    /// @note 既存の固定や他の利用権を持つアセットを破棄しない。候補が無ければ何もしない。
    FBZZ_ENGINE_API static void ReleasePlayAssets();

private:
    bool m_previous = false; ///< 外側の取得範囲が一時シーンだったか。
};

} // namespace fbzz::asset
