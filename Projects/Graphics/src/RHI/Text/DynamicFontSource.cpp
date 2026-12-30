/// @file    DynamicFontSource.cpp
/// @brief   stb_truetype による SDF ラスタライズと stb_rect_pack によるアトラス配置。
/// @author  Hasegawa Jin
/// @date    2026-08-19
/// @note 処理の流れ: stbtt_GetCodepointSDF で SDF ビットマップを得る → stbrp_pack_rects で
/// @note アトラス上の空き矩形へ配置 → CPU ページバッファへコピー → ページごとに 1 回だけ
/// @note ITexture::UpdateRegion で転送する。
/// @note ページ単位でまとめる理由: DX12 のリージョン転送は同期 Flush を伴うため、グリフ
/// @note       1 個ごとに転送すると日本語 1 行の初出で数十回 GPU を待つ。
#include <Graphics/RHI/Text/DynamicFontSource.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <stb_rect_pack.h>
#include <stb_truetype.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_set>

namespace fbzz::renderer {

namespace {

/// @note アトラス 1 ページの一辺の上限 (px)。R8 なので 2048x2048 で 4MB。
/// @note 常用漢字約 2,100 字を 48px SDF+パディングで焼くと 1 ページにはやや足りない。
/// @note       足りなければページを増やす設計のため、初期確保はこの値から始める。
constexpr int   ATLAS_SIZE_MAX = 2048;
constexpr int   ATLAS_SIZE_MIN = 512;

/// @note 一辺に並べるグリフの目安数。ページの一辺はラスタライズ解像度からこれで決める。
/// @note 固定サイズだと小さく焼いたアトラスまで 4MB を占めるため、収容字数を揃えたまま
/// @note       実体は解像度なりの大きさにする。
constexpr int   ATLAS_GLYPHS_PER_SIDE = 32;

/// @note SDF の広がり (px)。輪郭からこの距離までが 0〜255 にマップされる。
/// @note 大きいほど太い縁取りを作れるが占有面積は (2*padding)^2 で増える。UI テキストの
/// @note       AA と軽い縁取りには 4px で足りる。
constexpr int   SDF_PADDING = 4;

/// @note 輪郭を表す値。UNORM 化すると 128/255 ≒ 0.502 となり、シェーダーの 0.5 判定と一致する。
constexpr unsigned char SDF_ONEDGE_VALUE = 128;

/// @note 距離 1px あたりの階調。padding px で 0 または 255 に飽和するよう設定する。
constexpr float SDF_PIXEL_DIST_SCALE =
    static_cast<float>(SDF_ONEDGE_VALUE) / static_cast<float>(SDF_PADDING);

/// @note 1em あたりの行高さ。同じ fontSize での字の大きさを決める (UISystem の scale は fontSize/lineHeight)。
/// @note hhea の ascent-descent はフォントごとのばらつきが大きい (Roboto 1.19em / Noto Sans JP
/// @note       1.45em / Yu Gothic 1.10em) ため、基準にすると和文だけ 2 割小さくなる。組版で一般的な
/// @note       1.2 (CSS normal 相当) に固定すると揃い、既存の静的 Roboto アトラス (48px/lineHeight57
/// @note       ≒1.1875em) ともほぼ一致する。
/// @note ascent が lineHeight より大きいフォントは字が行送りより上へはみ出すが、lineHeight は
/// @note       拡大率と改行送りの基準でしかなくクリップに使われないため描画は欠けない。
constexpr float LINE_HEIGHT_PER_EM = 1.2f;

/// @note ラスタライズ解像度からページの一辺を決める。DX12 のリージョン転送が行頭を
/// @note 256B 境界で扱うため、一辺も 256 の倍数へ丸める。
// 文字の高さ (px) から、アトラス 1 ページの一辺を決める。
// 1 文字ぶんの枠 (文字の高さ + 両側の余白) を一辺に ATLAS_GLYPHS_PER_SIDE 個並べられる大きさにし、256 の倍数へ切り上げて最小値〜最大値に収める。
int ResolveAtlasSize(float pixelHeight)
{
    const int cell    = static_cast<int>(pixelHeight) + 2 * SDF_PADDING;
    const int desired = ((cell * ATLAS_GLYPHS_PER_SIDE + 255) / 256) * 256;
    return std::clamp(desired, ATLAS_SIZE_MIN, ATLAS_SIZE_MAX);
}

using FontBytes = std::vector<std::uint8_t>;

/// @brief フォントファイルを読む。いま使っているフォントが同じファイルを開いていれば、その中身を共有する。
/// @param[in] path フォントファイルのパス。
/// @return ファイルの中身。読めないか空なら nullptr。
/// @note 日本語フォントは 1 つ数 MB あり、画面は同じ書体を何種類もの大きさで使う。大きさごとに読むと、初めて出した画面で数 ms ずつ止まる。
/// @note 共有するのは、大きさと更新時刻が読んだときと同じ間だけ。使うフォントが無くなれば、中身も手放す。
std::shared_ptr<const FontBytes> ShareFontBytes(const std::filesystem::path& path)
{
    struct OpenFile {
        std::weak_ptr<const FontBytes> bytes; ///< 使っているフォントがある間だけ引ける中身。
        std::uintmax_t size = 0; ///< 読んだときの大きさ [byte]。
        std::filesystem::file_time_type writeTime; ///< 読んだときの更新時刻。
    };
    static std::mutex mutex;
    static std::unordered_map<std::string, OpenFile> openFiles;

    // Windows では、大きさと更新時刻を 1 回の問い合わせで得られる。
    std::error_code error;
    const std::filesystem::directory_entry entry(path, error);
    const std::uintmax_t size = entry.file_size(error);
    const auto writeTime = entry.last_write_time(error);

    const std::lock_guard lock(mutex);
    OpenFile& openFile = openFiles[util::path_util::ToUtf8(path)];
    if (auto shared = openFile.bytes.lock(); shared && openFile.size == size && openFile.writeTime == writeTime) {
        return shared;
    }
    auto bytes = std::make_shared<FontBytes>();
    if (!util::file_io::ReadBinary(path, *bytes) || bytes->empty()) {
        return nullptr;
    }
    openFile = {bytes, size, writeTime};
    return bytes;
}

/// @brief 文字 1 つぶんの SDF 画像。
struct GlyphBitmap {
    struct SdfDeleter {
        void operator()(unsigned char* sdf) const { stbtt_FreeSDF(sdf, nullptr); }
    };
    std::unique_ptr<unsigned char, SdfDeleter> pixels; ///< 距離場の画素。図形を持たない文字 (スペースなど) では空。
    int width = 0; ///< 幅 [px]。
    int height = 0; ///< 高さ [px]。
    int offsetX = 0; ///< ベースラインの原点から見た左端 [px]。
    int offsetY = 0; ///< ベースラインの原点から見た上端 [px]。上方向が負。
};

/// @note 手伝いのスレッド 1 本に任せる文字の数。スレッドを起こす時間 (約 0.1 ms) より、焼く時間 (1 字 0.3 ms 前後) が十分に長くなる数。
constexpr std::size_t GLYPHS_PER_HELPER = 4;
constexpr std::size_t MAX_GLYPH_HELPERS = 7; ///< 手伝いのスレッドの上限。描画やゲームが使うコアを残す。

/// @brief 文字の SDF 画像を、複数のスレッドで手分けして作る。
/// @param[in] font 読み込んだフォント。呼び出しの間、書き換えない。
/// @param[in] scale フォント単位 → px の変換係数。
/// @param[in] codes 作る文字。
/// @return codes と同じ順の画像。何本で作っても、中身と順番は変わらない。
std::vector<GlyphBitmap> RasterizeGlyphs(const stbtt_fontinfo& font, float scale, const std::vector<char32_t>& codes)
{
    // 呼ばれるスレッド: AddGlyphs を呼んだスレッド。手伝いのスレッドを足し、自分も同じ仕事をする。
    // フォントは読むだけで、画像は文字ごとに別の場所へ書くので、ロックは要らない。
    std::vector<GlyphBitmap> bitmaps(codes.size());
    // 次に作る文字の番号。画数の多い漢字ほど時間がかかるので、手の空いたスレッドが次を取る。
    std::atomic<std::size_t> next = 0;
    const auto rasterize = [&] {
        for (std::size_t index = next.fetch_add(1, std::memory_order_relaxed); index < codes.size();
             index = next.fetch_add(1, std::memory_order_relaxed)) {
            GlyphBitmap& bitmap = bitmaps[index];
            bitmap.pixels.reset(stbtt_GetCodepointSDF(&font, scale, static_cast<int>(codes[index]),
                SDF_PADDING, SDF_ONEDGE_VALUE, SDF_PIXEL_DIST_SCALE,
                &bitmap.width, &bitmap.height, &bitmap.offsetX, &bitmap.offsetY));
        }
    };
    {
        // helpers を破棄すると、jthread が各スレッドの終了を待つ。この括弧を抜けた時点で、画像はすべて出来ている。
        std::vector<std::jthread> helpers;
        const std::size_t helperCount = (std::min)(codes.size() / GLYPHS_PER_HELPER, MAX_GLYPH_HELPERS);
        for (std::size_t index = 0; index < helperCount; ++index) {
            helpers.emplace_back(rasterize);
        }
        rasterize();
    }
    return bitmaps;
}

/// @brief 印字できる ASCII どうしの組の、字詰め量の表。画面の文字の大半を占めるので、ハッシュを引かずに読めるようにする。
class AsciiKerningTable {
public:
    AsciiKerningTable() { Clear(); }

    /// @brief 組の記憶場所を返す。
    /// @param[in] previous 前の文字。
    /// @param[in] next 次の文字。
    /// @return 字詰め量 [px] の場所。まだ調べていなければ中身は NaN。どちらかが範囲外なら nullptr。
    float* Find(char32_t previous, char32_t next)
    {
        if (!Contains(previous) || !Contains(next)) {
            return nullptr;
        }
        return &m_advances[(previous - FIRST_CODE) * CODE_COUNT + (next - FIRST_CODE)];
    }

    /// @brief 全部の組を、まだ調べていない状態へ戻す。
    void Clear() { m_advances.fill(std::numeric_limits<float>::quiet_NaN()); }

private:
    static constexpr char32_t FIRST_CODE = U' '; ///< 表が持つ最初の文字。
    static constexpr char32_t LAST_CODE = U'~'; ///< 表が持つ最後の文字。
    static constexpr std::size_t CODE_COUNT = LAST_CODE - FIRST_CODE + 1; ///< 表が持つ文字の数。

    static constexpr bool Contains(char32_t code) { return code >= FIRST_CODE && code <= LAST_CODE; }

    std::array<float, CODE_COUNT * CODE_COUNT> m_advances; ///< 字詰め量 [px]。行が前の文字、列が次の文字。NaN はまだ調べていない組。
};

} // namespace

/// @name 内部実装
/// @note stb_truetype/stb_rect_pack の型をヘッダーへ露出させないための pimpl。FontAtlas.hpp は
/// @note       UISystem からも include されるため、20 万行のシングルヘッダーを持ち込みたくない。
// アトラス (多数の文字の画像を 1 枚の大きな画像にまとめたもの。描画時に 1 枚だけ読めば済む) のページと、フォントの情報を持つ。
struct DynamicFontSource::Impl {
    /// @note アトラス 1 ページぶんの CPU 実体と GPU ハンドル。
    /// @note unique_ptr で持つ理由: stbrp_context は nodes 配列への生ポインタを内部に握るため、
    /// @note       vector に値で入れると再確保のたびにポインタが宙を指す。アドレスが動かない形が必要。
    struct Page {
        std::vector<std::uint8_t>  pixels;       ///< R8 のアトラス実体
        ResourceHandle<TextureTag> texture;
        stbrp_context              packer{};
        std::vector<stbrp_node>    nodes;

        /// @note このフレームで書き換えた領域 (半開区間 [x0, x1) × [y0, y1))
        std::uint32_t dirtyX0 = 0, dirtyY0 = 0, dirtyX1 = 0, dirtyY1 = 0;
        bool          dirty   = false;

        // アトラスのこのフレームで書き換えた範囲 (ダーティ矩形) を広げる。範囲を記録しておき、あとで GPU へ必要な部分だけ転送する。幅か高さが 0 なら何もしない。
        void MarkDirty(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h)
        {
            if (w == 0 || h == 0) {
                return;
            }
            if (!dirty) {
                dirtyX0 = x;
                dirtyY0 = y;
                dirtyX1 = x + w;
                dirtyY1 = y + h;
                dirty   = true;
                return;
            }
            dirtyX0 = (std::min)(dirtyX0, x);
            dirtyY0 = (std::min)(dirtyY0, y);
            dirtyX1 = (std::max)(dirtyX1, x + w);
            dirtyY1 = (std::max)(dirtyY1, y + h);
        }
    };

    std::shared_ptr<const FontBytes>    fontData;   ///< TTF/TTC の生バイト (font が参照し続ける)
    stbtt_fontinfo                      font{};
    bool                                valid = false;

    float scale      = 0.0f;   ///< フォント単位 → px の変換係数
    float lineHeight = 0.0f;
    float base       = 0.0f;   ///< 行の上端からベースラインまで
    float fallbackAdvance = 0.0f;
    int   atlasSize  = ATLAS_SIZE_MAX;   ///< ページ 1 枚の一辺 (px)。Load で解像度から決める

    std::vector<std::unique_ptr<Page>> pages;
    AsciiKerningTable asciiKernings;   ///< 印字できる ASCII どうしの組の字詰め量 (px)
    std::unordered_map<std::uint64_t, float> kernings;   ///< それ以外の、一度調べた文字の組の字詰め量 (px)。上位 32 ビットが前の文字、下位が次の文字

    /// @note フォントの表から、2 文字の間の字詰め量 (px) を引く。
    float ReadKerning(char32_t previous, char32_t next) const
    {
        const int kern = stbtt_GetCodepointKernAdvance(&font, static_cast<int>(previous), static_cast<int>(next));
        return static_cast<float>(kern) * scale;
    }

    /// @note 新しいページを確保して CPU バッファとパッカーを初期化する。
    /// @note GPU テクスチャは呼び出し側 (AddGlyphs) が作って結び付ける。
    Page& AppendPage()
    {
        auto page = std::make_unique<Page>();
        page->pixels.assign(static_cast<std::size_t>(atlasSize) * atlasSize, 0u);
        page->nodes.resize(atlasSize);
        stbrp_init_target(&page->packer, atlasSize, atlasSize,
                          page->nodes.data(), static_cast<int>(page->nodes.size()));
        pages.push_back(std::move(page));
        return *pages.back();
    }

    /// @note 幅 w × 高さ h の画像が入る位置を、空きのあるページから探して rect に入れる。どこにも入らなければ新しいページを足す。
    /// @return 配置先のページ。配置できなければ nullptr (理由はログへ出す)。
    Page* PackGlyph(stbrp_rect& rect, char32_t code, int w, int h)
    {
        // stb_rect_pack に、この画像が入る空き矩形を探させるための要求。was_packed が立てば配置できた。
        rect.w = static_cast<stbrp_coord>(w);
        rect.h = static_cast<stbrp_coord>(h);
        for (auto& page : pages) {
            rect.was_packed = 0;
            stbrp_pack_rects(&page->packer, &rect, 1);
            if (rect.was_packed) {
                return page.get();
            }
        }
        if (w > atlasSize || h > atlasSize) {
            // 1 ページに収まらない巨大グリフ。ラスタライズ解像度の設定ミス。
            FBZZ_LOG_ERROR("DynamicFontSource: glyph U+%04X (%dx%d) exceeds atlas size %d",
                           static_cast<unsigned>(code), w, h, atlasSize);
            return nullptr;
        }
        Page& fresh = AppendPage();
        rect.was_packed = 0;
        stbrp_pack_rects(&fresh.packer, &rect, 1);
        if (!rect.was_packed) {
            FBZZ_LOG_ERROR("DynamicFontSource: cannot place glyph U+%04X even on a new page",
                           static_cast<unsigned>(code));
            return nullptr;
        }
        return &fresh;
    }

    /// @note 配置された位置へ、SDF 画像を 1 行ずつコピーする (アトラスの横幅と SDF の横幅が違うため、行ごとにずらす)。書き換えた範囲は記録する。
    void BlitGlyph(Page& target, const stbrp_rect& rect, const unsigned char* sdf, int w, int h)
    {
        const auto destX = static_cast<std::uint32_t>(rect.x);
        const auto destY = static_cast<std::uint32_t>(rect.y);
        for (int row = 0; row < h; ++row) {
            std::memcpy(target.pixels.data() + (static_cast<std::size_t>(destY) + row) * atlasSize + destX,
                        sdf + static_cast<std::size_t>(row) * w,
                        static_cast<std::size_t>(w));
        }
        target.MarkDirty(destX, destY, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
    }

    /// @note ページのテクスチャを必要なぶんだけ作り、FontAtlas 側の配列と長さを揃える。作れなければ false。
    bool EnsurePageTextures(std::vector<ResourceHandle<TextureTag>>& outPages, ResourceManager& resources)
    {
        for (std::size_t i = 0; i < pages.size(); ++i) {
            Page& page = *pages[i];
            if (!page.texture.IsValid()) {
                const auto side = static_cast<std::uint32_t>(atlasSize);
                page.texture = resources.RenderTargets().CreateDynamicTexture(side, side, DynamicTextureFormat::R8);
                if (!page.texture.IsValid()) {
                    FBZZ_LOG_ERROR("DynamicFontSource: cannot create a dynamic texture "
                                   "(the backend may not support it)");
                    return false;
                }
            }
            if (outPages.size() <= i) {
                outPages.resize(i + 1);
            }
            outPages[i] = page.texture;
        }
        return true;
    }

    /// @note 書き換えたページだけ、変更した矩形 (ダーティ矩形) の範囲を GPU へ 1 回ずつ転送する。
    void UploadDirtyRegions(ResourceManager& resources)
    {
        for (auto& pagePtr : pages) {
            Page& page = *pagePtr;
            if (!page.dirty) {
                continue;
            }
            ITexture* texture = resources.Get(page.texture);
            if (!texture) {
                page.dirty = false;
                continue;
            }
            const std::uint32_t w = page.dirtyX1 - page.dirtyX0;
            const std::uint32_t h = page.dirtyY1 - page.dirtyY0;
            // CPU バッファはアトラス全面なので、矩形の左上画素を先頭として
            // 行ピッチにアトラス幅をそのまま渡せば部分矩形を転送できる。
            const std::uint8_t* origin =
                page.pixels.data() + static_cast<std::size_t>(page.dirtyY0) * atlasSize + page.dirtyX0;
            texture->UpdateRegion(page.dirtyX0, page.dirtyY0, w, h, origin, static_cast<std::uint32_t>(atlasSize));
            page.dirty = false;
        }
    }
};

// 内部状態 (Impl) を作る。ムーブはポインターの付け替えだけで済ませ、デストラクターは Impl が完全型になるこの .cpp で定義する (pimpl の定石)。
DynamicFontSource::DynamicFontSource() : m_impl(std::make_unique<Impl>()) {}
DynamicFontSource::~DynamicFontSource() = default;
DynamicFontSource::DynamicFontSource(DynamicFontSource&&) noexcept = default;
DynamicFontSource& DynamicFontSource::operator=(DynamicFontSource&&) noexcept = default;

// フォントファイルを読み込み、指定の文字の高さ (px) で文字を描く準備をする。成功すれば true。
// 行の高さ・ベースラインの位置・文字ごとの送り幅の基準を、ここで求めて保持する。
bool DynamicFontSource::Load(const std::string& fontPath, float pixelHeight)
{
    if (pixelHeight <= 0.0f) {
        return false;
    }

    // PathFromUtf8 を通す理由: Windows の filesystem::path は std::string を ANSI
    // コードページとして解釈するため、日本語パスは直接渡すと開けない。
    m_impl->fontData = ShareFontBytes(util::path_util::FromUtf8(fontPath));
    if (!m_impl->fontData) {
        FBZZ_LOG_ERROR("DynamicFontSource: cannot read font file: %s", fontPath.c_str());
        return false;
    }

    // .ttc (TrueType Collection) は複数フォントを内包するため、先頭フォントのオフセットを引く。
    // 単体 .ttf/.otf でも 0 が返るので分岐は不要。
    // フォントデータの解析を始める。
    const int offset = stbtt_GetFontOffsetForIndex(m_impl->fontData->data(), 0);
    if (offset < 0 || !stbtt_InitFont(&m_impl->font, m_impl->fontData->data(), offset)) {
        FBZZ_LOG_ERROR("DynamicFontSource: cannot parse font: %s", fontPath.c_str());
        m_impl->fontData.reset();
        return false;
    }

    // ScaleForMappingEmToPixels を使う理由: 静的アトラス生成 (gen_font_atlas.py, Pillow) は
    // em サイズ基準だが、stbtt_ScaleForPixelHeight は ascent-descent 基準で字の大きさが
    // 2 割ほどずれる。em 基準に揃えることで静的/動的フォントの印象が一致する。
    m_impl->scale     = stbtt_ScaleForMappingEmToPixels(&m_impl->font, pixelHeight);
    m_impl->atlasSize = ResolveAtlasSize(pixelHeight);
    // 前のフォントや前の大きさで求めた字詰め量は使えない。
    m_impl->asciiKernings.Clear();
    m_impl->kernings.clear();

    // フォント全体の縦方向の寸法 (ベースラインより上の高さ ascent など) を取得する。ここではベースライン位置の計算にだけ使う。
    int ascent = 0, descent = 0, lineGap = 0;
    stbtt_GetFontVMetrics(&m_impl->font, &ascent, &descent, &lineGap);

    // 行高さは em に対する固定比で決める (理由は LINE_HEIGHT_PER_EM のコメント)。
    m_impl->lineHeight = pixelHeight * LINE_HEIGHT_PER_EM;
    // ベースラインの位置だけは実フォントの ascent を使う。
    // ここを固定比にすると、字が行の中で上下にずれて見える。
    m_impl->base       = static_cast<float>(ascent) * m_impl->scale;

    // 未登録グリフ用の送り幅は半角スペースを基準にする。
    // 画像を持たない文字などの代わりの送り幅 (次の文字までの距離)。半角スペースの幅を使い、無ければ行高さの 1/4 にする。
    int spaceAdvance = 0, spaceLsb = 0;
    stbtt_GetCodepointHMetrics(&m_impl->font, ' ', &spaceAdvance, &spaceLsb);
    m_impl->fallbackAdvance = (spaceAdvance > 0)
        ? static_cast<float>(spaceAdvance) * m_impl->scale
        : m_impl->lineHeight * 0.25f;

    m_impl->valid = (m_impl->lineHeight > 0.0f);
    if (!m_impl->valid) {
        FBZZ_LOG_ERROR("DynamicFontSource: cannot determine line height: %s", fontPath.c_str());
    }
    return m_impl->valid;
}

// 以下の取得関数は、Load で求めた値をそのまま返す。IsValid は読み込みが成功しているか。
bool DynamicFontSource::IsValid() const
{
    return m_impl->valid;
}
float DynamicFontSource::GetLineHeight() const
{
    return m_impl->lineHeight;
}
float DynamicFontSource::GetBase() const
{
    return m_impl->base;
}
float DynamicFontSource::GetFallbackAdvance() const
{
    return m_impl->fallbackAdvance;
}

/// @brief 隣り合う 2 文字の字詰め量 (カーニング: 「AV」のように、組み合わせで間隔を詰める調整) を px で返す。
/// @note フォントの表を引く処理は重く、画面の文字は毎フレームほぼ同じなので、文字の組ごとに結果を覚えておく。
float DynamicFontSource::GetKerning(char32_t previous, char32_t next) const
{
    if (!m_impl->valid) {
        return 0.0f;
    }
    if (float* const known = m_impl->asciiKernings.Find(previous, next)) {
        if (std::isnan(*known)) {
            *known = m_impl->ReadKerning(previous, next);
        }
        return *known;
    }

    const std::uint64_t pair = (static_cast<std::uint64_t>(previous) << 32) | static_cast<std::uint64_t>(next);
    const auto [entry, added] = m_impl->kernings.try_emplace(pair, 0.0f);
    if (added) {
        entry->second = m_impl->ReadKerning(previous, next);
    }
    return entry->second;
}

/// @see https://github.com/nothings/stb/blob/master/stb_truetype.h stbtt_GetCodepointHMetrics: advance はフォント単位で取得する。
// 文字を 1 つ描いたあと、次の文字の位置へ進める距離 (px)。
float DynamicFontSource::GetAdvance(char32_t code) const
{
    if (!m_impl->valid) {
        return 0.0f;
    }
    int advance = 0, bearing = 0;
    stbtt_GetCodepointHMetrics(&m_impl->font, static_cast<int>(code), &advance, &bearing);
    return static_cast<float>(advance) * m_impl->scale;
}

// 指定された文字 (コードポイント) のうち、まだ無いものの SDF 画像を作ってアトラスに追加する。何か追加できれば true。
// SDF (符号付き距離場: 各画素に輪郭までの距離を記録した画像) は、拡大しても輪郭がぼやけにくいので、サイズを変えて描く文字に向く。
// 処理の順: SDF 画像を手分けして作る → 文字ごとにアトラスへ配置 → ページごとに GPU テクスチャを用意 → 書き換えた範囲だけをページごとに 1 回転送する。
bool DynamicFontSource::AddGlyphs(const std::vector<char32_t>&             codePoints,
                                  std::unordered_map<char32_t, FontGlyph>& glyphTable,
                                  std::vector<ResourceHandle<TextureTag>>& pages,
                                  ResourceManager&                         resources)
{
    if (!m_impl->valid || codePoints.empty()) {
        return false;
    }

    // 登録済みの文字と、同じ文字の 2 回目以降を除く。
    std::vector<char32_t> newCodes;
    std::unordered_set<char32_t> collected;
    for (const char32_t code : codePoints) {
        if (!glyphTable.contains(code) && collected.insert(code).second) {
            newCodes.push_back(code);
        }
    }
    if (newCodes.empty()) {
        return false;
    }

    // 画像を作るのは手分けし、アトラスへ並べるのは渡された順に 1 つずつ行う。並びは、1 文字ずつ足したときと変わらない。
    const std::vector<GlyphBitmap> bitmaps = RasterizeGlyphs(m_impl->font, m_impl->scale, newCodes);
    for (std::size_t glyphIndex = 0; glyphIndex < newCodes.size(); ++glyphIndex) {
        const char32_t code = newCodes[glyphIndex];
        const GlyphBitmap& bitmap = bitmaps[glyphIndex];

        // 送り幅はビットマップの有無に関わらず必要 (スペースなど図形を持たない文字がある)。
        int rawAdvance = 0, rawLsb = 0;
        stbtt_GetCodepointHMetrics(&m_impl->font, static_cast<int>(code), &rawAdvance, &rawLsb);

        FontGlyph glyph{};
        glyph.advance = static_cast<float>(rawAdvance) * m_impl->scale;

        // 図形を持たない文字、または配置できない文字は、送り幅だけ持つ空グリフとして登録し、次フレーム以降の再試行を防ぐ。
        const int width = bitmap.width;
        const int height = bitmap.height;
        stbrp_rect rect{};
        const bool hasShape = bitmap.pixels && width > 0 && height > 0;
        Impl::Page* target = hasShape ? m_impl->PackGlyph(rect, code, width, height) : nullptr;
        if (!target) {
            glyphTable[code] = glyph;
            continue;
        }

        // CPU バッファへ 1 行ずつ転写する。
        m_impl->BlitGlyph(*target, rect, bitmap.pixels.get(), width, height);
        const auto destX = static_cast<std::uint32_t>(rect.x);
        const auto destY = static_cast<std::uint32_t>(rect.y);

        // ページ番号は m_impl->pages のインデックス。FontAtlas の pages 配列と一致させる。
        int pageIndex = 0;
        for (std::size_t i = 0; i < m_impl->pages.size(); ++i) {
            if (m_impl->pages[i].get() == target) {
                pageIndex = static_cast<int>(i);
                break;
            }
        }

        // 文字画像の位置を、アトラス全体を 0〜1 とした UV 座標へ変換する。シェーダーがテクスチャを引くときの座標。
        const float atlasSizeF = static_cast<float>(m_impl->atlasSize);
        glyph.u0 = static_cast<float>(destX) / atlasSizeF;
        glyph.v0 = static_cast<float>(destY) / atlasSizeF;
        glyph.u1 = static_cast<float>(destX + width)  / atlasSizeF;
        glyph.v1 = static_cast<float>(destY + height) / atlasSizeF;
        glyph.width   = static_cast<float>(width);
        glyph.height  = static_cast<float>(height);
        // 画像の位置はベースライン原点からの相対値で、レイアウトは行の上端を基準に組む。yOffset へは base を足して変換する。
        glyph.xOffset = static_cast<float>(bitmap.offsetX);
        glyph.yOffset = m_impl->base + static_cast<float>(bitmap.offsetY);
        glyph.page    = pageIndex;

        glyphTable[code] = glyph;
    }

    // ページのテクスチャを必要なぶんだけ作り、FontAtlas 側の配列と長さを揃える。
    if (!m_impl->EnsurePageTextures(pages, resources)) {
        return false;
    }

    // ダーティ矩形をページごとに 1 回だけ転送する。
    m_impl->UploadDirtyRegions(resources);

    return true;
}

} // namespace fbzz::renderer
