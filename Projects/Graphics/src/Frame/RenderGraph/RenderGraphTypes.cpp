/// @file    RenderGraphTypes.cpp
/// @brief   RenderGraphPass の読み書き一覧の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

namespace fbzz::renderer {

std::vector<std::string> RenderGraphPass::Reads() const
{
    // このパスが「読む」リソース名の一覧を返す。レンダーグラフの Plan で「誰が書いたものを誰が読むか」
    // (パス間の依存) を調べるときに使う。読み書き両方 (ReadWrite) のものも読む側に含める。
    std::vector<std::string> result;
    // パスが宣言したリソースの使い方を 1 つずつ見て、読む用途のものだけ集める。
    for (const auto& access : accesses) {
        if (access.usage == RenderResourceUsage::Read || access.usage == RenderResourceUsage::ReadWrite) {
            result.push_back(access.name);
        }
    }
    return result;
}

std::vector<std::string> RenderGraphPass::Writes() const
{
    // このパスが「書く」リソース名の一覧を返す。書いたパスが先に実行されるよう、Plan が依存の向きを決める材料になる。
    // ReadWrite は書く側にも含める。
    std::vector<std::string> result;
    // 書く用途 (Write / ReadWrite) のリソースだけ集める。
    for (const auto& access : accesses) {
        if (access.usage == RenderResourceUsage::Write || access.usage == RenderResourceUsage::ReadWrite) {
            result.push_back(access.name);
        }
    }
    return result;
}

} // namespace fbzz::renderer
