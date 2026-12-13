/// @file    IRenderFrameControl.hpp
/// @brief   フレームの開始・終了・取消・終了処理と、画面寸法・垂直同期の設定を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を 5 つに分けた 1 つ。フレームの境界と同期の契約だけを置く。描画の記録は IRenderContext。
#pragma once
#include <cstdint>
#include <filesystem>

namespace fbzz::renderer {

class IRenderer;

/// @brief 主ウィンドウのフレームを表示キューへ提出した結果。
enum class PresentStatus : uint8_t {
    NOT_PRESENTED, ///< 初回の提出前、または画面外描画などで提出を省いた。
    PRESENTED, ///< フレームの表示要求が受理された。走査の完了は保証しない。
    OCCLUDED, ///< 遮蔽中でフレームを表示できなかった。
    FAILED, ///< 描画の提出または表示に失敗した。
};

class IRenderFrameControl {
public:
    virtual ~IRenderFrameControl() = default;

    /// @note GPU バックエンドが保持するパイプライン参照を解除し、デバイス破棄前の状態を確定する。
    /// @note バインド中のリソースはバックエンド側に参照が残るため、ResourceManager が
    /// @note       ネイティブリソースを破棄する前に明示的な終了処理が要る。
    virtual void Shutdown() = 0;

    /// @brief フレームの記録を開始する。
    virtual void BeginFrame() = 0;
    /// @brief フレームの記録を終え、提出と Present を行う。
    virtual void EndFrame() = 0;
    /// @note バッチなど画面外の成果物も描く呼び手は true にし、DXGI occlusion 中も frame を記録する。
    virtual void SetRenderWhenOccluded(bool enabled) { (void)enabled; }
    /// @brief 描画先をリサイズする。
    /// @param[in] width 新しい幅 [px]。
    /// @param[in] height 新しい高さ [px]。
    virtual void Resize(uint32_t width, uint32_t height) = 0;

    /// @note Present の垂直同期。既定は無効。
    /// @note フレームレート制御は Time::targetFps に任せる。Present の待ちを描画同期に混ぜると
    /// @note       プロファイラ上で描画コストと区別できなくなる。
    /// @note 有効にすると tearing 許可フラグは自動的に落ちる (併用は DXGI が拒否する)。
    virtual void SetVSync(bool) {}

    /// @note ゲーム更新より前に開始し、EndFrame で所有済み RHI 入力を提出する。
    /// @note 単一スレッドの backend は no-op。Scene/Script の処理を Render Thread へ移さない。
    virtual void BeginCpuFrame(uint64_t) {}
    /// @note 前フレームの CPU 描画完了を待つ。ImGui の次フレーム開始と寿命変更の境界。
    virtual void WaitForCpuFrame() {}
    /// @note 未提出入力を破棄する。GPU に提出済みのフレームは WaitForCpuFrame で待つ。
    virtual void CancelCpuFrame() {}

    /// @note native 資源の直接更新を同じ CPU executor へ橋渡しする。非所有で、Shutdown 前に解除する。
    /// @note 引数が IRenderer* なのは、橋渡し先が IRenderInfo の IsRenderThread と
    /// @note       IRenderResourceOperations の ExecuteResourceOperation の両方を使うため。
    /// @note ThreadedRenderer が実デバイスへ結線する入口で、ThreadedRendererCalls の表には載せない。
    virtual void SetCpuExecutor(IRenderer*) {}
    /// @note 起動時に host が設定する。描画完了待ち中のプラットフォーム送信メッセージを処理する。
    virtual void SetRenderWaitPump(void (*)()) {}
    /// @brief 作った PSO の作り方を残すファイルを決める。今のファイルへ書いてから切り替え、新しいファイルに載っている PSO を先に作り始める。
    /// @param[in] path 記録のファイル (例: `<ProjectRoot>/Library/PipelineCache/DirectX12.psocache`)。空なら残さない。
    /// @note 生産側スレッドから呼ぶ。同じパスなら何もしない。終了時には自動で書く。PSO を持たないバックエンドは no-op。
    /// @note 流れは Docs/design/graphics-library.md 6.1.2。
    virtual void SetPipelineCacheFile(const std::filesystem::path&) {}

    /// @brief 直近の EndFrame の表示結果を待たずに返す。
    /// @note 描画スレッドを使う場合、特定のフレームの結果は EndFrame の後に WaitForCpuFrame を呼んでから読む。
    /// @return スワップチェーンを持たないテスト用の実装では表示成功とみなす。
    [[nodiscard]] virtual PresentStatus GetPresentStatus() const { return PresentStatus::PRESENTED; }
};

} // namespace fbzz::renderer
