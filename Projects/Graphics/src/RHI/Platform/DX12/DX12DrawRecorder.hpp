/// @file    DX12DrawRecorder.hpp
/// @brief   DirectX 12 の描画命令 (DrawCall) の検証・束縛・記録。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <d3d12.h>
#include <unordered_set>
#include "DX12Context.hpp"
#include "DX12FrameDiagnostics.hpp"
#include "DX12PipelineResolver.hpp"
#include "DX12RenderTargetState.hpp"
#include "DX12RootBindingCache.hpp"
#include "Commands/DX12StateTracker.hpp"
#include "Commands/DX12UploadArena.hpp"
#include "Pipeline/DX12PreparedSkinning.hpp"

namespace fbzz::renderer {

struct BindlessIndicesConstants;
class DX12Shader;
class ResourceManager;

/// @brief DrawCall 1 件を検証し、PSO・定数・bindless 添字・頂点入力を束縛して描画命令を記録する。DX12Renderer の部品の 1 つ。
/// @note 描画スレッド専用。参照で受け取る部品は DX12Renderer が所有し、この部品より長く生きる。
/// @note 実装は役割ごとに 3 つのファイルへ分けてある。DX12DrawRecorder.cpp: 記録の流れと間接・直接描画の発行。
/// @note       DX12DrawValidation.cpp: 記録前の入力検証。DX12DrawBinding.cpp: 定数・添字・頂点入力の束縛と遷移の予約。
class DX12DrawRecorder final {
public:
    /// @param[in] context デバイス・フレーム同期・コマンドリストの所有元。
    /// @param[in] uploadArena 定数・添字を置くフレーム別の転送領域。
    /// @param[in] pipelines 描画用 PSO の解決。
    /// @param[in] stateTracker 資源遷移の追跡表。
    /// @param[in] targetState 束縛中の描画先・ビューポートの記憶。
    /// @param[in] rootBindings ルート引数の重複設定を弾く記憶。
    /// @param[in] diagnostics 記録・準備失敗・束縛の件数の数え先。
    DX12DrawRecorder(DX12Context& context, DX12UploadArena& uploadArena, DX12PipelineResolver& pipelines,
        DX12StateTracker& stateTracker, DX12RenderTargetState& targetState, DX12RootBindingCache& rootBindings,
        DX12FrameDiagnostics& diagnostics);

    /// @brief 指定されたリソースの準備を含め、描画命令を実際に記録できたかを返す。
    /// @return 記録できたとき true。検証・準備に失敗したときは GPU の状態を変えずに false。
    [[nodiscard]] bool TrySubmit(const DrawCall& call, ResourceManager& resources);
    /// @brief 描画を記録せずに捨てるとき、捨てた段とシェーダーを、段とシェーダーの組ごとに 1 回だけ警告する。
    /// @param[in] stage 捨てた段の名前 (ログにそのまま出す)。
    /// @param[in] call 捨てる描画。シェーダーのパスをログに出すために使う。
    /// @param[in] resources call のハンドルを引く資源管理器。
    /// @return 常に false。呼び出し側は return RejectDraw(...) と書く。
    /// @note 黙って捨てると画面から物が消えるだけで、どの段で落ちたか分からない。毎フレーム同じ描画が落ちてもログは増えない。
    bool RejectDraw(const char* stage, const DrawCall& call, ResourceManager& resources);

private:
    struct PreparedDraw {
        const prepared_skinning_detail::NativeWork* work = nullptr; ///< チケットが保持する変形結果への借用参照。
        ID3D12Resource* resource = nullptr; ///< 選択した行の変形済み頂点を格納する GPU 資源。
        uint32_t row = 0; ///< チケット内の変形済み出力の行番号。

        /// @brief 頂点・メッシュ段の raw SRV に同じ変形結果を使うか調べる。
        /// @param[in] handle 描画が raw SRV として指定した頂点バッファ。
        bool UsesRawOutput(ResourceHandle<BufferTag> handle) const
        {
            return work && row < work->writes.size() && handle == work->writes[row].output;
        }
    };
    /// @brief 1 回の描画を記録するために、束縛と記録の両方が読む入力 (描画要求・資源管理・変形済み頂点)。
    struct DrawRecordRequest {
        const DrawCall& call; ///< 束縛する資源と描画方式を指定した要求。
        ResourceManager& resources; ///< ハンドルを解決する資源管理。
        const PreparedDraw& skinning; ///< チケットで指定された場合に使う変形済み頂点。
    };

    /// @brief チケットの出力を照合し、Draw が使用する変形済み頂点を解決する。
    /// @param[in] call チケットと出力行を含む描画要求。
    /// @param[out] skinning 描画中に借用する出力。チケットの指定がなければ初期値を保つ。
    /// @return 出力を使用できるか、チケットの指定がないとき true。
    [[nodiscard]] bool ResolvePreparedDraw(const DrawCall& call, PreparedDraw& skinning) const;
    /// @brief 準備済みの描画命令を選択し、ネイティブリストへ記録する。
    [[nodiscard]] bool RecordDraw(ID3D12GraphicsCommandList& commands, ID3D12GraphicsCommandList6* meshCommands,
                    ID3D12CommandSignature* indirectSignature, const DrawRecordRequest& request,
                    bool usesBackBuffer);
    /// @brief PSO・定数・参照資源を束縛し、通常描画では入力アセンブラーも準備する。
    /// @param[in,out] commands 束縛と遷移を記録する描画コマンドリスト。
    /// @param[in] pipeline 描画先の形式と要求されたトポロジーに対応する PSO。
    /// @param[in] request 束縛する資源と描画方式を指定した要求、ハンドルを解決する管理元、チケットで指定された場合に使う変形済み頂点。
    /// @param[in] shader 入力ストライドの診断に使うシェーダー。
    /// @param[in] meshDispatch メッシュシェーダーを起動する場合は true。
    /// @return 描画に必要な束縛がそろえば true。失敗時も記録済みの束縛と遷移はリストに残る。
    [[nodiscard]] bool PrepareDrawBindings(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline,
        const DrawRecordRequest& request, const DX12Shader& shader, bool meshDispatch);
    /// @brief トポロジーと、通常描画・メッシュシェーダー・間接描画の指定を照合する。
    [[nodiscard]] bool ValidateDrawTopology(const DrawCall& call, const DX12Shader& shader) const;
    [[nodiscard]] bool ValidateMeshDispatch(const DrawCall& call, bool isListTopology) const;
    [[nodiscard]] bool ValidateDrawReads(const DrawCall& call, ResourceManager& resources,
                                         const PreparedDraw& skinning, bool meshDispatch) const;
    [[nodiscard]] ID3D12CommandSignature* ResolveIndirectSignature(const DrawCall& call, bool meshDispatch) const;
    [[nodiscard]] bool ValidateIndirectDraw(const DrawCall& call, ResourceManager& resources, bool meshDispatch,
                                            const ID3D12CommandSignature* signature) const;
    [[nodiscard]] bool ValidateDrawColorReads(const DrawCall& call, ResourceManager& resources) const;
    void BindDrawPipeline(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline);
    [[nodiscard]] bool BindDrawResources(ID3D12GraphicsCommandList& commands, const DrawCall& call,
                           ResourceManager& resources, const PreparedDraw& skinning, bool meshDispatch);
    /// @brief 頂点・メッシュ段で参照するディスクリプタの添字を集める。
    static void CollectDrawVertexIndices(const DrawCall& call, ResourceManager& resources,
                                         const PreparedDraw& skinning, BindlessIndicesConstants& indices);
    /// @brief 全スロットが未使用なら共有ブロックを、それ以外なら今回の添字を b14 に束縛する。
    [[nodiscard]] bool BindDrawBindingIndices(ID3D12GraphicsCommandList& commands, const BindlessIndicesConstants& indices);
    void QueueDrawVertexReads(const DrawCall& call, ResourceManager& resources, const PreparedDraw& skinning);
    [[nodiscard]] bool BindDrawInputAssembler(ID3D12GraphicsCommandList& commands, const DrawCall& call,
                                               ResourceManager& resources, const PreparedDraw& skinning);
    [[nodiscard]] bool BindDrawConstants(ID3D12GraphicsCommandList& commands, const DrawCall& call, ResourceManager& resources);
    void WarnDrawVertexStride(const DrawCall& call, ResourceManager& resources,
                              const DX12Shader& shader, const PreparedDraw& skinning);

    DX12Context& m_context; ///< デバイス・フレーム同期・コマンドリストの所有元 (DX12Renderer が所有)。
    DX12UploadArena& m_uploadArena; ///< 定数・添字を置く転送領域 (DX12Renderer が所有)。
    DX12PipelineResolver& m_pipelines; ///< 描画用 PSO の解決 (DX12Renderer が所有)。
    DX12StateTracker& m_stateTracker; ///< 資源遷移の追跡表 (DX12Renderer が所有)。
    DX12RenderTargetState& m_targetState; ///< 束縛中の描画先・ビューポートの記憶 (DX12Renderer が所有)。
    DX12RootBindingCache& m_rootBindings; ///< ルート引数の重複設定を弾く記憶 (DX12Renderer が所有)。
    DX12FrameDiagnostics& m_diagnostics; ///< 記録・準備失敗・束縛の件数の数え先 (DX12Renderer が所有)。
    std::unordered_set<const void*> m_strideWarned; ///< 頂点ストライドの不一致を警告済みのシェーダーのアドレス。
    bool m_reportedMissingDrawResource = false; ///< 描画用シェーダーまたは PSO の不足を警告済みか。
    /// @note m_dropWarnings は文字列ではなく整数で持つ。同じ描画が毎フレーム捨てられても、2 回目以降は確保なしで判定する。
    std::unordered_set<uint64_t> m_dropWarnings; ///< RejectDraw で警告済みの (段, シェーダーのハンドル) の組。描画スレッドだけが触る。
};

} // namespace fbzz::renderer
