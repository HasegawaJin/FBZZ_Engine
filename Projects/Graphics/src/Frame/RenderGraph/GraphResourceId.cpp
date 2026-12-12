/// @file    GraphResourceId.cpp
/// @brief   番号付きの資源名 (GraphResourceSeries::At) を作り、プロセスの終わりまで生きる表へ登録する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>

#include <deque>
#include <map>
#include <mutex>
#include <string>

namespace fbzz::renderer {

namespace {

/// @brief 番号付きの資源名の表。前置きごとに、番号の順で名前を並べる。
/// @note 名前は std::deque に置く。deque は末尾へ足しても既存の要素の位置が動かないので、返した std::string_view が無効にならない。
struct IndexedNameTable {
    std::mutex mutex; ///< 表全体を守る。描画スレッドと、テスト・ツールのスレッドが同時に名前を作っても、表の作り替えが重ならないようにする。
    std::map<std::string, std::deque<std::string>, std::less<>> namesByPrefix; ///< 前置き → 番号順の名前。std::less<> で std::string_view のまま引ける。
};

/// @brief プロセスに 1 つの表。最初に使ったときに作り、プロセスの終わりまで解放しない (返した名前を最後まで有効に保つため)。
IndexedNameTable& Table()
{
    static IndexedNameTable table;
    return table;
}

} // namespace

std::string_view InternIndexedGraphResourceName(std::string_view prefix, size_t index)
{
    // 描画スレッドから呼ばれる (パスの申告と実体の取り出し)。テストやツールが別のスレッドから呼んでもよいように、表の読み書きは常にロックの中で行う。
    // ロックを取らないと、あるスレッドが名前を足して表を作り替えている途中を、別のスレッドが読んでしまう (データ競合)。
    auto& table = Table();
    const std::lock_guard lock(table.mutex);

    // 前置きの行を探し、無ければ作る。
    auto row = table.namesByPrefix.find(prefix);
    if (row == table.namesByPrefix.end()) {
        row = table.namesByPrefix.emplace(std::string(prefix), std::deque<std::string>{}).first;
    }

    // 番号 index まで名前が無ければ、足りない番号の名前をまとめて作る (番号と並びの位置を一致させる)。
    auto& names = row->second;
    while (names.size() <= index) {
        names.push_back(std::string(prefix) + std::to_string(names.size()));
    }
    return names[index];
}

} // namespace fbzz::renderer
