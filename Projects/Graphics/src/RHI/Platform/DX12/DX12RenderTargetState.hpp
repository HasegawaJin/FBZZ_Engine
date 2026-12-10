/// @file    DX12RenderTargetState.hpp
/// @brief   DirectX 12 の描画記録のうち、束縛中の描画先 (RT・色面・キューブ面) とビューポート・シザーの記憶。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <array>
#include <cstdint>
#include <d3d12.h>
#include <span>

namespace fbzz::renderer {

class DX12RenderTarget;
class ResourceManager;

/// @brief 「いま描画リストへどの描画先を束縛したか」の記憶。DX12Renderer の部品の 1 つ。
/// @note 持つもの: 束縛中の描画先 (RT のハンドルと所有元・独立した色面・キューブ面) とビューポート・シザー。
/// @note 記憶は実際のリストへは触れない。リストへ積むのは DX12RenderTargetBinder で、ここは「何を選んだか」を答える。
/// @note ルート引数の重複設定を弾く記憶は DX12RootBindingCache が持つ。
/// @note 生ポインターで RT を持たない理由: RT は描画の途中でも解放される (ビューポートのリサイズ、
/// @note       ViewRenderTargets の作り直し) ため、ハンドルと所有元の ID から毎回引き直す。
/// @note 描画スレッド専用。
class DX12RenderTargetState final {
public:
    static constexpr uint32_t MAX_COLOR_ATTACHMENTS = D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT; ///< 独立して束縛できる色面の最大数。

    /// @name フレームの境界
    /// @{
    /// @brief 新しいフレーム用リストの状態へ戻す。バックバッファを選び、全面のビューポートにする。
    /// @param[in] width バックバッファの横幅 [px]。
    /// @param[in] height バックバッファの高さ [px]。
    void ResetForFrame(uint32_t width, uint32_t height)
    {
        SelectBackBuffer();
        m_viewport = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        m_scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    }
    /// @}

    /// @name 描画先の選択 (リストへの束縛は呼び出し側)
    /// @{
    /// @brief バックバッファを選ぶ。独立した色面・キューブ面の指定を解除する。
    void SelectBackBuffer()
    {
        m_renderTargetHandle = {};
        m_renderTargetOwner = 0;
        m_colorAttachmentCount = 0;
        m_cubeRtv = {};
        m_cubeMip = 0;
    }
    /// @brief 通常の RT を選ぶ。独立した色面・キューブ面の指定を解除する。
    /// @param[in] handle 選ぶ RT。
    /// @param[in] owner ハンドルを解決する資源管理元の生存台帳 ID。
    void SelectRenderTarget(ResourceHandle<RenderTargetTag> handle, uint64_t owner)
    {
        m_renderTargetHandle = handle;
        m_renderTargetOwner = owner;
        m_colorAttachmentCount = 0;
        m_cubeRtv = {};
        m_cubeMip = 0;
    }
    /// @brief 複数の RT が持つ色面を、RTV スロット順に 1 つの MRT として選ぶ。
    /// @param[in] colors 色面。1 以上 MAX_COLOR_ATTACHMENTS 以下であること。
    /// @param[in] owner ハンドルを解決する資源管理元の生存台帳 ID。
    void SelectColorAttachments(std::span<const RenderTargetColorAttachment> colors, uint64_t owner)
    {
        m_colorAttachmentCount = static_cast<uint32_t>(colors.size());
        for (size_t index = 0; index < colors.size(); ++index) {
            m_colorAttachments[index] = colors[index];
        }
        m_renderTargetHandle = colors.front().target;
        m_renderTargetOwner = owner;
        m_cubeRtv = {};
        m_cubeMip = 0;
    }
    /// @brief キューブ RT の 1 面を選ぶ。
    /// @param[in] handle キューブ RT。
    /// @param[in] owner ハンドルを解決する資源管理元の生存台帳 ID。
    /// @param[in] faceRtv 選んだ面の RTV。
    /// @param[in] face 面の番号。
    /// @param[in] mip 面と共有深度面のミップレベル。
    void SelectCubeFace(ResourceHandle<RenderTargetTag> handle, uint64_t owner,
                        D3D12_CPU_DESCRIPTOR_HANDLE faceRtv, uint32_t face, uint32_t mip)
    {
        m_renderTargetHandle = handle;
        m_renderTargetOwner = owner;
        m_colorAttachmentCount = 0;
        m_cubeRtv = faceRtv;
        m_cubeFace = face;
        m_cubeMip = mip;
    }
    /// @}

    /// @name 描画先の参照
    /// @{
    /// @return 束縛中の RT。無効ハンドルはバックバッファを表す。
    [[nodiscard]] ResourceHandle<RenderTargetTag> GetRenderTargetHandle() const { return m_renderTargetHandle; }
    /// @return 束縛中の RT を解決する資源管理元の生存台帳 ID。バックバッファでは 0。
    [[nodiscard]] uint64_t GetRenderTargetOwner() const { return m_renderTargetOwner; }
    /// @return 独立して束縛した色面の数。0 なら通常の描画先かキューブ面を使う。
    [[nodiscard]] uint32_t GetColorAttachmentCount() const { return m_colorAttachmentCount; }
    /// @return 独立して束縛した色面 (RTV スロット順)。先頭 GetColorAttachmentCount() 個だけが有効。
    [[nodiscard]] const std::array<RenderTargetColorAttachment, MAX_COLOR_ATTACHMENTS>& GetColorAttachments() const
    {
        return m_colorAttachments;
    }
    /// @return キューブ面を束縛中か。
    [[nodiscard]] bool HasCubeFace() const { return m_cubeRtv.ptr != 0; }
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE GetCubeRtv() const { return m_cubeRtv; }
    [[nodiscard]] uint32_t GetCubeFace() const { return m_cubeFace; }
    [[nodiscard]] uint32_t GetCubeMip() const { return m_cubeMip; }

    /// @brief 束縛中の RT をハンドルから引き直す。
    /// @param[in] resources 解決に使う管理元。nullptr なら所有元の ID から探す。
    /// @return バックバッファ束縛中、または束縛した RT が解放済みなら nullptr。
    [[nodiscard]] FBZZ_GRAPHICS_API DX12RenderTarget* ResolveRenderTarget(ResourceManager* resources = nullptr) const;
    /// @brief 独立した色面の持ち主 RT を引き直す。
    /// @param[in] index 色面の位置 (0 以上 GetColorAttachmentCount() 未満)。
    /// @return 範囲外・解放済み・キューブ・色面の添字が範囲外なら nullptr。
    [[nodiscard]] FBZZ_GRAPHICS_API DX12RenderTarget* ResolveColorAttachment(uint32_t index, ResourceManager* resources = nullptr) const;
    /// @brief RT を束縛したのに、その RT が既に解放されているか。
    /// @note 描き先の書式も RTV も失われているので、Clear / Submit は何もしない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsRenderTargetLost(ResourceManager* resources = nullptr) const;
    /// @brief 束縛中に解放された RT の警告を出す。ログの洪水を避けるため、最初の 1 度だけ出す。
    /// @param[in] where 警告に出す呼び出し元の名前。
    FBZZ_GRAPHICS_API void ReportLostRenderTarget(const char* where);
    /// @}

    /// @name ビューポートとシザー
    /// @{
    /// @brief 描画範囲をピクセル単位で記憶する。ビューポートとシザーは同じ矩形になる。
    /// @param[in] x 描画先の左端から矩形の左端までのピクセル数。
    /// @param[in] y 描画先の上端から矩形の上端までのピクセル数。
    /// @param[in] width 矩形の幅を示すピクセル数。
    /// @param[in] height 矩形の高さを示すピクセル数。
    void SetRasterRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
    {
        m_viewport = {static_cast<float>(x), static_cast<float>(y),
                      static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        m_scissor = {static_cast<LONG>(x), static_cast<LONG>(y),
                     static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
    }
    /// @brief 記憶した範囲を、そのままそっくり戻す (プレビューの前後で保存・復元する用)。
    void RestoreRasterRegion(const D3D12_VIEWPORT& viewport, const D3D12_RECT& scissor)
    {
        m_viewport = viewport;
        m_scissor = scissor;
    }
    [[nodiscard]] const D3D12_VIEWPORT& GetViewport() const { return m_viewport; }
    /// @return 描画先内のシザー矩形。右端と下端は範囲に含めない。
    [[nodiscard]] const D3D12_RECT& GetScissor() const { return m_scissor; }
    /// @brief 記憶した範囲をリストへ設定する。リストの分割やプレビューを挟んだあとにも使う。
    /// @param[in,out] commands 設定を記録する描画コマンドリスト。
    void ApplyRasterRegion(ID3D12GraphicsCommandList& commands) const
    {
        commands.RSSetViewports(1, &m_viewport);
        commands.RSSetScissorRects(1, &m_scissor);
    }
    /// @}

private:
    ResourceHandle<RenderTargetTag> m_renderTargetHandle; ///< 束縛中の RT。無効ハンドルはバックバッファを表す。
    uint64_t m_renderTargetOwner = 0; ///< ハンドルを解決する資源管理元の生存台帳 ID。バックバッファの場合は 0。
    std::array<RenderTargetColorAttachment, MAX_COLOR_ATTACHMENTS> m_colorAttachments{}; ///< 独立して束縛した色面を RTV スロット順に保持する。
    uint32_t m_colorAttachmentCount = 0; ///< 配列の有効要素数。0 なら通常の描画先かキューブ面を使う。
    bool m_reportedLostRenderTarget = false; ///< 束縛中に解放された RT の警告を出したことがあるか。
    D3D12_CPU_DESCRIPTOR_HANDLE m_cubeRtv{}; ///< 束縛中のキューブ面の RTV。0 はキューブ面の束縛なし。
    uint32_t m_cubeFace = 0; ///< 選択中のキューブ面の番号。
    uint32_t m_cubeMip = 0; ///< 選択中のキューブ面と共有深度面のミップレベル。
    D3D12_VIEWPORT m_viewport{}; ///< 描画先内で使うビューポート。プレビューやリスト分割の後に再適用する。
    D3D12_RECT m_scissor{}; ///< 描画先内のシザー矩形。右端と下端は範囲に含めない。
};

} // namespace fbzz::renderer
