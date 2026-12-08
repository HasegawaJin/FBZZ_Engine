/// @file    IGpuProfiler.hpp
/// @brief   GPU のパス・ビュー計測の開始・終了と結果の取得を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を 5 つに分けた 1 つ。GpuProf で始まるメソッドだけを置く。未対応バックエンドは no-op のままでよい。
#pragma once
#include "Graphics/RHI/Diagnostics/GpuProfiler.hpp"
#include <vector>

namespace fbzz::renderer {

class IGpuProfiler {
public:
    virtual ~IGpuProfiler() = default;

    /// @note GPU プロファイリング。未対応バックエンドは no-op のままでよい。
    /// @note タイムスタンプクエリで非同期に計測するため、GpuProfCollect() を呼んだ時点で
    /// @note       数フレーム前の結果が確定する (即値ではない)。
    /// @note DX12 の Begin/EndFrame は旧呼出互換の no-op。物理描画フレームが計測領域を所有する。
    virtual void GpuProfBeginFrame()                      {}
    /// @brief 物理フレームの計測を終える (DX12 では何もしない)。
    virtual void GpuProfEndFrame()                        {}
    /// @brief パスの計測区間を開始する。
    /// @param[in] name パス名。
    virtual void GpuProfBeginPass(const char*)   {}
    /// @brief パスの計測区間を終了する。
    /// @param[in] name 開始時と同じパス名。
    virtual void GpuProfEndPass(const char*)     {}
    /// @brief 完了したタイムスタンプクエリの結果を回収する。
    virtual void GpuProfCollect()                         {}
    /// @brief パスごとの最新の計測結果を返す。
    /// @return 未対応バックエンドでは空の配列。
    virtual const std::vector<GpuPassProfile>& GpuProfGetResults() const
    {
        static const std::vector<GpuPassProfile> s_empty;
        return s_empty;
    }

    /// @note ビューごとのタグだけを切り替え、物理フレームの query 領域を再開始しない。
    virtual bool GpuProfBeginView(const GpuProfilerViewMetadata&) { return false; }
    /// @brief ビューごとの計測区間を閉じる。
    virtual void GpuProfEndView() {}
    /// @note 最新の完了済み物理フレーム。available/complete と source serial を確認して消費する。
    virtual const GpuProfilerSnapshot& GpuProfGetSnapshot() const
    {
        static const GpuProfilerSnapshot s_empty;
        return s_empty;
    }

    /// @return true は計測区間の受付。native の開始成功や GPU 完了を保証しない。
    /// @pre true の場合だけ GpuProfEndRecordedView と対応させ、物理フレーム内で閉じる。
    /// @note 開始失敗時のパス計測と終了は executor が抑止する。描画命令は実行する。
    /// @see https://docs.godotengine.org/en/stable/classes/class_renderingserver.html#class-renderingserver-method-call-on-render-thread Render-thread callable ownership.
    virtual bool GpuProfRecordView(const GpuProfilerViewMetadata& metadata) { return GpuProfBeginView(metadata); }
    /// @brief GpuProfRecordView で開いた区間を閉じる。
    /// @pre GpuProfRecordView が true を返した場合だけ呼ぶ。
    virtual void GpuProfEndRecordedView() { GpuProfEndView(); }
};

} // namespace fbzz::renderer
