/// @file    PipelineRequest.cpp
/// @brief   PSO 要求のハッシュと、要求の重複を除く窓口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/State/PipelineRequest.hpp>

#include <functional>

namespace fbzz::renderer {

// 先行コンパイル要求を、重複判定用のハッシュ値 (内容を 1 つの数字にまとめたもの) にする。
// シェーダー・PSO・描画先・トポロジーなど、パイプラインの違いを生む項目をすべて混ぜる。
// 1000003 は大きめの素数で、項目を順に混ぜても値が偏りにくくするために掛けている。
size_t PipelineRequestHash::operator()(const PipelineRequest& request) const
{
    // ハンドルは「番号 (id)」と「世代 (gen)」の組。同じ番号でも世代が違えば別のリソースなので両方混ぜる。
    size_t hash = std::hash<uint32_t>{}(request.shader.id);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.shader.gen);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.pipelineState.id);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.pipelineState.gen);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.target.id);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.target.gen);
    // 頂点のつなぎ方 (三角形・線など) と、メッシュシェーダー使用の有無も、別のパイプラインになるので混ぜる。
    hash = hash * 1000003u ^ static_cast<size_t>(request.topology);
    hash = hash * 1000003u ^ static_cast<size_t>(request.meshShader);
    // 描画先のレイアウト (色の枚数・形式・深度の向きなど) が指定されていれば、それも混ぜる。
    if (request.layout) {
        const PipelineTargetLayout& layout = *request.layout;
        hash = hash * 1000003u ^ static_cast<size_t>(layout.colorCount + 1u);
        hash = hash * 1000003u ^ static_cast<size_t>(layout.reversedZ);
        hash = hash * 1000003u ^ static_cast<size_t>(layout.withStencil);
        // 色フォーマットの配列は固定長なので、範囲を超えないように使う数を上限で切る。
        const uint32_t used = layout.colorCount < PipelineTargetLayout::MAX_COLOR ? layout.colorCount : PipelineTargetLayout::MAX_COLOR;
        for (uint32_t index = 0; index < used; ++index) {
            hash = hash * 1000003u ^ static_cast<size_t>(layout.colorFormats[index]);
        }
    }
    return hash;
}

// 先行コンパイル要求を 1 件登録する。登録できたら true、無効な要求か重複なら false を返す。
// 同じ要求が毎フレーム来ても、コンパイルの依頼は 1 回で済むようにしている。
bool PipelineRequestSink::Add(const PipelineRequest& request)
{
    // シェーダーか PSO のハンドルが無効なら、作るものが無いので受け付けない。
    if (!request.shader.IsValid() || !request.pipelineState.IsValid()) {
        return false;
    }
    // 既に登録済みの要求なら、二重に依頼しない。
    if (!m_seen.insert(request).second) {
        return false;
    }
    m_requests.push_back(request);
    return true;
}

// 溜めた要求と重複判定の記録をすべて消す。次のまとまりの要求を受け付ける前に呼ぶ。
void PipelineRequestSink::Clear()
{
    m_requests.clear();
    m_seen.clear();
}

} // namespace fbzz::renderer
