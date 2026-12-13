/// @file    RenderGraphPlanner.cpp
/// @brief   RenderGraphPlanner の実装 (依存解析・カリング・実行順。説明は RenderGraphDescribe.cpp、資源寿命は RenderGraphLifetimes.cpp)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note レンダーグラフの「Plan」段階の実装。1 フレームの流れでは、各機能がパスを宣言し終えたあと、実行の前に 1 度走る。
/// @note やることは 3 つ: (1) パス同士の依存 (誰が書いたものを誰が読むか) を調べる、
/// @note (2) 最終出力に役立たないパスを外す (カリング)、(3) 依存を守る実行順を決め、リソースがいつからいつまで要るか (寿命) を求める。
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

#include <algorithm>
#include <limits>
#include <optional>
#include <unordered_map>
#include <utility>

namespace fbzz::renderer {


bool RenderGraphPlanner::Validate(const RenderGraphDeclaration& declaration) const
{
    // 宣言が正しく実行順にできるか (依存の循環や、書き手の居ない読み取りがないか) だけを確かめる。実行計画は保存しない。

    // 実行順は捨てる用の入れ物。カリング結果は不要なので nullptr を渡す。
    std::vector<size_t> order;
    return BuildExecutionOrder(declaration, nullptr, &order);
}

bool RenderGraphPlanner::Plan(const RenderGraphDeclaration& declaration,
                              RenderGraphExecutionReport& report) const
{
    // 実行計画を作って report に書き込む。成功すると、実行順・外したパス・リソース寿命が report に入る。
    // 失敗 (依存の循環、書き手の居ない出力や読み取りなど) のときは false を返し、実行順は空のまま (Execute はこれを見て再度失敗にする)。

    // 前回の計画を消す。
    report = {};

    // 依存解析・カリング・並べ替えを行う本体。
    std::vector<size_t> order;
    if (!BuildExecutionOrder(declaration, &report.culledPasses, &order)) {
        return false;
    }

    // 決まった実行順と、各パスを走らせるキュー・別のキューへ渡す区間を記録する。
    report.executionOrder = order;
    PlanQueues(declaration, report);
    // その順で各リソースがどのパスからどのパスまで要るか (別のキューと重なる間を含む) を求め、ヒープ上の置き場所を決める。
    report.lifetimes      = AnalyzeLifetimes(declaration, order, report.queueRuns, report.heaps);
    // 寿命と置き場所が決まったので、パスごとに出すバリアの並びを決める。計画を使い回すフレームは、この並びも使い回す。
    PlanBarriers(declaration, report);
    return true;
}

std::vector<RenderGraphPlanner::PassInfo> RenderGraphPlanner::BuildPassInfos(
    const std::vector<RenderGraphPass>& passes)
{
    // 各パスのアクセス一覧を、解析しやすい形 (読む名前の列・書く名前の列・省略可能な読み取りの集合) に変換する。
    // 結果の並びはパスの登録順と同じ。
    std::vector<PassInfo> infos;
    // パス数ぶんの要素を先に確保しておく。
    infos.reserve(passes.size());
    for (const auto& pass : passes) {
        PassInfo info;
        // 1 つのアクセスは読み・書き・両方のどれか。両方 (ReadWrite) は reads と writes の両方に入れる。
        for (const auto& access : pass.accesses) {
            if (access.usage == RenderResourceUsage::Read || access.usage == RenderResourceUsage::ReadWrite) {
                info.reads.push_back(access.name);
                // OPTIONAL_READ は「書き手が居なくてもよい読み取り」(機能が無効なら存在しないリソースなど)。後で未解決の読み取りを数えるときに除外する。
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

namespace {

/// 読み手 (登録位置 pass) がどの書き手の世代を読むかを決める。
/// 戻り値は 0 = フレーム開始時の中身、g (1 以上) = g 番目の書き手が作った世代。
size_t FindReadGeneration(const std::vector<size_t>& writers, size_t pass, bool imported)
{
    // 自分より前に登録された書き手のうち、一番新しいものの世代を読む。
    size_t generation = 0;
    for (size_t index = 0; index < writers.size() && writers[index] < pass; ++index) {
        generation = index + 1;
    }

    // 自分より前に書き手が居ない場合。imported ならフレーム開始時の中身を
    // 読む意図として通す。そうでなければ最初の書き手へ繋ぐ ── ここが
    // «並べ替え» の入口で、登録位置が生産者より前でも順序を作れる。
    if (generation == 0 && !imported) {
        generation = 1;
    }
    return generation;
}

} // namespace

RenderGraphPlanner::ReadBinding RenderGraphPlanner::BindReads(const RenderGraphDeclaration& declaration,
                                                              const std::vector<PassInfo>& infos)
{
    // 1. 書き手を登録順に集める。これがリソースの世代になる。
    // writersOf[リソース名] = そのリソースを書くパスを登録順に並べたもの。同じリソースを何度も書き直す場合、書くたびに新しい「世代」になる。
    const size_t passCount = infos.size();
    ReadBinding binding;
    binding.rawDeps.resize(passCount);
    for (size_t pass = 0; pass < passCount; ++pass) {
        for (const auto& write : infos[pass].writes) {
            auto& writers = binding.writersOf[write];
            // 同じパスが同じリソースを複数回書く申告をしても、書き手は 1 回だけ数える。
            if (writers.empty() || writers.back() != pass) {
                writers.push_back(pass);
            }
        }
    }

    // 2. 読み手を世代へ束ね、RAW の依存を張る。
    // readersOfGeneration[R][g] = 世代 g を読むパス。g == 0 はフレーム開始時の中身。
    // rawDeps[パス] = そのパスが読むデータを作った書き手 (先に実行しなければならないパス) の一覧。
    // 世代 0 (フレーム開始時の中身) と、書き手の数ぶんの世代の置き場を用意する。
    for (const auto& [name, writers] : binding.writersOf) {
        binding.readersOfGeneration[name].resize(writers.size() + 1);
    }

    // 各パスの読み取りを 1 つずつ、どの書き手の世代を読むのかに結び付ける。
    for (size_t pass = 0; pass < passCount; ++pass) {
        for (const auto& read : infos[pass].reads) {
            const auto it = binding.writersOf.find(read);
            const bool imported = declaration.IsImportedResource(read);
            // 誰も書かないリソースを読む場合。外部から持ち込まれたもの (imported) か省略可能な読み取りなら問題ない。
            // そうでなければ未解決として控えておき、あとで生きているパスのものだけエラーにする。
            // 生産者の居ない読み取りは «記録するだけ» にして生存判定の後に生きているパスのぶんだけ
            // 落とす。刈られるパスの申告漏れまで Plan を失敗させると設定を切った途端に画面が出なく
            // なるため、実際に実行されるパスの申告だけを契約とする。
            if (it == binding.writersOf.end()) {
                if (!imported && !infos[pass].optionalReads.contains(read)) {
                    binding.unresolvedReads.emplace_back(pass, read);
                }
                continue;
            }

            const size_t generation = FindReadGeneration(it->second, pass, imported);

            // 読む世代の書き手が他のパスなら、その書き手を先に実行する依存 (RAW) を記録する。
            if (generation > 0) {
                const size_t producer = it->second[generation - 1];
                if (producer != pass) {
                    binding.rawDeps[pass].push_back(producer);
                }
            }
            // この世代の読み手として登録する (後の WAR の辺で使う)。
            binding.readersOfGeneration[read][generation].push_back(pass);
        }
    }
    return binding;
}

bool RenderGraphPlanner::MarkLivePasses(const RenderGraphDeclaration& declaration,
                                        const ReadBinding& binding,
                                        std::vector<bool>& live) const
{
    // 3. 生存判定。出力へ «データが流れ込むか» だけで決める。
    // RAW だけを辿るのは、WAW/WAR が «順序» の制約であって «必要性» ではないため。
    // 後続が全面的に上書きするパスは、その結果を誰も読まないなら要らない。
    // live[パス] = そのパスを実行する必要があるか。呼び出し側が全パス false で渡す。
    const auto& passes = declaration.Passes();

    // 「生きた」と印を付けたが、その依存元をまだ辿っていないパス。
    std::vector<size_t> pending;
    // パスを生きた扱いにして、依存元をあとで辿る待ち行列へ入れる。二重登録は避ける。
    const auto mark = [&live, &pending](size_t pass) {
        if (live[pass]) {
            return;
        }
        live[pass] = true;
        pending.push_back(pass);
    };

    // カリング禁止 (allowCulling が false) のパスは、出力が使われなくても必ず実行したいので無条件で生かす。
    for (size_t pass = 0; pass < passes.size(); ++pass) {
        if (!passes[pass].allowCulling) {
            mark(pass);
        }
    }

    // 最終出力ごとに、それを最後に書くパスを起点にする。出力に書き手が居なければ計画は失敗。
    for (const auto& output : declaration.Outputs()) {
        const auto it = binding.writersOf.find(output);
        if (it == binding.writersOf.end() || it->second.empty()) {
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

    // 起点から依存元 (そのパスが読むデータを作るパス) を芋づる式に辿り、必要なパスをすべて生かす。
    // 辿られなかったパスは、最終出力に何も寄与しないので実行されない。
    while (!pending.empty()) {
        const size_t pass = pending.back();
        pending.pop_back();
        for (const size_t dep : binding.rawDeps[pass]) {
            mark(dep);
        }
    }
    return true;
}

bool RenderGraphPlanner::CheckUnresolvedReads(const std::vector<RenderGraphPass>& passes,
                                              const ReadBinding& binding,
                                              const std::vector<bool>& live) const
{
    // 控えておいた未解決の読み取りのうち、実行されるパスのものがあれば計画の失敗とする (宣言の誤りなので)。
    for (const auto& [pass, read] : binding.unresolvedReads) {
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
    return true;
}

RenderGraphPlanner::ScheduleGraph RenderGraphPlanner::BuildScheduleGraph(const ReadBinding& binding,
                                                                         const std::vector<bool>& live)
{
    // 4. 辺を張る (生きているパスだけ)。
    // dependencies[to] = パス to より先に実行しなければならないパスの集合。重複を避けるため set にしている。
    const size_t passCount = binding.rawDeps.size();
    std::vector<std::unordered_set<size_t>> dependencies(passCount);
    // 「from を to の前に実行する」辺を加える。自分自身への辺や、外れたパスとの辺は不要なので無視する。
    const auto addEdge = [&dependencies, &live](size_t from, size_t to) {
        if (from == to || !live[from] || !live[to]) {
            return;
        }
        dependencies[to].insert(from);
    };

    // RAW: 読み手は、読むデータを作った書き手の後に実行する。
    for (size_t pass = 0; pass < passCount; ++pass) {
        if (!live[pass]) {
            continue;
        }
        for (const size_t dep : binding.rawDeps[pass]) {
            addEdge(dep, pass);
        }
    }

    for (const auto& [name, writers] : binding.writersOf) {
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
        const auto& generations = binding.readersOfGeneration.at(name);
        for (size_t generation = 0; generation < writers.size(); ++generation) {
            for (const size_t reader : generations[generation]) {
                addEdge(reader, writers[generation]);
            }
        }
    }

    // 辺を「先のパス → 後のパス」の向きの一覧 (edges) に直し、各パスの「まだ終わっていない依存元の数」(indegree) を数える。
    ScheduleGraph graph;
    graph.edges.resize(passCount);
    graph.indegree.assign(passCount, 0);
    for (size_t pass = 0; pass < passCount; ++pass) {
        for (const size_t dep : dependencies[pass]) {
            graph.edges[dep].push_back(pass);
            ++graph.indegree[pass];
        }
    }
    // dependencies は unordered_set なので走査順が決まらない。ここで登録順へ揃える。
    for (auto& targets : graph.edges) {
        std::sort(targets.begin(), targets.end());
    }
    return graph;
}

RenderGraphPlanner::LifetimeBook RenderGraphPlanner::BuildLifetimeBook(const std::vector<PassInfo>& infos,
                                                                       const std::vector<bool>& live)
{
    // MinimizeLifetimes の帳簿。remainingUses が 0 になった時点でそのリソースは死ぬ。
    LifetimeBook book;
    book.touches.resize(infos.size());
    for (size_t pass = 0; pass < infos.size(); ++pass) {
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
        book.touches[pass].assign(unique.begin(), unique.end());
        std::sort(book.touches[pass].begin(), book.touches[pass].end());
        for (const auto& name : book.touches[pass]) {
            ++book.remainingUses[name];
        }
    }
    return book;
}

size_t RenderGraphPlanner::PickReadyIndex(const std::vector<size_t>& ready, const std::vector<bool>& leaders,
                                          LifetimeBook& book) const
{
    // 別のキューへ渡すパス (leaders) が実行できるなら、その中から選ぶ。
    // 別のキューのパスを早く出すほど、後に並ぶ依存の無い描画キューのパスと重なって走る時間が延びる。印が無ければ全員が候補。
    const bool leaderReady = std::any_of(ready.begin(), ready.end(), [&leaders](size_t pass) { return leaders[pass]; });
    const auto eligible = [&](size_t index) { return !leaderReady || leaders[ready[index]]; };

    std::optional<size_t> chosen;
    if (m_mode != RenderGraphScheduleMode::MinimizeLifetimes) {
        // 依存が同じなら常に登録順が最小のものを出す。
        // これにより «申告が正しければ実行順は登録順に一致する» が保たれる。
        for (size_t index = 0; index < ready.size(); ++index) {
            if (eligible(index) && (!chosen || ready[index] < ready[*chosen])) {
                chosen = index;
            }
        }
        return chosen.value_or(0);
    }

    // 寿命最小化: 新しく確保するリソースが少なく、使い終わって解放できるリソースが多いパスを優先する。
    // score = 新規に生きるリソース数 - 解放できるリソース数。小さいほど良い。同点なら登録順が早いほう。
    long long bestScore = 0;
    for (size_t index = 0; index < ready.size(); ++index) {
        if (!eligible(index)) {
            continue;
        }
        long long allocated = 0;
        long long released  = 0;
        for (const auto& name : book.touches[ready[index]]) {
            if (!book.aliveResources.contains(name)) {
                ++allocated;
            }
            if (book.remainingUses[name] == 1) {
                ++released;
            }
        }
        const long long score = allocated - released;
        if (!chosen || score < bestScore
            || (score == bestScore && ready[index] < ready[*chosen])) {
            bestScore = score;
            chosen    = index;
        }
    }
    return chosen.value_or(0);
}

bool RenderGraphPlanner::OrderPasses(const std::vector<PassInfo>& infos,
                                     const std::vector<bool>& live,
                                     const std::vector<bool>& leaders,
                                     ScheduleGraph& graph,
                                     std::vector<size_t>* outOrder) const
{
    // 5. トポロジカルソート (依存元が全部終わったパスから順に取り出して並べる方法)。
    // 生きているパスの数を数える。取り出せた数がこれと違えば、循環があったと分かる。
    const size_t passCount = live.size();
    size_t liveCount = 0;
    for (const bool isLive : live) {
        if (isLive) {
            ++liveCount;
        }
    }

    // ready = 依存元がすべて終わり、今すぐ実行してよいパス。最初は依存元の無いパス。
    std::vector<size_t> ready;
    for (size_t pass = 0; pass < passCount; ++pass) {
        if (live[pass] && graph.indegree[pass] == 0) {
            ready.push_back(pass);
        }
    }

    const bool minimizeLifetimes = m_mode == RenderGraphScheduleMode::MinimizeLifetimes;
    LifetimeBook book;
    if (minimizeLifetimes) {
        book = BuildLifetimeBook(infos, live);
    }

    outOrder->reserve(liveCount);
    // 実行可能なパスの中から 1 つずつ選んで実行順に追加していく。選び方は方針 (m_mode) による。
    while (!ready.empty()) {
        const size_t chosen = PickReadyIndex(ready, leaders, book);

        // 選んだパスを ready から取り除いて (末尾と入れ替えて pop)、実行順の末尾に加える。
        const size_t pass = ready[chosen];
        ready[chosen] = ready.back();
        ready.pop_back();
        outOrder->push_back(pass);

        // 帳簿を更新: このパスが触るリソースは生きている状態にし、残りの使用回数が 0 になったら解放済みにする。
        if (minimizeLifetimes) {
            for (const auto& name : book.touches[pass]) {
                book.aliveResources.insert(name);
                if (--book.remainingUses[name] == 0) {
                    book.aliveResources.erase(name);
                }
            }
        }

        // このパスが終わったので、後続の「待っている依存元の数」を 1 減らし、0 になったものを実行可能にする。
        for (const size_t next : graph.edges[pass]) {
            if (--graph.indegree[next] == 0) {
                ready.push_back(next);
            }
        }
    }

    // 全部並べ切れなかった = 互いを待ち合うパスがあり (循環)、実行順を決められない。
    if (outOrder->size() != liveCount) {
        // 依存が循環すると indegree が 0 に戻らないパスが残る。
        if (m_debugLog) {
            m_debugLog("RenderGraph: dependency cycle detected - some passes never became ready.");
        }
        return false;
    }
    return true;
}

bool RenderGraphPlanner::BuildExecutionOrder(const RenderGraphDeclaration& declaration,
                                             std::vector<size_t>* culledPasses,
                                             std::vector<size_t>* outOrder) const
{
    // Plan の中心。宣言から、依存を守る実行順を作る。成功なら true。
    // 流れ: 1) リソースごとの書き手を集める → 2) 読み取りを「どの書き手の結果を読むか」に結び付けて依存を作る
    //   → 3) 最終出力に必要なパスだけを残す → 4) 依存の辺を張る → 5) トポロジカルソートで順に並べる。
    // culledPasses が非 null なら、外したパスの番号を入れる。
    // 用語: RAW = 書いた後に読む (読み手は書き手の後)、WAW = 書いた後にまた書く、WAR = 読んだ後に書く。
    // どれも順序を入れ替えると結果が変わるので、この順序を守る必要がある。

    // 宣言から、パス一覧・最終出力・パスごとの読み書き一覧を取り出す。
    const auto& passes  = declaration.Passes();
    const size_t passCount = passes.size();
    const auto infos = BuildPassInfos(passes);

    // 1・2. 書き手と読み手を結び付ける。
    const ReadBinding binding = BindReads(declaration, infos);

    // 3. 生存判定。最終出力が宣言されていないときは全パスを生かす (カリングしない)。
    std::vector<bool> live(passCount, declaration.Outputs().empty());
    if (!declaration.Outputs().empty() && !MarkLivePasses(declaration, binding, live)) {
        return false;
    }
    if (!CheckUnresolvedReads(passes, binding, live)) {
        return false;
    }

    // 外れたパスの番号を呼び出し側へ返す。
    if (culledPasses) {
        for (size_t pass = 0; pass < passCount; ++pass) {
            if (!live[pass]) {
                culledPasses->push_back(pass);
            }
        }
    }

    // 4・5. 辺を張り、依存を守る順に並べる。別のキューへ渡すパスは、実行できるようになりしだい先に並べる。
    ScheduleGraph graph = BuildScheduleGraph(binding, live);
    const std::vector<bool> leaders = MarkQueueLeaders(declaration, live);
    return OrderPasses(infos, live, leaders, graph, outOrder);
}

} // namespace fbzz::renderer
