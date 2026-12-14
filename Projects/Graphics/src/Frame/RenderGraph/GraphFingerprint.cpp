/// @file    GraphFingerprint.cpp
/// @brief   描画グラフの構成を畳む FNV-1a の累積器の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include <Graphics/Frame/RenderGraph/GraphFingerprint.hpp>

namespace fbzz::renderer {

void GraphFingerprint::MixBytes(const void* data, size_t size)
{
    // 指紋 (グラフの構成を表すハッシュ値) へ、バイト列を混ぜる。FNV-1a (1 バイトずつ XOR して素数を掛ける単純なハッシュ法) を使う。
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i) {
        m_value ^= bytes[i];
        m_value *= ::fbzz::util::FNV1A_64_PRIME;
    }
}

void GraphFingerprint::MixString(std::string_view text)
{
    // 文字列を指紋へ混ぜる。末尾に区切りの文字を足して、"ab"+"c" と "a"+"bc" が同じ値にならないようにする。
    MixBytes(text.data(), text.size());
    const char separator = '\0';
    MixBytes(&separator, 1);
}

void GraphFingerprint::MixResource(std::string_view name, const RenderGraphResourceDesc& desc)
{
    // 資源の名前と、大きさ・形式などの記述を指紋へ混ぜる。画面サイズが変わったときに、指紋が変わって計画を作り直せるようにする。
    MixString(name);
    // 型ごとの大きさでそのまま混ぜる。順序を変えると指紋が変わるので、宣言の順に並べる。
    const auto mix = [this](const auto&... values) { (MixBytes(&values, sizeof(values)), ...); };
    mix(desc.kind, desc.width, desc.height, desc.format, desc.colorCount, desc.withDepth, desc.external, desc.transient,
        desc.byteSize, desc.stride, desc.allowAliasing, desc.withStencil, desc.reversedZ, desc.owned);
}

void GraphFingerprint::MixOutput(std::string_view name)
{
    // 出力の名前 (または方針を表す文字列) を指紋へ混ぜる。
    MixString(name);
}

uint64_t GraphFingerprint::HashPass(std::string_view name, bool allowCulling,
                                    const std::vector<RenderResourceAccess>& accesses, GraphQueue queue)
{
    // 1 つのパスの申告だけを、新しい累積器で FNV-1a に畳む。パスの並びの途中の値には依存しない。
    // 望むキューも混ぜる。キューが変われば区間と待つ位置 (と実行順) が変わるので、計画を作り直す必要がある。
    GraphFingerprint single;
    single.MixString(name);
    single.MixBytes(&allowCulling, sizeof(allowCulling));
    single.MixBytes(&queue, sizeof(queue));
    for (const auto& access : accesses) {
        single.MixString(access.name);
        single.MixBytes(&access.usage, sizeof(access.usage));
        single.MixBytes(&access.purpose, sizeof(access.purpose));
    }
    return single.Value();
}

void GraphFingerprint::MixPassHash(uint64_t passHash)
{
    // パス 1 つぶんの値を、並びの中の 1 要素として混ぜる。順序が変われば結果も変わる (FNV-1a は順序に依存する)。
    MixBytes(&passHash, sizeof(passHash));
}

void GraphFingerprint::MixPass(std::string_view name, bool allowCulling,
                               const std::vector<RenderResourceAccess>& accesses, GraphQueue queue)
{
    // パスの名前・カリング許可・資源へのアクセス・望むキューを指紋へ混ぜる。
    MixPassHash(HashPass(name, allowCulling, accesses, queue));
}

} // namespace fbzz::renderer
