/// @file    EditorIcons.hpp
/// @brief   UI で使う記号グリフ (Segoe Fluent Icons / MDL2 Assets) の名前付き定義。
/// @author  Hasegawa Jin
/// @date    2026-09-12
///
/// @note 画像 (.png) でなくフォントを使う: 拡大・着色が UI スケール (SetUiScale) に自動で追従し、
/// @note 日本語フォントを既に merge 済みなので追加コストが小さい。エディターは Windows 専用で
/// @note 再配布もしないため ThirdParty 化やライセンス管理が不要。見つからない環境では
/// @note Available() が false になり、呼び出し側は Or() の文字ラベルへ落ちる (豆腐は出さない)。
#pragma once

namespace fbzz::editor::icons {

namespace detail {

/// @note PUA のコードポイント 1 つを UTF-8 の文字列にしたもの。
/// @note "\xEE\x9D\xA8" を手で書くと間違えてもコンパイルは通り、画面に別の絵が出るまで気付けない。
struct Glyph {
    char text[4]; ///< UTF-8 の 3 バイトと終端の '\0'。
};

/// @brief Private Use Area のコードポイントを UTF-8 3 バイトのグリフへ変換する。
/// @param[in] codepoint U+E000 から U+FFFF の範囲のコードポイント。
[[nodiscard]] constexpr Glyph ToUtf8(unsigned int codepoint)
{
    return Glyph{ { static_cast<char>(0xE0u | (codepoint >> 12)),
                    static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)),
                    static_cast<char>(0x80u | (codepoint & 0x3Fu)),
                    '\0' } };
}

/// @note 記号フォントを merge できたか。書くのは EditorTheme::Apply() だけ。
/// @note フォントを積む場所とアイコンを使う場所は別ファイルで、成否を伝える経路がここ以外に無い。
/// @note 読むのは Available() / Or() を通す。
extern bool g_iconFontLoaded;

} // namespace detail

inline constexpr detail::Glyph kPlay     = detail::ToUtf8(0xE768); ///< 再生のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kPause    = detail::ToUtf8(0xE769); ///< 一時停止のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kStop     = detail::ToUtf8(0xE71A); ///< 停止のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kStep     = detail::ToUtf8(0xE893); ///< コマ送りのアイコン (Segoe Fluent Icons)。

inline constexpr detail::Glyph kInfo     = detail::ToUtf8(0xE946); ///< 情報のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kWarning  = detail::ToUtf8(0xE7BA); ///< 警告のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kError    = detail::ToUtf8(0xE783); ///< エラーのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kDetail   = detail::ToUtf8(0xE712); ///< 詳細ログ (…)
inline constexpr detail::Glyph kAccept   = detail::ToUtf8(0xE8FB); ///< 承認 (チェック)のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kCancel   = detail::ToUtf8(0xE711); ///< キャンセル (×)のアイコン (Segoe Fluent Icons)。

inline constexpr detail::Glyph kSearch   = detail::ToUtf8(0xE721); ///< 検索のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kRefresh  = detail::ToUtf8(0xE72C); ///< 更新のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kSettings = detail::ToUtf8(0xE713); ///< 設定のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kAdd      = detail::ToUtf8(0xE710); ///< 追加のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kDelete   = detail::ToUtf8(0xE74D); ///< 削除のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kSave     = detail::ToUtf8(0xE74E); ///< 保存のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kSaveAs   = detail::ToUtf8(0xE792); ///< 名前を付けて保存のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kUndo     = detail::ToUtf8(0xE7A7); ///< 元に戻すのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kRedo     = detail::ToUtf8(0xE7A6); ///< やり直すのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kPaste    = detail::ToUtf8(0xE77F); ///< 貼り付けのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kCopy     = detail::ToUtf8(0xE8C8); ///< コピーのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kEdit     = detail::ToUtf8(0xE70F); ///< 編集のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kFilter   = detail::ToUtf8(0xE71C); ///< 絞り込みのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kLink     = detail::ToUtf8(0xE71B); ///< リンクのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kLock     = detail::ToUtf8(0xE72E); ///< ロックのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kView     = detail::ToUtf8(0xE890); ///< 表示のアイコン (Segoe Fluent Icons)。

inline constexpr detail::Glyph kMove     = detail::ToUtf8(0xE7C2); ///< 移動のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kRotate   = detail::ToUtf8(0xE7AD); ///< 回転のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kScale    = detail::ToUtf8(0xE740); ///< 拡大縮小のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kWorld    = detail::ToUtf8(0xE909); ///< ワールド座標のアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kPivot    = detail::ToUtf8(0xE81D); ///< ピボットのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kSnapGrid = detail::ToUtf8(0xE80A); ///< グリッドスナップのアイコン (Segoe Fluent Icons)。

inline constexpr detail::Glyph kUp       = detail::ToUtf8(0xE74A); ///< 上へのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kFolder   = detail::ToUtf8(0xE8B7); ///< フォルダーのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kDocument = detail::ToUtf8(0xE8A5); ///< ドキュメントのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kCamera   = detail::ToUtf8(0xE722); ///< カメラのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kLight    = detail::ToUtf8(0xE706); ///< ライトのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kGrid     = detail::ToUtf8(0xE80A); ///< グリッドのアイコン (Segoe Fluent Icons)。
inline constexpr detail::Glyph kTimeline = detail::ToUtf8(0xE916); ///< タイムラインのアイコン (Segoe Fluent Icons)。

/// @note 記号フォントが読めているか。読めていなければ描画側は文字へ落とす。
[[nodiscard]] bool Available();

/// @note 記号が使えればその字を、使えなければ fallback を返す。
/// @note 戻り値は静的記憶域を指す。書き換えない。
[[nodiscard]] const char* Or(const detail::Glyph& glyph, const char* fallback);

} // namespace fbzz::editor::icons
