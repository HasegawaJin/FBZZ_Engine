/// @file    DX12SwapChain.hpp
/// @brief   DirectX 12 のスワップチェーン・バックバッファ・深度バッファ・RTV/DSV ヒープ・Present・リサイズの保留。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/IRenderFrameControl.hpp>

#include <array>
#include <cstdint>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace fbzz::renderer {

/// @brief 画面へ出すバックバッファの持ち主。DX12Context の部品の 1 つ。
/// @note RTV/DSV ヒープをここに置く理由: 中身がバックバッファと、それ専用の深度バッファのビューだけで、
/// @note       リサイズでバッファと一緒に作り直す。通常の描画先 (DX12RenderTarget) は自分の RTV/DSV を持つ。
/// @note SRV の記述子ヒープは DX12DescriptorHeaps、フレームの提出と同期は DX12FrameSync が持つ。
/// @note リサイズ前の「GPU の完了待ち」は FrameSync の仕事なので、DX12Context が順序を組む
/// @note       (RequestResize → TryFlush → ResizeBuffers)。
/// @note 描画スレッド専用。
class DX12SwapChain final {
public:
    static constexpr uint32_t BACK_BUFFER_COUNT = 3;  ///< バックバッファの枚数。
    static constexpr DXGI_FORMAT BACK_BUFFER_FORMAT = DXGI_FORMAT_R8G8B8A8_UNORM;  ///< バックバッファのフォーマット。
    static constexpr DXGI_FORMAT DEPTH_FORMAT = DXGI_FORMAT_D32_FLOAT;  ///< スワップチェーンの深度バッファのフォーマット。

    /// @brief スワップチェーン・RTV/DSV ヒープ・バックバッファ・深度バッファを作る。
    /// @param[in] device ビューの作成に使うデバイス。借用し、Shutdown まで生存していること。
    /// @param[in] factory スワップチェーンの作成と tearing の対応確認に使うファクトリー。
    /// @param[in] presentQueue Present を提出する DIRECT キュー。
    /// @param[in] hwnd 出力先のウィンドウ。
    /// @param[in] width 初期の横幅 [px]。
    /// @param[in] height 初期の高さ [px]。
    /// @return すべて作れたら true。
    FBZZ_GRAPHICS_API bool Initialize(ID3D12Device* device, IDXGIFactory6* factory, ID3D12CommandQueue* presentQueue,
                                      HWND hwnd, uint32_t width, uint32_t height);
    /// @brief バッファ・ヒープ・スワップチェーンを解放する。冪等。
    /// @pre GPU がバックバッファを使い終えていること (DX12Context が Flush 済み)。
    FBZZ_GRAPHICS_API void Shutdown();
    [[nodiscard]] bool IsCreated() const { return m_swapChain != nullptr; }

    /// @name フレームの境界
    /// @{
    /// @brief フレームを始めてよいか。休止中は false。遮蔽中は Present-test で可視に戻るまで false。
    /// @note バッチの画面外出力 (SetRenderWhenOccluded) では Present-test を迂回する。
    [[nodiscard]] FBZZ_GRAPHICS_API bool CanBeginFrame();
    /// @brief 保留中のリサイズを取り出す。取り出したら保留を解除する。
    /// @param[out] outWidth 保留中の横幅 [px]。
    /// @param[out] outHeight 保留中の高さ [px]。
    /// @return 保留中なら true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool TakePendingResize(uint32_t& outWidth, uint32_t& outHeight);
    /// @brief フレーム用リストの先頭で、バックバッファを描画先へ遷移し、描画先・ビューポート・シザーを全面に設定する。
    /// @param[in,out] commands 記録中のフレーム用リスト。
    FBZZ_GRAPHICS_API void RecordFrameStart(ID3D12GraphicsCommandList* commands);
    /// @brief フレーム用リストの末尾で、バックバッファを Present できる状態へ遷移する。
    /// @param[in,out] commands 記録中のフレーム用リスト。
    FBZZ_GRAPHICS_API void RecordFrameEnd(ID3D12GraphicsCommandList* commands);
    /// @brief バックバッファを画面へ出す。遮蔽とデバイス削除を記録する。
    FBZZ_GRAPHICS_API void Present();
    /// @brief 今回のフレームの表示結果を返す。可視性の問い合わせだけでは表示成功にしない。
    [[nodiscard]] PresentStatus GetPresentStatus() const { return m_presentStatus; }
    /// @}

    /// @name リサイズ
    /// @{
    /// @brief リサイズ要求を受け、今すぐバッファを作り直すべきか決める。
    /// @param[in] width 新しい横幅 [px]。0 は休止 (最小化)。
    /// @param[in] height 新しい高さ [px]。0 は休止。
    /// @param[in] frameOpen フレームを記録中か。記録中は保留して次の BeginFrame で適用する。
    /// @return 呼び出し側がいま TryFlush して ResizeBuffers を呼ぶべきなら true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool RequestResize(uint32_t width, uint32_t height, bool frameOpen);
    /// @brief バックバッファと深度バッファを新しい寸法で作り直す。
    /// @pre GPU が旧バッファを使い終えていること。
    [[nodiscard]] FBZZ_GRAPHICS_API bool ResizeBuffers(uint32_t width, uint32_t height);
    /// @}

    [[nodiscard]] uint32_t GetWidth() const { return m_width; }
    [[nodiscard]] uint32_t GetHeight() const { return m_height; }
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetCurrentRtv() const;
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetDsv() const;

    /// @note Present の垂直同期。既定は無効 (フレームレート制御は Time::targetFps)。
    /// @note 有効時は SyncInterval=1 にし、tearing フラグは落とす (併用は DXGI が拒否する)。
    void SetVSync(bool enabled) { m_vsync = enabled; }
    [[nodiscard]] bool GetVSync() const { return m_vsync; }
    /// @brief バッチのオフスクリーン描画中は occlusion 待ちを止める。
    void SetRenderWhenOccluded(bool enabled) { m_renderWhenOccluded = enabled; }
    [[nodiscard]] bool GetRenderWhenOccluded() const { return m_renderWhenOccluded; }

private:
    bool CreateSwapChain(IDXGIFactory6& factory, ID3D12CommandQueue& presentQueue, HWND hwnd);
    bool CreateRenderTargetHeaps();
    bool CreateBackBuffers();
    bool CreateDepthBuffer();
    void TransitionBackBuffer(ID3D12GraphicsCommandList* commands, D3D12_RESOURCE_STATES before,
                              D3D12_RESOURCE_STATES after);

    ID3D12Device* m_device = nullptr; ///< 借用したデバイス。所有は DX12Context。
    Microsoft::WRL::ComPtr<IDXGISwapChain3> m_swapChain; ///< 画面へ出すスワップチェーン。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_rtvHeap; ///< バックバッファの RTV (BACK_BUFFER_COUNT 個)。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_dsvHeap; ///< 深度バッファの DSV (1 個)。
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, BACK_BUFFER_COUNT> m_backBuffers; ///< スワップチェーンのバッファ。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_depthBuffer; ///< バックバッファ用の深度バッファ。
    uint32_t m_backBufferIndex = 0; ///< 今フレームで描くバックバッファの添字。
    uint32_t m_rtvIncrement = 0; ///< RTV ヒープの記述子の間隔 [byte]。
    uint32_t m_width = 0; ///< バックバッファの横幅 [px]。
    uint32_t m_height = 0; ///< バックバッファの高さ [px]。
    bool m_allowTearing = false; ///< ファクトリーが tearing を許す機械か。
    bool m_vsync = false; ///< Present で垂直同期するか。
    bool m_suspended = false; ///< 最小化などで寸法が 0 の間 true。フレームを始めない。
    bool m_occluded = false; ///< 直前の Present が DXGI_STATUS_OCCLUDED (ウィンドウ遮蔽) を返した。
    PresentStatus m_presentStatus = PresentStatus::NOT_PRESENTED; ///< フレーム開始時にリセットする表示結果。
    bool m_renderWhenOccluded = false; ///< バッチのオフスクリーン描画中は occlusion 待ちを止める。
    bool m_resizePending = false; ///< フレーム記録中に届いたリサイズを次の BeginFrame で適用するか。
    uint32_t m_pendingWidth = 0; ///< 保留中のリサイズの横幅 [px]。
    uint32_t m_pendingHeight = 0; ///< 保留中のリサイズの高さ [px]。
};

} // namespace fbzz::renderer
