/// @file    DX12PsoCache.hpp
/// @brief   汎用 Root Signature と遅延生成 Graphics PSO のキャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/State/RenderState.hpp>
#include "../../../State/PipelineRequestBook.hpp"
#include <d3d12.h>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <wrl/client.h>

namespace fbzz::renderer {

class DX12Shader;

/// @note 描画スレッドだけが触る。要求 (Request) → 切れ目の Flush → 描画中の Find が新しい経路。
/// @note GetOrCreate / GetOrCreateMesh は描画中に作る旧経路で、作った件数をパス名別に数える (GetLateBuildsByPass)。
class DX12PsoCache final {
public:
    /// @brief Graphics PSO を作るための入力一式。Request / Find / 旧経路が同じ鍵を作る。
    struct GraphicsPipelineInputs {
        const DX12Shader* shader = nullptr; ///< 作成に使うシェーダー。Flush が終わるまで生存していること。
        PipelineStateDesc state{}; ///< ラスタライザー・ブレンド・深度・ステンシルの記述。
        PrimitiveTopology topology = PrimitiveTopology::TRIANGLE_LIST; ///< 頂点列の組み立て方式。
        DXGI_FORMAT renderTargetFormat = DXGI_FORMAT_UNKNOWN; ///< カラー出力の形式。
        uint32_t renderTargetCount = 0; ///< 同時に書くカラー出力の数。
        bool reversedZ = false; ///< 束縛先の深度が Reversed-Z か。
        bool withStencil = false; ///< 束縛先の DSV が S8 を持つか。
        bool meshShader = false; ///< メッシュシェーダー経路の PSO か。
    };

    /// @brief ルートシグネチャと PSO キャッシュを初期化する。
    /// @param[in] bindlessEnabled シェーダーから ResourceDescriptorHeap を引けるか
    /// @note        (DX12Context::SupportsBindless)。true のときだけルートシグネチャへ
    /// @note        CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED を立てる。非対応機で立てると生成が失敗する。
    /// @see  Docs/design/bindless.md
    FBZZ_GRAPHICS_API bool Initialize(ID3D12Device* device, bool bindlessEnabled);
    FBZZ_GRAPHICS_API void Shutdown();
    /// @note このキャッシュを参照する GPU コマンドがすべて完了していること。
    FBZZ_GRAPHICS_API void ClearPipelines();
    ID3D12RootSignature* GetRootSignature() const { return m_rootSignature.Get(); }
    ID3D12RootSignature* GetComputeRootSignature() const { return m_computeRootSignature.Get(); }
    ID3D12CommandSignature* GetIndexedInstanceOffsetCommandSignature() const {
        return m_indexedInstanceOffsetCommandSignature.Get();
    }
    /// @brief PSO を作成待ちへ登録する。作成は Flush まで行わない。
    /// @param[in] inputs 作る PSO の入力。作成済み・待ち・失敗済みの鍵は何もしない。
    FBZZ_GRAPHICS_API void Request(const GraphicsPipelineInputs& inputs);
    /// @brief 作成待ちをまとめて作る。フレームの切れ目 (描画の記録前) で呼ぶ。
    /// @return 作成に成功した件数。失敗はログへ出し、その鍵は再試行しない (描画は破棄される)。
    FBZZ_GRAPHICS_API uint32_t Flush();
    /// @brief 作成済みの PSO を探す。作らない。
    /// @param[in] inputs 探す PSO の入力。
    /// @return 作成済みなら PSO。未準備・失敗済みなら nullptr。
    [[nodiscard]] FBZZ_GRAPHICS_API ID3D12PipelineState* Find(const GraphicsPipelineInputs& inputs) const;
    /// @brief 以降の旧経路での作成を数えるパス名を設定する。空文字はパス外。
    FBZZ_GRAPHICS_API void SetDiagnosticPassName(std::string_view name);
    /// @return 描画中の旧経路で作った累計件数。移行が済んだパスだけなら増えない。
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t GetLateBuildCount() const;
    /// @return 描画中の旧経路で作った件数のパス名別の内訳。
    [[nodiscard]] FBZZ_GRAPHICS_API const std::map<std::string, uint32_t>& GetLateBuildsByPass() const;
    /// @brief 旧経路の作成件数を 0 に戻す。
    FBZZ_GRAPHICS_API void ResetLateBuildStats();
    /// @param[in] reversedZ 束縛中の RT の深度が Reversed-Z か。深度比較の向き (GREATER / LESS) を決める。
    FBZZ_GRAPHICS_API ID3D12PipelineState* GetOrCreate(const DX12Shader& shader, const PipelineStateDesc& state,
                                    PrimitiveTopology topology, DXGI_FORMAT renderTargetFormat,
                                    uint32_t renderTargetCount, bool reversedZ, bool withStencil = false);
    FBZZ_GRAPHICS_API ID3D12PipelineState* GetOrCreateMesh(const DX12Shader& shader, const PipelineStateDesc& state,
                                        PrimitiveTopology topology, DXGI_FORMAT renderTargetFormat,
                                        uint32_t renderTargetCount, bool reversedZ, bool withStencil = false);
    FBZZ_GRAPHICS_API ID3D12PipelineState* GetOrCreateCompute(const DX12Shader& shader);

private:
    struct Key {
        /// @note 資源の再作成後はシェーダーのアドレスが再利用され得るため、バイトコードの世代で識別する。
        uint64_t shaderIdentity = 0;
        RasterizerMode rasterizer{};  ///< ラスタライザー設定。
        BlendMode blend{};  ///< ブレンド設定。
        DepthMode depth{};  ///< 深度設定。
        PrimitiveTopology topology{};  ///< プリミティブのトポロジー。
        DXGI_FORMAT renderTargetFormat{};  ///< レンダーターゲットのフォーマット。
        uint32_t renderTargetCount = 0;  ///< レンダーターゲットの数。
        bool reversedZ = false;  ///< 反転 Z を使うか。
        int32_t depthBias = 0;  ///< 深度バイアス。
        float depthBiasSlope = 0.0f;  ///< 傾きに対する深度バイアス。
        bool withStencil = false; ///< 束縛先の DSV が S8 を持つか。
        StencilMode stencil = StencilMode::OFF; ///< この描画で使うステンシル演算。
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        FBZZ_GRAPHICS_API size_t operator()(const Key& key) const;
    };
    using PipelineBook = PipelineRequestBook<Key, KeyHash, GraphicsPipelineInputs, Microsoft::WRL::ComPtr<ID3D12PipelineState>>;

    [[nodiscard]] static Key MakeKey(const GraphicsPipelineInputs& inputs);
    PipelineBook& BookFor(const GraphicsPipelineInputs& inputs);
    const PipelineBook& BookFor(const GraphicsPipelineInputs& inputs) const;
    /// @brief 1 件の Graphics / Mesh PSO を作る。失敗はログへ出す。
    bool BuildPipeline(const GraphicsPipelineInputs& inputs, Microsoft::WRL::ComPtr<ID3D12PipelineState>& out);
    FBZZ_GRAPHICS_API Microsoft::WRL::ComPtr<ID3D12PipelineState> BuildGraphicsPipeline(const GraphicsPipelineInputs& inputs);
    FBZZ_GRAPHICS_API Microsoft::WRL::ComPtr<ID3D12PipelineState> BuildMeshPipeline(const GraphicsPipelineInputs& inputs);
    ID3D12PipelineState* GetOrBuildNow(const GraphicsPipelineInputs& inputs);

    FBZZ_GRAPHICS_API bool CreateRootSignature();
    FBZZ_GRAPHICS_API bool CreateComputeRootSignature();
    FBZZ_GRAPHICS_API void CreateIndexedInstanceOffsetCommandSignature();
    /// @brief 両ルートシグネチャに共通で載せるフラグ。
    /// @note bindless 非対応機では CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED を落とす。
    /// @note       非対応機で立てるとシリアライズが E_INVALIDARG で失敗し、起動できなくなる。
    FBZZ_GRAPHICS_API D3D12_ROOT_SIGNATURE_FLAGS BaseRootSignatureFlags() const;
    Microsoft::WRL::ComPtr<ID3D12Device> m_device;  ///< 所有する D3D12 デバイスへの参照。
    bool m_bindlessEnabled = false;  ///< bindless 描画が使えるか。
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSignature;  ///< 描画用ルートシグネチャ。
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_computeRootSignature;  ///< コンピュート用ルートシグネチャ。
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> m_indexedInstanceOffsetCommandSignature;  ///< インスタンスオフセット付き間接描画のコマンドシグネチャ。
    PipelineBook m_graphicsBook; ///< 通常の Graphics PSO の台帳。
    PipelineBook m_meshBook; ///< メッシュシェーダー PSO の台帳。
    std::string m_diagnosticPassName; ///< 旧経路の作成を数えるパス名。描画スレッドで設定する。
    mutable std::map<std::string, uint32_t> m_lateBuildMerged; ///< GetLateBuildsByPass が返す、2 つの台帳を合算した表。
    std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<ID3D12PipelineState>> m_computeCache;  ///< シェーダー識別子からコンピュート PSO へのキャッシュ。
};

} // namespace fbzz::renderer
