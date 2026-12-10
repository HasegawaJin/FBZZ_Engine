/// @file    RenderGraphLifetimes.cpp
/// @brief   レンダーグラフの資源の寿命 (最初に書くパス〜最後に読むパス) の解析と、メモリを共有 (エイリアス) できる組の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <utility>


namespace fbzz::renderer {

bool RenderGraphPlanner::IsBlackboardName(const std::string& name)
{
    // リソース名がブラックボード (パス間で受け渡す小さな値の入れ物。依存解析のために "bb:" 付きの名前を持つ) のものかを名前の接頭辞で判定する。
    // ブラックボードは GPU のリソースではないので、寿命やメモリ共有の計算から除外するために使う。
    return name.starts_with(BLACKBOARD_RESOURCE_PREFIX);
}

std::vector<RenderGraphResourceLifetime> RenderGraphPlanner::AnalyzeLifetimes(
    const RenderGraphDeclaration& declaration, const std::vector<size_t>& order)
{
    // 実行順が決まったあとに、各リソースが「何番目のパスから何番目のパスまで」使われるか (寿命) を求め、
    // 寿命が重ならず同じ形のリソース同士を 1 つのメモリに重ねて使えるようにグループ分け (エイリアシング) する。
    // 中間テクスチャのメモリ使用量を減らすための計算。

    // 読み書き一覧とリソース宣言を取り出す。
    const auto infos = BuildPassInfos(declaration.Passes());
    const auto& resources = declaration.Resources();
    std::unordered_map<std::string, RenderGraphResourceLifetime> byName;
    for (size_t orderIndex = 0; orderIndex < order.size(); ++orderIndex) {
        const size_t passIndex = order[orderIndex];
        // リソースを「このパスで使った」と記録する。初めてなら開始位置を、毎回終了位置を更新する。
        auto touch = [&](const std::string& name) {
            if (IsBlackboardName(name)) {
                return;
            }
            auto& lt = byName[name];
            lt.name = name;
            if (lt.firstPass < 0) {
                lt.firstPass = static_cast<int>(orderIndex);
            }
            lt.lastPass = static_cast<int>(orderIndex);
            if (auto desc = resources.find(name); desc != resources.end()) {
                lt.desc = desc->second;
            }
        };

        // 読むリソースも書くリソースも「使った」扱いにする。
        for (const auto& read : infos[passIndex].reads) {
            touch(read);
        }
        for (const auto& write : infos[passIndex].writes) {
            touch(write);
        }
    }

    // 辞書から配列に移し、使い始めの早い順 (同じなら名前順) に並べる。
    // この順に処理すると、グループ割り当てが毎回同じ結果になる。
    std::vector<RenderGraphResourceLifetime> lifetimes;
    lifetimes.reserve(byName.size());
    for (auto& [_, lifetime] : byName) {
        lifetimes.push_back(std::move(lifetime));
    }
    std::sort(lifetimes.begin(), lifetimes.end(),
        [](const RenderGraphResourceLifetime& a, const RenderGraphResourceLifetime& b) {
            if (a.firstPass != b.firstPass) {
                return a.firstPass < b.firstPass;
            }
            return a.name < b.name;
        });

    struct AliasGroupState {
        int lastPass = (std::numeric_limits<int>::min)();  ///< エイリアス群で最後に使うパスの番号。
        RenderGraphResourceDesc desc;  ///< エイリアス群のリソース記述。
    };
    // 既存のグループのうち、最後の利用が終わっていて同じ形のものがあれば、そこへ相乗りする。無ければ新しいグループを作る。
    std::vector<AliasGroupState> groups;
    for (auto& lifetime : lifetimes) {
        if (lifetime.desc.external || !lifetime.desc.transient || !lifetime.desc.allowAliasing ||
            lifetime.desc.kind == RenderGraphResourceKind::AccelerationStructure) {
            // 外部のもの・一時でないもの・共有禁止のもの・加速構造は、メモリを共有しない (-1)。
            lifetime.aliasGroup = -1;
            continue;
        }

        int chosen = -1;
        for (size_t group = 0; group < groups.size(); ++group) {
            if (groups[group].lastPass < lifetime.firstPass &&
                CanAlias(groups[group].desc, lifetime.desc)) {
                chosen = static_cast<int>(group);
                break;
            }
        }

        if (chosen < 0) {
            chosen = static_cast<int>(groups.size());
            groups.push_back({ (std::numeric_limits<int>::min)(), lifetime.desc });
        }

        lifetime.aliasGroup = chosen;
        groups[static_cast<size_t>(chosen)].lastPass = lifetime.lastPass;
    }

    return lifetimes;
}

bool RenderGraphPlanner::CanAlias(const RenderGraphResourceDesc& a, const RenderGraphResourceDesc& b)
{
    // 2 つのリソースが同じメモリを使い回せるか。種類・大きさ・形式・出力数・深度・バッファの寸法がすべて同じで、共有が許可されていること。
    // 形が違うとメモリの大きさや使い方が合わず、貸し回した先で壊れるため厳密に比べる。
    return a.allowAliasing && b.allowAliasing &&
           a.kind != RenderGraphResourceKind::AccelerationStructure &&
           b.kind != RenderGraphResourceKind::AccelerationStructure &&
           a.kind == b.kind &&
           a.width == b.width &&
           a.height == b.height &&
           a.format == b.format &&
           a.colorCount == b.colorCount &&
           a.withDepth == b.withDepth &&
           a.byteSize == b.byteSize &&
           a.stride == b.stride;
}

} // namespace fbzz::renderer
