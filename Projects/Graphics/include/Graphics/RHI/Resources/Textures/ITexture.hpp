/// @file    ITexture.hpp
/// @brief   Texture の抽象インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note SRV / UAV などのネイティブ表現を上位から隠す。
/// @note ファイル読み込みと生成は ResourceManager / AssetManager 経由にする。
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace fbzz::renderer
{
    /// @note 動的テクスチャ (CPU から部分更新できるテクスチャ) のピクセル形式。
    /// @note フォントアトラスのカバレッジ / SDF は 1 チャンネルで足りる。RGBA8 固定だと
    /// @note       2048x2048 アトラスで 16MB 無駄になるため R8 を選べるようにしておく。
    enum class DynamicTextureFormat
    {
        R8,      ///< 単一チャンネル 8bit。シェーダーからは .r で読む
        RGBA8,   ///< 4 チャンネル 8bit
    };

    /// @brief CPU から GPU へ送るミップ連鎖の画素形式。
    enum class TexturePixelFormat : std::uint8_t
    {
        RGBA8,   ///< 1 画素 4 バイト。
        BC7,     ///< 4x4 画素を 16 バイトにまとめるブロック圧縮。1 画素あたり 1 バイトで、RGBA の意味は RGBA8 と同じ。
    };

    /// @brief ブロック圧縮の 1 ブロックが覆う縦横の画素数。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/bc7-format BC7 format
    inline constexpr std::uint32_t TEXTURE_BLOCK_SIZE = 4u;

    /// @brief 隙間なく詰めた 1 行のバイト数。BC7 の 1 行は縦 4 画素ぶんのブロックの並び。
    [[nodiscard]] constexpr std::size_t TextureMipRowBytes(TexturePixelFormat format, std::uint32_t width)
    {
        if (format == TexturePixelFormat::BC7) {
            constexpr std::size_t BLOCK_BYTES = 16u;
            return (static_cast<std::size_t>(width) + TEXTURE_BLOCK_SIZE - 1u) / TEXTURE_BLOCK_SIZE * BLOCK_BYTES;
        }
        return static_cast<std::size_t>(width) * 4u;
    }

    /// @brief 1 段を構成する行の数。BC7 では 4 に満たない端の画素も 1 行に数える。
    [[nodiscard]] constexpr std::uint32_t TextureMipRowCount(TexturePixelFormat format, std::uint32_t height)
    {
        return format == TexturePixelFormat::BC7 ? (height + TEXTURE_BLOCK_SIZE - 1u) / TEXTURE_BLOCK_SIZE : height;
    }

    /// @brief 隙間なく詰めた 1 段のバイト数。
    [[nodiscard]] constexpr std::size_t TextureMipBytes(TexturePixelFormat format, std::uint32_t width, std::uint32_t height)
    {
        return TextureMipRowBytes(format, width) * TextureMipRowCount(format, height);
    }

    /// @note CPU で焼いたミップ連鎖 1 段ぶんのデータ。1 つの連鎖の中で format を混ぜない。
    /// @note pixels は TextureMipBytes(format, width, height) バイトを指し、転送が終わるまで有効であること。
    struct TextureMipData
    {
        const std::uint8_t* pixels = nullptr; ///< 呼び出し元が所有する画素列。行の間に隙間を持たない。
        std::uint32_t       width  = 0; ///< このミップ段の横幅 [px]。
        std::uint32_t       height = 0; ///< このミップ段の高さ [px]。
        TexturePixelFormat  format = TexturePixelFormat::RGBA8; ///< pixels の形式。
    };

    /// @note bindless 非対応、またはこのテクスチャが永続ディスクリプタ枠を持たないことを表す添字。
    /// @note 0 は «ヒープ先頭の有効なディスクリプタ» なので未設定と区別できず使えない。
    inline constexpr std::uint32_t INVALID_BINDLESS_INDEX = 0xFFFFFFFFu;

    class ITexture
    {
        public:
        virtual ~ITexture() = default;

        /// @brief 幅 [px] を返す。
        virtual std::uint32_t GetWidth() const = 0;
        /// @brief 高さ [px] を返す。
        virtual std::uint32_t GetHeight() const = 0;

        /// @brief 元画像の幅 [px] を返す。縮めて載せた画像だけ、GetWidth より大きい。
        /// @note Sprite の矩形のように、元画像の画素で書いた値を UV へ直すときに使う。
        std::uint32_t GetSourceWidth() const { return m_sourceWidth != 0 ? m_sourceWidth : GetWidth(); }
        /// @brief 元画像の高さ [px] を返す。縮めて載せた画像だけ、GetHeight より大きい。
        std::uint32_t GetSourceHeight() const { return m_sourceHeight != 0 ? m_sourceHeight : GetHeight(); }
        /// @brief 元画像の大きさを控える。画像ファイルから作った側が、使い始める前に呼ぶ。
        void SetSourceSize(std::uint32_t width, std::uint32_t height)
        {
            m_sourceWidth = width;
            m_sourceHeight = height;
        }

        /// @note シェーダーが ResourceDescriptorHeap[] へ渡す永続ディスクリプタ添字。ディスクリプタ
        /// @note テーブル経路と違い、テクスチャが生きている限り不変で «テクスチャの識別子» として載せられる。
        /// @note bindless は SM 6.6 + Resource Binding Tier 3 を要求し、満たさない機械では
        /// @note       テーブル経路へ縮退する。呼び出し側は必ず INVALID を判定し、その場合は
        /// @note       DrawCall::textures 経由で束縛すること。
        /// @see Docs/design/bindless.md
        virtual std::uint32_t GetBindlessIndex() const { return INVALID_BINDLESS_INDEX; }

        /// @note 同じリソースの UAV 側の添字。SRV と UAV はディスクリプタが別物なので枠も別に取る。
        /// @note UAV を持たないテクスチャ (通常のファイル由来など) は INVALID を返す。
        virtual std::uint32_t GetBindlessUavIndex() const { return INVALID_BINDLESS_INDEX; }

        /// @note 3D テクスチャの奥行き。2D では 1 を返す。
        /// @note 奥行きを持つのはフロクセルボリュームのような一部の生成テクスチャだけで、
        /// @note       全実装に強制する意味がない。
        virtual std::uint32_t GetDepth() const { return 1u; }

        /// @brief 0 段目の 1 画素あたりのバイト数。メモリ使用量の概算に使う。
        virtual std::uint32_t GetBytesPerTexel() const { return 4u; }

        /// @note テクスチャ内の矩形領域を CPU 側のピクセルで差し替える。RenderTargetStore::CreateDynamicTexture()
        /// @note で作ったテクスチャのみ対応し、それ以外 (ファイル由来 / Immutable / RenderTarget 由来) は false。
        /// @note pixels は更新矩形左上に対応する画素へのポインタ、srcRowPitch は更新元 1 行の
        /// @note       バイト数で width * 画素サイズより大きい値を許す (部分矩形コピー用)。
        /// @note 戻った後は pixels を参照しない。前後に記録した描画との順序は保つが、GPU への転送の完了は待たない。
        /// @note 全実装に更新経路を強制すると Immutable なファイル由来テクスチャにも CPU 書き込みの
        /// @note       口が生えるため、対応するものだけが override し誤用は false で弾く。
        virtual bool UpdateRegion(std::uint32_t /*x*/, std::uint32_t /*y*/,
                                  std::uint32_t /*width*/, std::uint32_t /*height*/,
                                  const void* /*pixels*/, std::uint32_t /*srcRowPitch*/)
        {
            return false;
        }
        /// @brief 作ったばかりの動的テクスチャの中身を 0 にする。RenderTargetStore::CreateDynamicTexture が、登録した後に 1 度だけ呼ぶ。
        /// @return 0 にできたか、その命令を積めたら true。
        /// @note 前後に記録した命令との順序は UpdateRegion と同じ。中身が 0 の状態で作る実装は、何もしなくてよい。
        virtual bool ClearDynamicContents() { return true; }
        /// @note Stable CPU-authored content version, or 0 for GPU-writable/unsupported provenance. Replacement handles retain generation identity.
        virtual std::uint64_t GetContentVersion() const { return 0; }
        /// @note Ray material decoding requires immutable encoded UNORM 2D RGBA views; cube, render targets and dynamic uploads fail closed.
        virtual bool IsRayMaterialTexture() const { return false; }
        /// @note ResourceManager calls this before same-handle replacement to prevent content-version ABA. Unsupported provenance stays version 0.
        virtual void AdoptContentVersion(std::uint64_t /*previousVersion*/) {}
        /// @note Immutable, linear HDR TextureCube loaded from raw DDS; render-target and convolved cube provenance is not implied.
        virtual bool IsRayEnvironmentTexture() const { return false; }
        /// @brief 調査道具 (PIX・検証レイヤー・GPU クラッシュの報告) に出る名前を付ける。
        /// @param[in] name UTF-8 の名前。前の名前は上書きする。
        /// @note 描画先の色・深度を包んだだけのテクスチャは、描画先の名前を残すために何もしない。
        virtual void SetDebugName(std::string_view /*name*/) {}

        private:
        /// @note 描画 API によらず同じ値なので、実装ごとに持たせずここに置く。0 は GPU 上の大きさと同じことを表す。
        std::uint32_t m_sourceWidth = 0; ///< 元画像の幅 [px]。
        std::uint32_t m_sourceHeight = 0; ///< 元画像の高さ [px]。
    };
} // namespace fbzz::renderer
