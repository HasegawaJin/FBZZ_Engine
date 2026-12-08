/// @file    RendererFactory.hpp
/// @brief   バックエンド具象を選択して IRenderer / IImGuiRenderer を生成する唯一の窓口。
/// @author  Hasegawa Jin
/// @date    2026-07-02
/// @note 合成ルート (Application) に具象名を漏らさないための境界。具象ヘッダーを知るのは
/// @note       RendererFactory.cpp だけで、上位レイヤーは RendererBackend enum と
/// @note       IRenderer / IImGuiRenderer 抽象しか参照しない。
/// @note ImGui バックエンドは GPU デバイスを必要とするため、具象デバイスの橋渡しが要る。
/// @note       この「デバイス配線」もバックエンド固有の知識なので、Application ではなく
/// @note       ファクトリ内部 (実際には各バックエンドの翻訳単位) に閉じ込める。
/// @note DirectX 11 サポートは v1.0 で終了した。バックエンドが 1 つになった今もこの窓口を
/// @note       残しているのは、次のバックエンドを足すときに Application を書き換えずに済ませるため。
/// @see  Docs/design/dx11-removal.md
#pragma once
#include <Graphics/Api.hpp>
#include <cstdint>
#include <functional>
#include <memory>

#include "Graphics/RHI/UI/IImGuiRenderer.hpp"
#include "IRenderer.hpp"
#include "Graphics/RHI/Platform/RendererBackend.hpp"

namespace fbzz::renderer {

class ResourceManager;

/// @brief CreateRenderer が返す IRenderer + ImGui バックエンドのペア。
/// @note 両者は同一デバイスを共有するため、個別生成では合成ルートが再びデバイス配線を
/// @note       知る必要が出る。ペアで返すことで配線をファクトリ内部に閉じ込める。
/// @note       生成失敗時は両ポインタが nullptr。
struct RendererBundle {
    std::unique_ptr<IRenderer>      renderer;  ///< 生成したレンダラー。生成失敗時は nullptr。
    std::unique_ptr<IImGuiRenderer> imguiRenderer;  ///< 同じデバイスに紐づけた ImGui バックエンド。生成失敗時は nullptr。
};

/// @brief 指定バックエンドの IRenderer を初期化し、同一デバイスへ紐づけた IImGuiRenderer を生成する。
/// @param[in] hwnd Win32 ウィンドウハンドル。ヘッダーの Windows.h 依存を避けるため void* で受ける。
/// @return いずれかの初期化に失敗した場合は空の RendererBundle (nullptr ペア)。
/// @note ImGui バックエンドの Win32 初期化 (ImGuiInit) は呼び出し側が別途行う。
/// @note       ここで担うのは GPU デバイスへの紐づけのみ。
FBZZ_GRAPHICS_API RendererBundle CreateRenderer(RendererBackend backend, void* hwnd, uint32_t width, uint32_t height);

/// @note 生成済み backend を有界 Render Thread で包む。Scene 抽出と ImGui の UI 構築は producer に残る。
/// @note ResourceManager/ImGui の破棄より前に CPU 入力を完了させ、renderer を最後に破棄する。
/// @see Docs/design/render-thread.md
FBZZ_GRAPHICS_API RendererBundle EnableRenderThread(RendererBundle native);

/// @brief 所有済みの CPU シャドウ Buffer/CB 転送 1 件を、対応するレンダラーのファサード向けに分類する。
/// @pre 所有するクロージャーはこのスコープより前に作っておく。呼べるのは、クロージャーをムーブで渡す RecordResourceUpdate だけ。
/// @pre 転送は Scene データ・フレームに束縛された資源・マップ済み StructuredBuffer・生産側が読む可変なネイティブ状態に触れないこと。
/// @note 既知の転送経路を分類できるのは ResourceRegistry だけで、公開クロージャーからはこのスコープを作れない。
/// @note 最初の RecordResourceUpdate がロックや確保より前にトークンを消費し、入れ子の呼び出しは分類しない。
class CpuShadowTransferScope final {
public:
    /// @brief スコープを抜けて元の状態へ戻す。
    FBZZ_GRAPHICS_API ~CpuShadowTransferScope();
    CpuShadowTransferScope(const CpuShadowTransferScope&) = delete;
    CpuShadowTransferScope& operator=(const CpuShadowTransferScope&) = delete;
private:
    friend class ResourceRegistry;
    FBZZ_GRAPHICS_API explicit CpuShadowTransferScope(IRenderer& renderer) noexcept;
    IRenderer* m_previous;  ///< スコープに入る前の IRenderer。
};

/// @brief 保留中の既知の CPU シャドウ転送をまとめて、待たずに 1 回だけ公開を試みる。
/// @return false のときは保留中のコマンド・CPU フレーム状態・提出シリアルを変えない。
/// @pre The renderer and its resource managers remain alive until their existing completion barriers return.
/// @note Accepted transfers are committed; CancelCpuFrame discards only commands that remain pending.
/// @note Unknown/native renderers, opaque commands, reentry and any busy lock/slot fail closed.
[[nodiscard]] FBZZ_GRAPHICS_API bool TrySubmitPendingResourceUpdates(IRenderer& renderer);

/// @brief 今のビューが待つ必要のない処理を、通常の描画命令の後で実行する。
/// @param[in] renderer 記録先の描画スレッドのファサード (IRenderer の IRenderContext としての窓口。パスの文脈の commands をそのまま渡せる)。
/// @param[in] operation 次の EndFrame まで入力を保持する処理。中断時は実行せず破棄する。
/// @return 開いている CPU フレームに記録できた場合は true。単一スレッドやフレーム外は false。
[[nodiscard]] FBZZ_GRAPHICS_API bool RecordFrameTailOperation(IRenderContext& renderer, std::function<void()> operation);

} // namespace fbzz::renderer
