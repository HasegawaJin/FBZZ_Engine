/// @file    StbFontImpl.cpp
/// @brief   stb_truetype / stb_rect_pack の実装を展開する唯一の翻訳単位。
/// @author  Hasegawa Jin
/// @date    2026-08-19
/// @note stb 系のシングルヘッダライブラリは IMPLEMENTATION マクロを定義した翻訳単位が 1 つだけ必要。
/// @note Editor 側の `StbImage.cpp` と同じ形にして「実装を持つ .cpp はここ」という所在を明確にする。
/// @note 他の .cpp はマクロ無しで `<stb_truetype.h>` を include すれば宣言だけを得る。

// stb_truetype (TrueType フォントから文字の形を取り出す) と stb_rect_pack (小さな矩形を大きな画像へ敷き詰める) は、
// 1 つのヘッダーに宣言と実装が両方入っている。下の 2 つのマクロを定義した状態で include した .cpp にだけ実装が展開される。
// 実装が複数の .cpp に入ると二重定義でリンクできなくなるので、ここだけに置く。
#define STB_TRUETYPE_IMPLEMENTATION
#define STB_RECT_PACK_IMPLEMENTATION

/// @note stb のデフォルトは assert.h の assert をそのまま使う。エンジンのエラー方針
/// @note       (回復不可能なら assert / 回復可能なら bool) と揃うため、そのまま採用する。
#include <stb_rect_pack.h>
#include <stb_truetype.h>
