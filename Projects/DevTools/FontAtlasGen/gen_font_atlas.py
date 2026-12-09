#!/usr/bin/env python3
# @file    gen_font_atlas.py
# @brief   TTF をグレースケールの PNG アトラスとグリフ配置の .fnt に変換する。
# @author  Hasegawa Jin
# @date    2026-06-02
#
# 必要ライブラリ: pip install Pillow
#
# 使い方:
#   python gen_font_atlas.py <ttf_or_dir> [--size 48]
#   python gen_font_atlas.py Assets/Fonts/Kenney/Future.ttf --size 48
#   python gen_font_atlas.py Assets/Fonts/Kenney/ --size 48   # ディレクトリで一括変換
#
# 出力: <ttf_stem>.png と <ttf_stem>.fnt を TTF と同じディレクトリに生成する。
#
# FNT ファイル形式:
#   line_height <px>         アトラスレンダリング時の行高さ
#   base        <px>         上端からベースラインまでの距離 (= ascent)
#   cell_w      <px>         アトラス内の 1 グリフセル幅
#   glyph <code> <u0> <v0> <u1> <v1> <advance>
#     code    : ASCII コード (32〜126)
#     u0..v1  : 正規化 UV (0.0〜1.0)
#     advance : 次のグリフ原点までの水平距離 (アトラスピクセル単位)

import argparse
import math
import sys
from pathlib import Path

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError:
    print("ERROR: Pillow not found. Run pip install Pillow.")
    sys.exit(1)

# 対象 ASCII 範囲 (スペース 0x20 〜 チルダ 0x7E)
FIRST_CHAR = 0x20
LAST_CHAR  = 0x7E
CHARS = [chr(c) for c in range(FIRST_CHAR, LAST_CHAR + 1)]
PADDING_PIXELS = 1
ATLAS_COLUMNS = 10


def next_pow2(n: int) -> int:
    """n 以上の最小の 2 の冪を返す。"""
    p = 1
    while p < n:
        p <<= 1
    return p


def generate_atlas(ttf_path: str, size: int) -> tuple:
    """
    TTF を読み込み、PNG アトラス (PIL.Image) とメタデータ dict を返す。

    メタデータ:
        line_height : int   行高さ (px)
        base        : int   上端からベースラインまでの距離 (px)
        cell_w      : int   セル幅 (px)
        glyphs      : dict  { char: (u0, v0, u1, v1, advance) }
    """
    font = ImageFont.truetype(ttf_path, size)

    # フォントの基本メトリクス
    ascent, descent = font.getmetrics()
    line_height = ascent + descent   # セル高さ = 行高さ

    # 最も幅の広いグリフに揃えると、文字コードから一定間隔でセルを引ける。
    max_advance = 1
    advances = {}
    for c in CHARS:
        adv = font.getlength(c)
        advances[c] = adv
        if adv > max_advance:
            max_advance = adv

    glyph_width = int(math.ceil(max_advance))
    cell_w = glyph_width + 2 * PADDING_PIXELS
    cell_h = line_height + 2 * PADDING_PIXELS
    rows = math.ceil(len(CHARS) / ATLAS_COLUMNS)

    atlas_w = next_pow2(ATLAS_COLUMNS * cell_w)
    atlas_h = next_pow2(rows * cell_h)

    # UIText.hlsl が R チャンネルを読むため、文字の被覆率をグレースケールで保存する。
    atlas = Image.new("L", (atlas_w, atlas_h), 0)
    draw  = ImageDraw.Draw(atlas)

    glyphs = {}
    for idx, c in enumerate(CHARS):
        col = idx % ATLAS_COLUMNS
        row = idx // ATLAS_COLUMNS
        ox = col * cell_w + PADDING_PIXELS
        oy = row * cell_h + PADDING_PIXELS

        # ベースラインを oy + ascent に合わせて描画する (anchor="ls" = left, baseline)
        draw.text((ox, oy + ascent), c, font=font, fill=255, anchor="ls")

        # 外周の余白を除いたグリフ領域だけを UV に変換する。
        u0 = ox / atlas_w
        v0 = oy / atlas_h
        u1 = (ox + glyph_width) / atlas_w
        v1 = (oy + line_height) / atlas_h

        glyphs[c] = (u0, v0, u1, v1, advances[c])

    meta = {
        "line_height": line_height,
        "base":        ascent,
        "cell_w":      glyph_width,
        "glyphs":      glyphs,
    }
    return atlas, meta


def write_fnt(fnt_path: str, meta: dict):
    """メタデータを .fnt テキストファイルに書き出す。"""
    with open(fnt_path, "w", encoding="utf-8") as f:
        f.write(f"line_height {meta['line_height']}\n")
        f.write(f"base {meta['base']}\n")
        f.write(f"cell_w {meta['cell_w']}\n")
        for c, (u0, v0, u1, v1, adv) in meta["glyphs"].items():
            code = ord(c)
            f.write(f"glyph {code} {u0:.8f} {v0:.8f} {u1:.8f} {v1:.8f} {adv:.4f}\n")


def process_one(ttf_path: Path, size: int):
    """1 つの TTF を処理する。"""
    out_dir  = ttf_path.parent
    png_path = out_dir / f"{ttf_path.stem}.png"
    fnt_path = out_dir / f"{ttf_path.stem}.fnt"

    print(f"  {ttf_path.name}  (size={size}px) ...", end="", flush=True)
    atlas, meta = generate_atlas(str(ttf_path), size)
    atlas.save(str(png_path))
    write_fnt(str(fnt_path), meta)
    print(f" {atlas.width}x{atlas.height}  {len(meta['glyphs'])} glyphs -> {png_path.name}")


def main():
    parser = argparse.ArgumentParser(description="FBZZ Font Atlas Generator")
    parser.add_argument("path",   help="Path to a TTF file or directory")
    parser.add_argument("--size", type=int, default=48, help="Rendering size (px) [default: 48]")
    args = parser.parse_args()

    target = Path(args.path)

    if target.is_dir():
        # Windows はファイルシステムが大文字小文字を区別しないため set で重複排除する
        seen = set()
        ttfs = []
        for p in sorted(target.glob("*.ttf")) + sorted(target.glob("*.TTF")):
            if p.name.lower() not in seen:
                seen.add(p.name.lower())
                ttfs.append(p)
        if not ttfs:
            print(f"ERROR: no TTF files found in {target}.")
            sys.exit(1)
        print(f"Generating font atlases in {target}/ ...")
        for ttf in ttfs:
            process_one(ttf, args.size)
    elif target.is_file():
        process_one(target, args.size)
    else:
        print(f"ERROR: {target} not found.")
        sys.exit(1)


if __name__ == "__main__":
    main()
