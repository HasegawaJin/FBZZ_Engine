/// @file    RenderGraphExecutor.cpp
/// @brief   RenderGraphExecutor の実装 (実行順でのパス呼び出しと計測)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphExecutor.hpp>

#include <chrono>

namespace fbzz::renderer {

void RenderGraphExecutor::Execute(const RenderGraphDeclaration& declaration,
                                  RenderGraphExecutionReport& report,
                                  const PassRunFn& executePass) const
{
    // 1 フレームの最後の段。Plan が決めた実行順 (report.executionOrder) どおりに、各パスの記録処理を呼び出す。
    // パスごとに CPU 側の経過時間を測って report.profiles に残し、CPU / GPU のプロファイラーにも区間を通知する。
    // executePass が渡されていればそれを優先し、無ければパス自身が持つ execute を呼ぶ。どちらも無いパスは飛ばす。

    // 前フレームの計測結果を捨てる。このフレームの分だけを入れ直す。
    report.profiles.clear();
    // Plan が依存関係を満たすように並べた順で 1 パスずつ処理する。
    for (size_t passIndex : report.executionOrder) {
        const auto& pass = declaration.Passes()[passIndex];
        if (executePass || pass.execute) {
            // パスの CPU 時間を測り始める。steady_clock は時計の巻き戻りがなく、経過時間の計測向き。
            const auto start = std::chrono::steady_clock::now();
            // プロファイラー (CPU 用と GPU 用) に「このパスの区間が始まる」と知らせる。GPU 側は区間の前後にタイムスタンプを打つ用途。
            if (m_profilerBegin) {
                m_profilerBegin(pass.name);
            }
            if (m_gpuProfilerBegin) {
                m_gpuProfilerBegin(pass.name);
            }

            // 実際の描画コマンドの記録。外から渡された実行関数 (パス番号で振り分ける) があればそれを、無ければパス固有の関数を呼ぶ。
            if (executePass) {
                executePass(passIndex);
            } else {
                pass.execute();
            }

            // 区間の終了通知。開始と逆順 (GPU → CPU) で閉じ、入れ子が崩れないようにする。
            if (m_gpuProfilerEnd) {
                m_gpuProfilerEnd(pass.name);
            }
            if (m_profilerEnd) {
                m_profilerEnd(pass.name);
            }
            // 経過時間をミリ秒 (小数) で求めてパス名と一緒に記録する。デバッグ UI のパス別時間表示の元になる。
            const auto end = std::chrono::steady_clock::now();
            const std::chrono::duration<double, std::milli> elapsed = end - start;
            report.profiles.push_back({ pass.name, elapsed.count() });
            // パスの記録が終わったことを通知する。RenderPipeline はこのフックでパス単位のキャプチャ (RenderPassCapture) を取る。
            if (m_passCompleted) {
                m_passCompleted(passIndex);
            }
        }
    }
}

} // namespace fbzz::renderer
