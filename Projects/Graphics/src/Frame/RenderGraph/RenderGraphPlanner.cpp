/// @file    RenderGraphPlanner.cpp
/// @brief   RenderGraphPlanner の実装 (依存解析・カリング・実行順・資源寿命・計画の文字列化)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <utility>

namespace fbzz::renderer {

bool RenderGraphPlanner::Validate(const RenderGraphDeclaration& declaration) const
{
    std::vector<size_t> order;
    return BuildExecutionOrder(declaration, nullptr, &order);
}

bool RenderGraphPlanner::Plan(const RenderGraphDeclaration& declaration,
                              RenderGraphExecutionReport& report) const
{
    report = {};

    std::vector<size_t> order;
    if (!BuildExecutionOrder(declaration, &report.culledPasses, &order)) {
        return false;
    }

    report.executionOrder = order;
    report.lifetimes      = AnalyzeLifetimes(declaration, order);
    return true;
}

std::string RenderGraphPlanner::Describe(const RenderGraphDeclaration& declaration,
                                         const RenderGraphExecutionReport& report) const
{
    const auto passName = [&declaration](size_t passIndex) -> std::string {
        const auto& passes = declaration.Passes();
        return passIndex < passes.size() ? passes[passIndex].name : std::string("<invalid>");
    };

    std::string out = "policy ";
    out += (m_mode == RenderGraphScheduleMode::MinimizeLifetimes) ? "MinimizeLifetimes"
                                                                  : "RegistrationOrder";
    out += '\n';

    // '+' で繋がず += を並べるのは、const char* / std::string / char が混ざる長い連鎖だと
    // オーバーロード解決の候補が組み合わせで膨らむため。実際に MSVC が「'+' を std::string
    // に適用できない」と落ちた。+= の並びなら 1 手ずつ解決され足す順序もそのまま見える。
    for (size_t index = 0; index < report.executionOrder.size(); ++index) {
        out += "pass ";
        out += std::to_string(index);
        out += ' ';
        out += passName(report.executionOrder[index]);
        out += '\n';
    }

    for (const size_t passIndex : report.culledPasses) {
        out += "culled ";
        out += passName(passIndex);
        out += '\n';
    }

    for (const auto& lifetime : report.lifetimes) {
        out += "res ";
        out += lifetime.name;
        out += " first=";
        out += std::to_string(lifetime.firstPass);
        out += " last=";
        out += std::to_string(lifetime.lastPass);
        out += " alias=";
        out += std::to_string(lifetime.aliasGroup);
        out += " kind=";
        out += DescribeKind(lifetime.desc.kind);
        out += " size=";
        out += std::to_string(lifetime.desc.width);
        out += 'x';
        out += std::to_string(lifetime.desc.height);
        out += " fmt=";
        out += DescribeFormat(lifetime.desc.format);
        out += " colors=";
        out += std::to_string(lifetime.desc.colorCount);
        if (lifetime.desc.withDepth) {
            out += " depth";
        }
        if (lifetime.desc.external) {
            out += " external";
        }
        if (lifetime.desc.transient) {
            out += " transient";
        }
        if (lifetime.desc.byteSize != 0) {
            out += " bytes=";
            out += std::to_string(lifetime.desc.byteSize);
        }
        if (lifetime.desc.stride != 0) {
            out += " stride=";
            out += std::to_string(lifetime.desc.stride);
        }
        if (!lifetime.desc.allowAliasing) {
            out += " noalias";
        }
        out += '\n';
    }

    return out;
}

const char* RenderGraphPlanner::DescribeFormat(Format format)
{
    switch (format) {
    case Format::RGBA16F:
        return "RGBA16F";
    case Format::RGBA8:
        return "RGBA8";
    case Format::R11G11B10F:
        return "R11G11B10F";
    case Format::RG16F:
        return "RG16F";
    case Format::R16F:
        return "R16F";
    case Format::R8:
        return "R8";
    }
    return "?";
}

const char* RenderGraphPlanner::DescribeKind(RenderGraphResourceKind kind)
{
    switch (kind) {
    case RenderGraphResourceKind::RenderTarget:
        return "RenderTarget";
    case RenderGraphResourceKind::Texture:
        return "Texture";
    case RenderGraphResourceKind::Buffer:
        return "Buffer";
    case RenderGraphResourceKind::AccelerationStructure:
        return "AccelerationStructure";
    case RenderGraphResourceKind::Unknown:
        break;
    }
    return "Unknown";
}

std::vector<RenderGraphPlanner::PassInfo> RenderGraphPlanner::BuildPassInfos(
    const std::vector<RenderGraphPass>& passes)
{
    std::vector<PassInfo> infos;
    infos.reserve(passes.size());
    for (const auto& pass : passes) {
        PassInfo info;
        for (const auto& access : pass.accesses) {
            if (access.usage == RenderResourceUsage::Read || access.usage == RenderResourceUsage::ReadWrite) {
                info.reads.push_back(access.name);
                if (access.purpose == RenderResourceAccessPurpose::OPTIONAL_READ) {
                    info.optionalReads.insert(access.name);
                }
            }
            if (access.usage == RenderResourceUsage::Write || access.usage == RenderResourceUsage::ReadWrite) {
                info.writes.push_back(access.name);
            }
        }
        infos.push_back(std::move(info));
    }
    return infos;
}

bool RenderGraphPlanner::BuildExecutionOrder(const RenderGraphDeclaration& declaration,
                                             std::vector<size_t>* culledPasses,
                                             std::vector<size_t>* outOrder) const
{
    const auto& passes  = declaration.Passes();
    const auto& outputs = declaration.Outputs();
    const size_t passCount = passes.size();
    const auto infos = BuildPassInfos(passes);

    // 1. 書き手を登録順に集める。これがリソースの世代になる
    std::unordered_map<std::string, std::vector<size_t>> writersOf;
    for (size_t pass = 0; pass < passCount; ++pass) {
        for (const auto& write : infos[pass].writes) {
            auto& writers = writersOf[write];
            if (writers.empty() || writers.back() != pass) {
                writers.push_back(pass);
            }
        }
    }

    // 2. 読み手を世代へ束ね、RAW の依存を張る
    // readersOfGeneration[R][g] = 世代 g を読むパス。g == 0 はフレーム開始時の中身。
    std::vector<std::vector<size_t>> rawDeps(passCount);
    std::unordered_map<std::string, std::vector<std::vector<size_t>>> readersOfGeneration;
    for (const auto& [name, writers] : writersOf) {
        readersOfGeneration[name].resize(writers.size() + 1);
    }

    // 生産者の居ない読み取りは «記録するだけ» にして生存判定の後に生きているパスのぶんだけ
    // 落とす。刈られるパスの申告漏れまで Plan を失敗させると設定を切った途端に画面が出なく
    // なるため、実際に実行されるパスの申告だけを契約とする。
    std::vector<std::pair<size_t, std::string>> unresolvedReads;

    for (size_t pass = 0; pass < passCount; ++pass) {
        for (const auto& read : infos[pass].reads) {
            const auto it = writersOf.find(read);
            if (it == writersOf.end()) {
                if (!declaration.IsImportedResource(read) && !infos[pass].optionalReads.contains(read)) {
                    unresolvedReads.emplace_back(pass, read);
                }
                continue;
            }

            const auto& writers = it->second;
            size_t generation = 0;
            for (size_t index = 0; index < writers.size() && writers[index] < pass; ++index) {
                generation = index + 1;
            }

            // 自分より前に書き手が居ない場合。imported ならフレーム開始時の中身を
            // 読む意図として通す。そうでなければ最初の書き手へ繋ぐ ── ここが
            // «並べ替え» の入口で、登録位置が生産者より前でも順序を作れる。
            if (generation == 0 && !declaration.IsImportedResource(read)) {
                generation = 1;
            }

            if (generation > 0) {
                const size_t producer = writers[generation - 1];
                if (producer != pass) {
                    rawDeps[pass].push_back(producer);
                }
            }
            readersOfGeneration[read][generation].push_back(pass);
        }
    }

    // 3. 生存判定。出力へ «データが流れ込むか» だけで決める
    // RAW だけを辿るのは、WAW/WAR が «順序» の制約であって «必要性» ではないため。
    // 後続が全面的に上書きするパスは、その結果を誰も読まないなら要らない。
    std::vector<bool> live(passCount, outputs.empty());
    if (!outputs.empty()) {
        std::vector<size_t> pending;
        const auto mark = [&live, &pending](size_t pass) {
            if (live[pass]) {
                return;
            }
            live[pass] = true;
            pending.push_back(pass);
        };

        for (size_t pass = 0; pass < passCount; ++pass) {
            if (!passes[pass].allowCulling) {
                mark(pass);
            }
        }

        for (const auto& output : outputs) {
            const auto it = writersOf.find(output);
            if (it == writersOf.end() || it->second.empty()) {
                // デバッグ用。どの output resource に writer がいないか特定する。
                if (m_debugLog) {
                    m_debugLog(("RenderGraph: no live pass writes required output \""
                        + output + "\"").c_str());
                }
                return false;
            }
            // 出力に残るのは最後の世代。それを作る書き手が起点になる。
            mark(it->second.back());
        }

        while (!pending.empty()) {
            const size_t pass = pending.back();
            pending.pop_back();
            for (const size_t dep : rawDeps[pass]) {
                mark(dep);
            }
        }
    }

    for (const auto& [pass, read] : unresolvedReads) {
        if (!live[pass]) {
            continue;
        }
        // デバッグ用。どのリソースに producer がいないか特定する。
        if (m_debugLog) {
            m_debugLog(("RenderGraph: pass \"" + passes[pass].name
                + "\" reads \"" + read
                + "\" but no pass writes it and it is not imported.").c_str());
        }
        return false;
    }

    if (culledPasses) {
        for (size_t pass = 0; pass < passCount; ++pass) {
            if (!live[pass]) {
                culledPasses->push_back(pass);
            }
        }
    }

    // 4. 辺を張る (生きているパスだけ)
    std::vector<std::unordered_set<size_t>> dependencies(passCount);
    const auto addEdge = [&dependencies, &live](size_t from, size_t to) {
        if (from == to || !live[from] || !live[to]) {
            return;
        }
        dependencies[to].insert(from);
    };

    for (size_t pass = 0; pass < passCount; ++pass) {
        if (!live[pass]) {
            continue;
        }
        for (const size_t dep : rawDeps[pass]) {
            addEdge(dep, pass);
        }
    }

    for (const auto& [name, writers] : writersOf) {
        // WAW: 世代の順序は登録順が決める。生きている書き手だけを鎖にする。
        std::vector<size_t> liveWriters;
        for (const size_t writer : writers) {
            if (live[writer]) {
                liveWriters.push_back(writer);
            }
        }
        for (size_t index = 1; index < liveWriters.size(); ++index) {
            addEdge(liveWriters[index - 1], liveWriters[index]);
        }

        // WAR: 世代 g を読むパスは、次の世代を書くパスより前に置く。
        const auto& generations = readersOfGeneration.at(name);
        for (size_t generation = 0; generation < writers.size(); ++generation) {
            for (const size_t reader : generations[generation]) {
                addEdge(reader, writers[generation]);
            }
        }
    }

    std::vector<std::vector<size_t>> edges(passCount);
    std::vector<size_t> indegree(passCount, 0);
    for (size_t pass = 0; pass < passCount; ++pass) {
        for (const size_t dep : dependencies[pass]) {
            edges[dep].push_back(pass);
            ++indegree[pass];
        }
    }
    // dependencies は unordered_set なので走査順が決まらない。ここで登録順へ揃える。
    for (auto& targets : edges) {
        std::sort(targets.begin(), targets.end());
    }

    // 5. トポロジカルソート
    size_t liveCount = 0;
    for (const bool isLive : live) {
        if (isLive) {
            ++liveCount;
        }
    }

    std::vector<size_t> ready;
    for (size_t pass = 0; pass < passCount; ++pass) {
        if (live[pass] && indegree[pass] == 0) {
            ready.push_back(pass);
        }
    }

    // MinimizeLifetimes の帳簿。remainingUses が 0 になった時点でそのリソースは死ぬ。
    std::unordered_map<std::string, size_t> remainingUses;
    std::vector<std::vector<std::string>> touches(passCount);
    if (m_mode == RenderGraphScheduleMode::MinimizeLifetimes) {
        for (size_t pass = 0; pass < passCount; ++pass) {
            if (!live[pass]) {
                continue;
            }
            // ブラックボードは GPU 資源ではないので、寿命の最小化の対象にしない。
            std::unordered_set<std::string> unique;
            for (const auto& read : infos[pass].reads) {
                if (!IsBlackboardName(read)) {
                    unique.insert(read);
                }
            }
            for (const auto& write : infos[pass].writes) {
                if (!IsBlackboardName(write)) {
                    unique.insert(write);
                }
            }
            touches[pass].assign(unique.begin(), unique.end());
            std::sort(touches[pass].begin(), touches[pass].end());
            for (const auto& name : touches[pass]) {
                ++remainingUses[name];
            }
        }
    }
    std::unordered_set<std::string> aliveResources;

    outOrder->reserve(liveCount);
    while (!ready.empty()) {
        size_t chosen = 0;
        if (m_mode == RenderGraphScheduleMode::MinimizeLifetimes) {
            long long bestScore = 0;
            for (size_t index = 0; index < ready.size(); ++index) {
                long long allocated = 0;
                long long released  = 0;
                for (const auto& name : touches[ready[index]]) {
                    if (!aliveResources.contains(name)) {
                        ++allocated;
                    }
                    if (remainingUses[name] == 1) {
                        ++released;
                    }
                }
                const long long score = allocated - released;
                if (index == 0 || score < bestScore
                    || (score == bestScore && ready[index] < ready[chosen])) {
                    bestScore = score;
                    chosen    = index;
                }
            }
        } else {
            // 依存が同じなら常に登録順が最小のものを出す。
            // これにより «申告が正しければ実行順は登録順に一致する» が保たれる。
            for (size_t index = 1; index < ready.size(); ++index) {
                if (ready[index] < ready[chosen]) {
                    chosen = index;
                }
            }
        }

        const size_t pass = ready[chosen];
        ready[chosen] = ready.back();
        ready.pop_back();
        outOrder->push_back(pass);

        if (m_mode == RenderGraphScheduleMode::MinimizeLifetimes) {
            for (const auto& name : touches[pass]) {
                aliveResources.insert(name);
                if (--remainingUses[name] == 0) {
                    aliveResources.erase(name);
                }
            }
        }

        for (const size_t next : edges[pass]) {
            if (--indegree[next] == 0) {
                ready.push_back(next);
            }
        }
    }

    if (outOrder->size() != liveCount) {
        // 依存が循環すると indegree が 0 に戻らないパスが残る。
        if (m_debugLog) {
            m_debugLog("RenderGraph: dependency cycle detected - some passes never became ready.");
        }
        return false;
    }
    return true;
}

bool RenderGraphPlanner::IsBlackboardName(const std::string& name)
{
    return name.starts_with(BLACKBOARD_RESOURCE_PREFIX);
}

std::vector<RenderGraphResourceLifetime> RenderGraphPlanner::AnalyzeLifetimes(
    const RenderGraphDeclaration& declaration, const std::vector<size_t>& order)
{
    const auto infos = BuildPassInfos(declaration.Passes());
    const auto& resources = declaration.Resources();
    std::unordered_map<std::string, RenderGraphResourceLifetime> byName;
    for (size_t orderIndex = 0; orderIndex < order.size(); ++orderIndex) {
        const size_t passIndex = order[orderIndex];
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

        for (const auto& read : infos[passIndex].reads) {
            touch(read);
        }
        for (const auto& write : infos[passIndex].writes) {
            touch(write);
        }
    }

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
    std::vector<AliasGroupState> groups;
    for (auto& lifetime : lifetimes) {
        if (lifetime.desc.external || !lifetime.desc.transient || !lifetime.desc.allowAliasing ||
            lifetime.desc.kind == RenderGraphResourceKind::AccelerationStructure) {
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
