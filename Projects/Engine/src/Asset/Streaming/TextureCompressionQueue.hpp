/// @file    TextureCompressionQueue.hpp
/// @brief   テクスチャのブロック圧縮を、読み込みを待たせずに専用スレッドで進める。
/// @author  Hasegawa Jin
/// @date    2026-12-19
#pragma once
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_set>

namespace fbzz::asset {

/// @brief 圧縮済みキャッシュを作る依頼 1 件。
struct TextureCompressionRequest {
    std::string sourcePath; ///< 元画像のパス。
    std::string cachePath; ///< 圧縮した品質段を書き出す .fztc のパス。
    std::uint64_t sourceStamp = 0; ///< 依頼した時点の元画像の世代。途中で画像が変わったキャッシュは、読む側が世代の不一致で捨てる。
    renderer::TextureMipSettings settings; ///< 最大辺・ミップ生成・圧縮の設定。
};

/// @brief 依頼を 1 件ずつ圧縮し、次の読み込みから使えるキャッシュを残す。
/// @note BC7 への変換は 1 枚に数秒から数十秒かかる。読み込み用のワーカー枠を占めないよう、専用のスレッドで行う。
/// @note 変換中は優先度の低いスレッドを足し、コアの 4 分の 1 まで使う。
/// @note 破棄すると実行中の圧縮を中断して待つ。終わらなかった依頼は、次にその画像を読むときに受け付け直す。
/// @see Docs/design/asset-streaming.md «BC7 のブロック圧縮»
class TextureCompressionQueue final {
public:
    /// @brief 依頼を積んで戻る。キャッシュ・世代・最大辺が同じ依頼は、終わった後でも二度は受け付けない。
    /// @note どのスレッドからも呼べる。
    void Request(TextureCompressionRequest request);

private:
    void Run(std::stop_token stop);

    std::mutex m_mutex; ///< m_requests、m_accepted、m_worker の起動を守る。
    std::condition_variable_any m_wake; ///< 依頼の追加で作業スレッドを起こす。
    std::deque<TextureCompressionRequest> m_requests; ///< 未着手の依頼。古い順に処理する。
    std::unordered_set<std::string> m_accepted; ///< 受け付けたキャッシュ・世代・最大辺の組。失敗した画像を読むたびに試し直さないためにも使う。
    std::jthread m_worker; ///< 最初の依頼で起動する。ほかのメンバーより先に止まるよう最後に置く。
};

} // namespace fbzz::asset
