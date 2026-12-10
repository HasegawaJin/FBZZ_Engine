/// @file    RenderGraphExecutor.hpp
/// @brief   グラフの実行: 計画済みの実行順でパスを呼び、CPU/GPU の計測フックを回して計測結果を残す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実行順は決めない (RenderGraphPlanner の結果を使う)。資源の束縛 (RenderResourceRegistry → PassResources) は
/// @note パス本体を呼ぶ側 (RenderPipeline が渡す executePass) が行い、ここはその呼び出しと計測の枠だけを持つ。
#pragma once

#include <Core/Util/FunctionRef.hpp>
#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

#include <cstddef>
#include <functional>
#include <string_view>

namespace fbzz::renderer {

/// @brief 実行順に従ってパスを呼び出し、計測する。
class RenderGraphExecutor {
public:
    /// @brief パス名を受け取る計測フック。
    using NameHookFn = std::function<void(std::string_view)>;

    /// @brief パスの添字を受け取る完了フック。
    using IndexHookFn = std::function<void(size_t)>;

    /// @brief パスの呼び出しを差し替える関数。添字は宣言のパス番号。
    /// @note Execute の間だけ借りる参照 (util::FunctionRef)。毎フレーム作るラムダでも確保が起きない。
    using PassRunFn = util::FunctionRef<void(size_t)>;

    /// @brief CPU の計測フックを設定する。
    /// @param[in] begin パス本体の直前に呼ぶ。
    /// @param[in] end パス本体の直後に呼ぶ。
    void SetProfilerHooks(NameHookFn begin, NameHookFn end)
    {
        m_profilerBegin = std::move(begin);
        m_profilerEnd = std::move(end);
    }

    /// @brief GPU 専用の計測フックを設定する。CPU フックとは独立している。
    /// @param[in] begin パス本体の直前に呼ぶ。
    /// @param[in] end パス本体の直後に呼ぶ。
    void SetGpuProfilerHooks(NameHookFn begin, NameHookFn end)
    {
        m_gpuProfilerBegin = std::move(begin);
        m_gpuProfilerEnd = std::move(end);
    }

    /// @brief パスの完了フックを設定する。計測終了後、次のパスによる上書き前に呼ばれ、除外されたパスでは呼ばれない。
    /// @param[in] hook 完了したパスの添字を受け取る関数。コールバックからグラフを変更しないこと。
    void SetPassCompletedHook(IndexHookFn hook) { m_passCompleted = std::move(hook); }

    /// @brief 計画済みの実行順でパスを呼ぶ。
    /// @param[in] declaration 登録済みのパス (名前と本体)。
    /// @param[in,out] report Plan 済みの結果。executionOrder を読み、profiles を作り直す。
    /// @param[in] executePass 空でなければ、各パスの execute の代わりに添字を渡して呼ぶ。
    /// @note 呼ぶパスは executePass か pass.execute のどちらかが有るものだけ。どちらも無いパスは飛ばし、計測にも載せない。
    FBZZ_GRAPHICS_API void Execute(const RenderGraphDeclaration& declaration,
                                   RenderGraphExecutionReport& report,
                                   const PassRunFn& executePass) const;

private:
    NameHookFn m_profilerBegin; ///< パス記録を CPU で計測する際の開始フック。
    NameHookFn m_profilerEnd; ///< パス記録を CPU で計測する際の終了フック。
    NameHookFn m_gpuProfilerBegin; ///< GPU のパス計測を開始するフック。
    NameHookFn m_gpuProfilerEnd; ///< GPU のパス計測を終了するフック。
    IndexHookFn m_passCompleted; ///< パス記録が終わったときに宣言のパス番号を受け取るフック。
};

} // namespace fbzz::renderer
