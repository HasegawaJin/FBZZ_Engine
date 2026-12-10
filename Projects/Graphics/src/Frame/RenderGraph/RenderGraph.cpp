/// @file    RenderGraph.cpp
/// @brief   RenderGraph 窓口の実装 (Clear と、Plan 済みを保証する Execute)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraph.hpp>

namespace fbzz::renderer {

void RenderGraph::Clear()
{
    // フレームの先頭 (パスの宣言を始める前) に呼ばれ、前フレームの宣言と実行結果を空にする。
    // レンダーグラフは毎フレーム宣言し直す作りなので、古いパスが残っていると二重に実行されてしまう。
    // 宣言済みのパスとリソースの使い方の一覧を消す。
    m_declaration.Clear();
    // 実行順・計測結果も初期化する。executionOrder が空に戻るので、次の Execute で必ず Plan が走る。
    m_report = {};
}

bool RenderGraph::Execute(const util::FunctionRef<void(size_t)>& executePass)
{
    // 1 フレームの流れでは「宣言 (各機能がパスを登録) → Plan (実行順を決める) → Execute (順に実行)」の最後の段。
    // Plan がまだなら先に走らせ、決まった順にパスを呼び出す。計画に失敗したら何も実行せず false を返す。
    // 実行順 (executionOrder) が空 = まだ Plan していないので、ここで Plan を走らせて実行順を決める。
    // (依存関係の循環などで Plan が失敗したら、中途半端な順で実行しないよう false で戻る。)
    if (m_report.executionOrder.empty()) {
        if (!Plan()) {
            return false;
        }
    }

    // 決まった順にパスを呼び、各パスの CPU 時間などを m_report に記録する。
    m_executor.Execute(m_declaration, m_report, executePass);
    return true;
}

} // namespace fbzz::renderer
