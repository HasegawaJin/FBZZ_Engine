/// @file    TextureStreamCache.hpp
/// @brief   テクスチャの品質段を独立したチャンクに分けて持つキャッシュ (.fztc)。
/// @author  Hasegawa Jin
/// @date    2026-09-19

/// @note 元画像 (PNG 等) は索引を持たず、低い品質段だけが要るときも全体を展開するしかない。
/// @note 一度展開した結果を品質段ごとのチャンクへ書いておき、以後は要るチャンクだけを読む。
/// @see Docs/design/asset-streaming.md «常駐予算とストリーミング»
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Engine/Format/FzChunkFormat.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <cstdint>
#include <stop_token>
#include <string>
#include <vector>

namespace fbzz::asset::texturecache {

/// @note .fztc の中身の種類。
inline constexpr uint32_t kContentKind = MakeFourCC('T', 'X', 'Q', 'L');
/// @note 付帯情報チャンクの ID。品質段のチャンクは 0 から番号を振る。
inline constexpr uint32_t kMetaChunkId = 0xFFFFFFFFu;
/// @note 展開規則の版。展開や縮小のやり方を変えたら上げる (古いキャッシュを捨てさせる)。
inline constexpr uint32_t kDecodeRulesVersion = 3;

/// @brief 元画像の大きさ・更新時刻・ミップ生成と圧縮の設定から世代を作る。どれかが変われば別の値になる。
/// @note 最大辺 (maxSize) だけは含めない。上限を変えても縮み方が同じ画像のキャッシュを残すため、ReadQuality が段の大きさで確かめる。
[[nodiscard]] FBZZ_ENGINE_API uint64_t MakeSourceStamp(uint64_t sourceSize, int64_t sourceWriteTime,
    const renderer::TextureMipSettings& settings = {});

/// @brief 元画像パスからキャッシュのファイル名 (拡張子込み) を作る。大小と区切り文字の違いは同じ名前になる。
[[nodiscard]] FBZZ_ENGINE_API std::string CacheFileName(const std::string& sourcePath);
/// @brief 元画像を展開し、ミップ生成とブロック圧縮を済ませた全品質段をキャッシュへ書き出す。
/// @param[in] sourcePath 元画像のパス。
/// @param[in] cachePath 書き出し先 (.fztc)。完成してから置き換える。
/// @param[in] sourceStamp MakeSourceStamp で作った元画像の世代。
/// @param[in] settings ミップ生成と圧縮の設定。
/// @param[in] threadCount 圧縮に使うスレッドの数。呼び出したスレッドを含む。
/// @param[in] stop 停止要求。受けると書き出さずに false を返す。
/// @param[out] outError 失敗・中断の理由。
/// @note スレッドセーフ。BC7 は 1 スレッドで数十秒かかることがある。
[[nodiscard]] FBZZ_ENGINE_API bool Bake(const std::string& sourcePath, const std::string& cachePath, uint64_t sourceStamp,
    const renderer::TextureMipSettings& settings, uint32_t threadCount, std::stop_token stop, std::string& outError);
/// @brief 配布先の元画像の隣に品質キャッシュを生成する。対応外の拡張子・ネイティブ DDS は何もせず成功する。
/// @note 出力先で世代を計算するため、開発 PC の絶対パスへ依存しない。
/// @param[in] settingsSourcePath 空でなければコピー元の画像パス。meta のコピー順に依存せず生成設定を取得する。
[[nodiscard]] FBZZ_ENGINE_API bool BakeDistributionTexture(const std::string& sourcePath, std::string& outError,
    const std::string& settingsSourcePath = {});

/// @brief 全段展開した画像から、品質段ごとの表現を作る。
/// @note ミップ付きの画像は «q 段目以降のミップ列»、1 段の画像は «q 回縮小した 1 段» が品質段 q の表現。
/// @note 自動ミップ生成を行う画像は PrepareTextureMipmaps の結果を渡し、同期経路と同じ列から選ぶ。
/// @note BC7 では先頭の段が 4 の倍数の大きさになる範囲まで。それより小さい段を求めても、収まる段から返す。
[[nodiscard]] FBZZ_ENGINE_API renderer::DecodedTextureMips SelectQuality(const renderer::DecodedTextureMips& full, AssetQuality quality);

/// @brief 全品質段を書き出すときの最低の段。4 で縦横 1/16 まで。
inline constexpr AssetQuality LOWEST_QUALITY = 4;

/// @brief 全品質段 [0, lowest] を書き出す。書けなくても読み込みは続けてよい (キャッシュは任意)。
[[nodiscard]] FBZZ_ENGINE_API bool Write(const std::string& cachePath, uint64_t sourceStamp,
                         const renderer::DecodedTextureMips& full, AssetQuality lowest);

/// @brief 品質段 quality の表現だけをキャッシュから読む。
/// @return キャッシュが無い・古い・壊れている・その段を持たない・別の最大辺で縮めてあるなら false。
/// @param[out] outBytesRead 実際にディスクから読んだバイト数 (null 可)。
/// @param[in] maxSize 今の設定の最大辺 (TextureMipSettings::maxSize)。
[[nodiscard]] FBZZ_ENGINE_API bool ReadQuality(const std::string& cachePath, uint64_t sourceStamp, AssetQuality quality,
                               renderer::DecodedTextureMips& out, uint64_t* outBytesRead = nullptr, uint32_t maxSize = 0);

} // namespace fbzz::asset::texturecache
