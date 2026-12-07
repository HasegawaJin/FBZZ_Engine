/// @file    DX12PipelineResolver.hpp
/// @brief   描画の PSO の鍵の決定 (要求と描画で同じ規則)、PSO の要求・解決、PSO キャッシュの所有。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>
#include <cstdint>
#include <d3d12.h>
#include <optional>
#include <string_view>
#include "DX12SwapChain.hpp"
#include "Pipeline/DX12PipelineTargetKey.hpp"
#include "Pipeline/DX12PsoCache.hpp"

namespace fbzz::renderer {

class DX12PipelineState;
class DX12RenderTarget;
class DX12Shader;
class ResourceManager;

/// @brief どの PSO を使うかを決め、作成済みの PSO を引く。DX12Renderer の部品の 1 つ。
/// @note 持つもの: 汎用ルートシグネチャと PSO を保持する DX12PsoCache。描画・Compute・ベイカーが同じキャッシュを共有する
/// @note       ため GetCache で渡す (キャッシュの内部の作成・保持は DX12PsoCache の責務)。
/// @note 鍵の決定を静的関数にした理由: 要求 (RequestPipeline) と描画 (Submit) が同じ鍵を作らないと、
/// @note       準備した PSO が描画で見つからず遅延作成になる。両者が同じ関数を通り、GPU なしの単体テストで一致を確かめられる。
/// @note 描画スレッド専用。
class DX12PipelineResolver final {
public:
    /// @brief 描画の PSO の作成入力を決める。要求とは違い、束縛中の描画先から鍵を作る。
    /// @param[in] shader 作成に使うシェーダー。
    /// @param[in] state ラスタライザー・ブレンド・深度・ステンシルの記述。
    /// @param[in] topology 頂点列の組み立て方式。
    /// @param[in] meshShader メッシュシェーダー経路か。
    /// @param[in] explicitColorCount SetRenderTargetColors で束縛した色面の数。0 なら通常の描画先かバックバッファ。
    /// @param[in] target 束縛中の描画先の資源から読んだ値。nullptr ならバックバッファ。
    /// @return 作成入力。ステンシルを要求したのに描画先が S8 を持たないなら nullopt (その描画は捨てる)。
    [[nodiscard]] static std::optional<DX12PsoCache::GraphicsPipelineInputs> MakeDrawInputs(
        const DX12Shader* shader, const PipelineStateDesc& state, PrimitiveTopology topology, bool meshShader,
        uint32_t explicitColorCount, const DX12TargetObservation* target)
    {
        // 鍵の描画先の部分は MakeTargetKey が決める (RequestPipeline と同じ規則)。MRT では明示した色の枚数を優先する。
        const DX12PipelineTargetKey targetKey = MakeTargetKey(explicitColorCount, target, DX12SwapChain::BACK_BUFFER_FORMAT);
        if (state.stencil != StencilMode::OFF && !targetKey.withStencil) {
            return std::nullopt;
        }
        return DX12PsoCache::GraphicsPipelineInputs{
            shader, state, topology, targetKey.colorFormat, targetKey.colorCount,
            targetKey.reversedZ, targetKey.withStencil, meshShader};
    }

    /// @brief 事前要求の PSO の作成入力を決める。描画 (MakeDrawInputs) と同じ MakeTargetKey で鍵を作る。
    /// @param[in] shader 作成に使うシェーダー。
    /// @param[in] state ラスタライザー・ブレンド・深度・ステンシルの記述。
    /// @param[in] topology 頂点列の組み立て方式。
    /// @param[in] meshShader メッシュシェーダー経路か。
    /// @param[in] layout 要求が明示した描画先の構成。あれば資源を引かない (描画先が未作成の初回フレームや、枚数が資源と違う MRT)。
    /// @param[in] target layout が無いときに使う、描画先の資源から読んだ値。nullptr ならバックバッファ。
    /// @return 作成入力。ステンシルを要求したのに描画先が S8 を持たないなら nullopt。
    [[nodiscard]] static std::optional<DX12PsoCache::GraphicsPipelineInputs> MakeRequestInputs(
        const DX12Shader* shader, const PipelineStateDesc& state, PrimitiveTopology topology, bool meshShader,
        const PipelineTargetLayout* layout, const DX12TargetObservation* target)
    {
        DX12PipelineTargetKey targetKey;
        if (layout) {
            targetKey = MakeTargetKey(*layout);
        } else {
            targetKey = MakeTargetKey(0, target, DX12SwapChain::BACK_BUFFER_FORMAT);
        }
        if (state.stencil != StencilMode::OFF && !targetKey.withStencil) {
            return std::nullopt;
        }
        return DX12PsoCache::GraphicsPipelineInputs{
            shader, state, topology, targetKey.colorFormat, targetKey.colorCount,
            targetKey.reversedZ, targetKey.withStencil, meshShader};
    }

    /// @brief ルートシグネチャと PSO キャッシュを初期化する。
    /// @param[in] device 作成に使うデバイス。
    /// @param[in] bindlessEnabled DX12Context::SupportsBindless の値。
    FBZZ_GRAPHICS_API bool Initialize(ID3D12Device* device, bool bindlessEnabled);
    FBZZ_GRAPHICS_API void Shutdown();

    /// @brief PSO を作成待ちへ登録する。作成は Flush まで行わない。資源が引けない要求は何もしない。
    /// @param[in] request 要求。
    /// @param[in,out] resources シェーダー・パイプライン状態・描画先を解決する管理元。
    FBZZ_GRAPHICS_API void Request(const PipelineRequest& request, ResourceManager& resources);
    /// @brief 作成待ちをまとめて作る。フレームの切れ目 (描画の記録前) で呼ぶ。
    FBZZ_GRAPHICS_API void Flush();
    /// @return 描画中の旧経路で作った累計件数。移行が済んだパスだけなら増えない。
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t GetLateBuildCount() const;

    /// @brief 描画の PSO を、準備段階で作った分から探し、無ければ旧経路で作る。
    /// @param[in] call 描画要求 (トポロジー・メッシュシェーダー経路の判定に使う)。
    /// @param[in] shader 作成に使うシェーダー。
    /// @param[in] state パイプライン状態。
    /// @param[in] target 束縛中の描画先の資源。nullptr ならバックバッファ。
    /// @param[in] explicitColorCount SetRenderTargetColors で束縛した色面の数。0 なら通常の描画先かバックバッファ。
    /// @return PSO。ステンシルの不一致や作成失敗では nullptr (描画は捨てる)。
    [[nodiscard]] FBZZ_GRAPHICS_API ID3D12PipelineState* ResolveDraw(const DrawCall& call, const DX12Shader& shader,
        const DX12PipelineState& state, const DX12RenderTarget* target, uint32_t explicitColorCount);

    /// @brief 以降の旧経路での作成を数えるパス名を設定する。空文字はパス外。
    void SetDiagnosticPassName(std::string_view name) { m_cache.SetDiagnosticPassName(name); }
    /// @brief 作成済みの PSO をすべて捨てる。シェーダーの再読み込み前に呼ぶ。
    /// @pre このキャッシュを参照する GPU コマンドがすべて完了していること。
    void DiscardPipelines() { m_cache.ClearPipelines(); }
    /// @return 描画・Compute・ベイカーが共有する PSO キャッシュ。ルートシグネチャや Compute PSO の取得に使う。
    [[nodiscard]] DX12PsoCache& GetCache() { return m_cache; }
    [[nodiscard]] const DX12PsoCache& GetCache() const { return m_cache; }

private:
    DX12PsoCache m_cache; ///< 描画・Compute の PSO とルートシグネチャを保持する。
};

} // namespace fbzz::renderer
