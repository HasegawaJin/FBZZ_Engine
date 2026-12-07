/// @file    DX12RecordingState.hpp
/// @brief   DirectX 12 の描画記録の状態 (束縛中の描画先・ビューポート・シザー・ルート引数の重複設定を弾く記憶)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/IRenderContext.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <array>
#include <cstdint>
#include <d3d12.h>
#include <span>

namespace fbzz::renderer {

class DX12RenderTarget;
class ResourceManager;

/// @brief 「いま描画リストに何を束縛したか」の記憶。DX12Renderer の部品の 1 つ。
/// @note 持つもの:
/// @note       束縛中の描画先 (RT のハンドルと所有元・独立した色面・キューブ面) とビューポート・シザー。
/// @note       ルート引数の重複設定を弾く記憶 (CBV アドレス・ルートシグネチャ・PSO・SRV ヒープ・外部記録の世代)。
/// @note       フレーム共通の既定の束縛 (ゼロ埋め定数・全添字無効の b14) の GPU アドレス。
/// @note 記憶は実際のリストへは触れない。リストへ積むのは DX12Renderer で、ここは「積んだ」「積み直しが要る」を答える。
/// @note 生ポインターで RT を持たない理由: RT は描画の途中でも解放される (ビューポートのリサイズ、
/// @note       ViewRenderTargets の作り直し) ため、ハンドルと所有元の ID から毎回引き直す。
/// @note 描画スレッド専用。
class DX12RecordingState final {
public:
    static constexpr uint32_t MAX_COLOR_ATTACHMENTS = D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT; ///< 独立して束縛できる色面の最大数。

    /// @name フレームの境界
    /// @{
    /// @brief 新しいフレーム用リストの状態へ戻す。バックバッファを選び、全面のビューポートにし、ルート引数の記憶を捨てる。
    /// @param[in] width バックバッファの横幅 [px]。
    /// @param[in] height バックバッファの高さ [px]。
    void ResetForFrame(uint32_t width, uint32_t height)
    {
        SelectBackBuffer();
        m_viewport = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        m_scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        InvalidateRootBindings();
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

    /// @name ルート引数の記憶
    /// @{
    /// @brief 記憶をすべて捨てる。コマンドリストの Reset・Compute との切り替え・ルートシグネチャの再設定のたびに呼ぶ。
    /// @note ルートシグネチャの再設定は全ルート引数を無効化するため、直前値も nullptr へ戻す。
    void InvalidateRootBindings()
    {
        m_lastRootCbv.fill(0);
        m_rootCbvCacheValid = false;
        m_lastGraphicsRootSignature = nullptr;
        m_lastPipelineState = nullptr;
        m_lastDescriptorHeap = nullptr;
    }
    /// @brief 共有コマンドリストへ外部 (ImGui / IblBaker) が記録していたら記憶を捨てる。
    /// @param[in] generation DX12FrameSync::GetPipelineStateGeneration の現在値。
    /// @return 記憶を捨てたら true。
    bool SyncExternalPipelineGeneration(uint64_t generation)
    {
        if (m_seenPipelineStateGeneration == generation) {
            return false;
        }
        InvalidateRootBindings();
        m_seenPipelineStateGeneration = generation;
        return true;
    }
    /// @brief 描画のルート CBV を設定し直す必要があるか。
    /// @param[in] slot ルートスロット。
    /// @param[in] address 束縛したい CBV の GPU アドレス。
    [[nodiscard]] bool NeedsRootCbv(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS address) const
    {
        return !m_rootCbvCacheValid || m_lastRootCbv[slot] != address;
    }
    /// @brief スロットへ CBV を設定したことを記憶する。
    void NoteRootCbv(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS address) { m_lastRootCbv[slot] = address; }
    /// @brief 全スロットの CBV を確認し終えたので、以後は差分だけを設定してよい。
    void NoteRootCbvsComplete() { m_rootCbvCacheValid = true; }
    [[nodiscard]] bool NeedsGraphicsRootSignature(ID3D12RootSignature* signature) const { return m_lastGraphicsRootSignature != signature; }
    void NoteGraphicsRootSignature(ID3D12RootSignature* signature) { m_lastGraphicsRootSignature = signature; }
    [[nodiscard]] bool NeedsDescriptorHeap(ID3D12DescriptorHeap* heap) const { return m_lastDescriptorHeap != heap; }
    void NoteDescriptorHeap(ID3D12DescriptorHeap* heap) { m_lastDescriptorHeap = heap; }
    [[nodiscard]] bool NeedsPipelineState(ID3D12PipelineState* pipeline) const { return m_lastPipelineState != pipeline; }
    void NotePipelineState(ID3D12PipelineState* pipeline) { m_lastPipelineState = pipeline; }
    /// @}

    /// @name フレーム共通の既定の束縛
    /// @{
    /// @brief 当該フレームの転送領域に用意した既定の束縛の GPU アドレスを記憶する。確保に失敗したものは 0。
    /// @param[in] nullConstantAddress 未指定の定数スロットへ束縛するゼロ埋め領域。
    /// @param[in] invalidBindlessAddress 全スロット未使用の Draw が共有する b14。
    void SetFrameDefaultAddresses(D3D12_GPU_VIRTUAL_ADDRESS nullConstantAddress,
                                  D3D12_GPU_VIRTUAL_ADDRESS invalidBindlessAddress)
    {
        m_nullConstantAddress = nullConstantAddress;
        m_invalidBindlessAddress = invalidBindlessAddress;
    }
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS GetNullConstantAddress() const { return m_nullConstantAddress; }
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS GetInvalidBindlessAddress() const { return m_invalidBindlessAddress; }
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
    D3D12_GPU_VIRTUAL_ADDRESS m_nullConstantAddress = 0; ///< 未指定の定数スロットへ束縛するゼロ埋め領域の GPU アドレス。確保失敗時は 0。
    D3D12_GPU_VIRTUAL_ADDRESS m_invalidBindlessAddress = 0; ///< このフレーム内の全スロット未使用の Draw が共有する b14 の GPU アドレス。
    std::array<D3D12_GPU_VIRTUAL_ADDRESS, bindingCount::CONSTANT_BUFFERS> m_lastRootCbv{}; ///< 描画のルートスロットごとに直前の CBV アドレスを保持する。
    bool m_rootCbvCacheValid = false; ///< 現在のリストとルートシグネチャで、記憶した CBV の束縛を再利用できるか。
    ID3D12RootSignature* m_lastGraphicsRootSignature = nullptr; ///< 描画リストに束縛したシグネチャの借用参照。再設定時は全 CBV を束縛し直す。
    ID3D12PipelineState* m_lastPipelineState = nullptr; ///< 描画リストに最後に束縛した PSO の借用参照。
    ID3D12DescriptorHeap* m_lastDescriptorHeap = nullptr; ///< 描画リストに最後に束縛した SRV ヒープの借用参照。
    uint64_t m_seenPipelineStateGeneration = 0; ///< 外部から描画リストへの記録を検出する、最後に確認した FrameSync の世代。
};

} // namespace fbzz::renderer
