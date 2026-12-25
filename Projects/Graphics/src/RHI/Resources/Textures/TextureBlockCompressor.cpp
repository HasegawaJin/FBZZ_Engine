/// @file    TextureBlockCompressor.cpp
/// @brief   展開済みのミップ列を DirectXTex で BC7 へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-12-19
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <DirectXTex.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::renderer {

namespace {

constexpr std::size_t PIXEL_BYTES = 4; ///< RGBA8 の 1 画素のバイト数。
constexpr std::size_t BLOCK_ROW_BYTES = TEXTURE_BLOCK_SIZE * PIXEL_BYTES; ///< ブロック内の横 4 画素のバイト数。
constexpr std::size_t BLOCK_PIXEL_BYTES = BLOCK_ROW_BYTES * TEXTURE_BLOCK_SIZE; ///< 変換前の 1 ブロックのバイト数。
constexpr std::size_t BC7_BLOCK_BYTES = TextureMipBytes(TexturePixelFormat::BC7, TEXTURE_BLOCK_SIZE, TEXTURE_BLOCK_SIZE); ///< 変換後の 1 ブロックのバイト数。
constexpr std::size_t BLOCKS_PER_BATCH = 64; ///< まとめて変換するブロック数。スレッドへの分配と、停止要求を確かめる単位。

using BlockPixels = std::array<std::uint8_t, BLOCK_PIXEL_BYTES>; ///< 変換前の 4x4 画素 (RGBA8)。
using BlockBytes = std::array<std::uint8_t, BC7_BLOCK_BYTES>; ///< 変換後の 1 ブロック。

/// @brief 同じ模様のブロックを見つけるためのハッシュ。
struct BlockPixelsHash {
    std::size_t operator()(const BlockPixels& block) const
    {
        const auto characters = std::bit_cast<std::array<char, BLOCK_PIXEL_BYTES>>(block);
        return std::hash<std::string_view>{}({characters.data(), characters.size()});
    }
};

/// @brief ミップの 1 段から、左上が (blockX, blockY) の 4x4 画素を取り出す。
BlockPixels ReadBlock(const DecodedTextureMips::Mip& mip, std::uint32_t blockX, std::uint32_t blockY)
{
    BlockPixels block;
    for (std::uint32_t row = 0; row < TEXTURE_BLOCK_SIZE; ++row) {
        for (std::uint32_t column = 0; column < TEXTURE_BLOCK_SIZE; ++column) {
            // 小さいミップでは 4 画素に足りない。はみ出す位置は端の画素を繰り返し、余計な色を混ぜない。
            const std::size_t x = (std::min)(blockX * TEXTURE_BLOCK_SIZE + column, mip.width - 1u);
            const std::size_t y = (std::min)(blockY * TEXTURE_BLOCK_SIZE + row, mip.height - 1u);
            std::memcpy(block.data() + row * BLOCK_ROW_BYTES + column * PIXEL_BYTES,
                        mip.pixels.data() + (y * mip.width + x) * PIXEL_BYTES, PIXEL_BYTES);
        }
    }
    return block;
}

/// @brief ブロックを横 1 列に並べた作業画像を作り、まとめて BC7 へ変換する。
/// @param[in] blocks 変換するブロック。空なら何もせず成功する。
/// @param[in] flags DirectXTex の変換方法。
/// @param[out] encoded blocks と同じ数・順の変換結果。
/// @param[out] restored encoded を画素へ戻したもの。元との差を測るために使う。空なら作らない。
/// @return DirectXTex が失敗したら false。
bool EncodeBlocks(std::span<const BlockPixels> blocks, DirectX::TEX_COMPRESS_FLAGS flags,
                  std::span<BlockBytes> encoded, std::span<BlockPixels> restored)
{
    if (blocks.empty()) {
        return true;
    }

    // DirectXTex は画像単位で変換するので、縦 4 画素の帯へブロックを左から並べる。
    const std::size_t rowPitch = blocks.size() * BLOCK_ROW_BYTES;
    std::vector<std::uint8_t> sheet(rowPitch * TEXTURE_BLOCK_SIZE);
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        for (std::size_t row = 0; row < TEXTURE_BLOCK_SIZE; ++row) {
            std::memcpy(sheet.data() + row * rowPitch + index * BLOCK_ROW_BYTES,
                        blocks[index].data() + row * BLOCK_ROW_BYTES, BLOCK_ROW_BYTES);
        }
    }

    DirectX::Image source{};
    source.width = blocks.size() * TEXTURE_BLOCK_SIZE;
    source.height = TEXTURE_BLOCK_SIZE;
    source.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    source.rowPitch = rowPitch;
    source.slicePitch = sheet.size();
    source.pixels = sheet.data();
    DirectX::ScratchImage compressed;
    if (FAILED(DirectX::Compress(source, DXGI_FORMAT_BC7_UNORM, flags, DirectX::TEX_THRESHOLD_DEFAULT, compressed))) {
        return false;
    }
    const DirectX::Image& result = *compressed.GetImage(0, 0, 0);
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        std::memcpy(encoded[index].data(), result.pixels + index * BC7_BLOCK_BYTES, BC7_BLOCK_BYTES);
    }
    if (restored.empty()) {
        return true;
    }

    // GPU が読むのと同じ画素へ戻し、呼び出し側が元の色との差を測れるようにする。
    DirectX::ScratchImage decompressed;
    if (FAILED(DirectX::Decompress(result, DXGI_FORMAT_R8G8B8A8_UNORM, decompressed))) {
        return false;
    }
    const DirectX::Image& pixels = *decompressed.GetImage(0, 0, 0);
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        for (std::size_t row = 0; row < TEXTURE_BLOCK_SIZE; ++row) {
            std::memcpy(restored[index].data() + row * BLOCK_ROW_BYTES,
                        pixels.pixels + row * pixels.rowPitch + index * BLOCK_ROW_BYTES, BLOCK_ROW_BYTES);
        }
    }
    return true;
}

/// @brief 2 つのブロックで最も大きくずれた成分の差 (0..255)。
int MaxError(const BlockPixels& a, const BlockPixels& b)
{
    int error = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        error = (std::max)(error, std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
    }
    return error;
}

/// @brief 速い変換で試し、色が目立ってずれたブロックだけを時間をかけて変換し直す。
/// @param[in] blocks 変換するブロック。
/// @param[in] tolerance 速い変換で許す成分の差 (0..255)。
/// @param[out] encoded blocks と同じ数・順の変換結果。
bool EncodeAdaptive(std::span<const BlockPixels> blocks, int tolerance, std::span<BlockBytes> encoded)
{
    // BC7_QUICK は 2 色の間を結ぶ 1 通りのモードだけを試す。単色や 2 色の境目はこれで足りる。
    std::vector<BlockPixels> restored(blocks.size());
    if (!EncodeBlocks(blocks, DirectX::TEX_COMPRESS_BC7_QUICK, encoded, restored)) {
        return false;
    }

    // 3 色以上が混ざるブロックはずれが大きい。全モードを試す変換は 10 倍以上遅いので、必要な分だけ集める。
    std::vector<std::size_t> retryIndices;
    std::vector<BlockPixels> retryBlocks;
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        if (MaxError(blocks[index], restored[index]) > tolerance) {
            retryIndices.push_back(index);
            retryBlocks.push_back(blocks[index]);
        }
    }
    std::vector<BlockBytes> retried(retryBlocks.size());
    if (!EncodeBlocks(retryBlocks, DirectX::TEX_COMPRESS_DEFAULT, retried, {})) {
        return false;
    }
    for (std::size_t i = 0; i < retryIndices.size(); ++i) {
        encoded[retryIndices[i]] = retried[i];
    }
    return true;
}

/// @brief 重複のないブロックの一覧を区切りに分け、複数のスレッドで手分けして変換する。
/// @param[in] blocks 変換するブロック。
/// @param[in] tolerance 速い変換で許す成分の差 (0..255)。
/// @param[in] threadCount 呼び出したスレッドを含む、使うスレッドの数。
/// @param[in] stop 停止要求。
/// @param[out] encoded blocks と同じ数・順の変換結果。false のときは一部だけが埋まっている。
/// @return 1 つでも変換できなければ false。停止要求で打ち切ったかどうかは、呼び出し側が stop で見分ける。
bool EncodeInParallel(std::span<const BlockPixels> blocks, int tolerance, std::uint32_t threadCount,
                      const std::stop_token& stop, std::span<BlockBytes> encoded)
{
    // 呼ばれるスレッド: CompressTextureMips を呼んだスレッド。ここで手伝いのスレッドを足し、自分も同じ仕事をする。
    // 共有する blocks は読むだけで、encoded は区切りごとに別の範囲へ書く。同じ場所に 2 つのスレッドが触れないので、ロックは要らない。
    const std::size_t batchCount = (blocks.size() + BLOCKS_PER_BATCH - 1) / BLOCKS_PER_BATCH;

    // 次に変換する区切りの番号。fetch_add は「読んで 1 足す」を分割されずに行うので、2 つのスレッドが同じ番号を取ることはない。
    // 番号を配るためだけの値で、ほかのデータの書き込み順を保証する必要がないため、最も軽い relaxed で足りる。
    /// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    std::atomic<std::size_t> nextBatch = 0;
    // どれかのスレッドが失敗したら立て、残りのスレッドを早く終わらせる。結果を読むのは全員の終了を待った後なので relaxed でよい。
    std::atomic<bool> failed = false;

    // 模様の細かい区切りほど時間がかかる。最初に等分せず、手の空いたスレッドが次の区切りを取ると、待つだけのスレッドが出にくい。
    const auto encodeBatches = [&] {
        // スレッドの本体から例外が漏れるとプロセスごと終わるので、メモリ不足などは失敗として呼び出し側へ返す。
        try {
            while (!stop.stop_requested() && !failed.load(std::memory_order_relaxed)) {
                const std::size_t batch = nextBatch.fetch_add(1, std::memory_order_relaxed);
                if (batch >= batchCount) {
                    return;
                }
                const std::size_t begin = batch * BLOCKS_PER_BATCH;
                const std::size_t count = (std::min)(BLOCKS_PER_BATCH, blocks.size() - begin);
                if (!EncodeAdaptive(blocks.subspan(begin, count), tolerance, encoded.subspan(begin, count))) {
                    failed.store(true, std::memory_order_relaxed);
                }
            }
        } catch (...) {
            failed.store(true, std::memory_order_relaxed);
        }
    };

    {
        // 新しいスレッドは普通の優先度で始まる。裏で進める呼び出し側が優先度を下げていても引き継がれないので、自分で合わせる。
        const int priority = ::GetThreadPriority(::GetCurrentThread());
        std::vector<std::jthread> helpers;
        for (std::size_t index = 1; index < threadCount && index < batchCount; ++index) {
            helpers.emplace_back([&encodeBatches, priority] {
                ::SetThreadPriority(::GetCurrentThread(), priority);
                encodeBatches();
            });
        }
        encodeBatches();
        // helpers を破棄すると、jthread が各スレッドの終了を待つ (join)。この括弧を抜けた時点で、encoded への書き込みはすべて終わり、
        // このスレッドから見える。参照で渡した nextBatch などの局所変数も、それまで生きている。
    }
    return !stop.stop_requested() && !failed.load(std::memory_order_relaxed);
}

} // namespace

/// @brief 全ミップを BC7 (4x4 画素を 16 バイトにまとめる圧縮形式) へ変換する。
/// @note GPU はこの形式のままテクスチャを読めるので、メモリが RGBA8 の 1/4 になり、描画中に読むデータ量も減る。
/// @note 塗り分けや標識の絵は同じ模様のブロックが大半を占める。重複を除いてから変換し、残りに時間を使う。
bool CompressTextureMips(DecodedTextureMips& texture, int tolerance, std::uint32_t threadCount, std::stop_token stop,
                         std::string* outError)
{
    if (texture.format != TexturePixelFormat::RGBA8 || texture.mips.size() < 2) {
        return true;
    }
    // D3D12 は、ブロック圧縮のテクスチャの 0 段目が 4 の倍数の大きさであることを求める。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/unaligned-block-texture-support Unaligned block texture support
    const DecodedTextureMips::Mip& base = texture.mips.front();
    if (base.width % TEXTURE_BLOCK_SIZE != 0 || base.height % TEXTURE_BLOCK_SIZE != 0) {
        return true;
    }

    // 全段のブロックを、重複のない一覧と「何番のブロックか」の並びに分ける。
    std::vector<BlockPixels> blocks;
    std::unordered_map<BlockPixels, std::uint32_t, BlockPixelsHash> knownBlocks;
    std::vector<std::uint32_t> blockIndices;
    for (const DecodedTextureMips::Mip& mip : texture.mips) {
        if (mip.width == 0 || mip.height == 0
            || mip.pixels.size() != TextureMipBytes(TexturePixelFormat::RGBA8, mip.width, mip.height)) {
            if (outError) {
                *outError = "Invalid pixel count in the block compression source";
            }
            return false;
        }
        const std::uint32_t columns = TextureMipRowCount(TexturePixelFormat::BC7, mip.width);
        const std::uint32_t rows = TextureMipRowCount(TexturePixelFormat::BC7, mip.height);
        for (std::uint32_t y = 0; y < rows; ++y) {
            for (std::uint32_t x = 0; x < columns; ++x) {
                const BlockPixels block = ReadBlock(mip, x, y);
                const auto [known, added] = knownBlocks.try_emplace(block, static_cast<std::uint32_t>(blocks.size()));
                if (added) {
                    blocks.push_back(block);
                }
                blockIndices.push_back(known->second);
            }
        }
    }

    std::vector<BlockBytes> encoded(blocks.size());
    if (!EncodeInParallel(blocks, tolerance, threadCount, stop, encoded)) {
        if (outError) {
            *outError = stop.stop_requested() ? "BC7 compression was canceled" : "BC7 compression failed";
        }
        return false;
    }

    // 変換結果を元の並びへ戻す。ここまで失敗が無いことを確かめてから、渡された画像を書き換える。
    std::size_t next = 0;
    for (DecodedTextureMips::Mip& mip : texture.mips) {
        mip.pixels.resize(TextureMipBytes(TexturePixelFormat::BC7, mip.width, mip.height));
        for (std::size_t offset = 0; offset < mip.pixels.size(); offset += BC7_BLOCK_BYTES) {
            std::memcpy(mip.pixels.data() + offset, encoded[blockIndices[next++]].data(), BC7_BLOCK_BYTES);
        }
    }
    texture.format = TexturePixelFormat::BC7;
    return true;
}

} // namespace fbzz::renderer
