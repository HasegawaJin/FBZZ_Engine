/// @file    DX12PsoCache.hpp
/// @brief   汎用 Root Signature と、描画から集めて並列に作る Graphics PSO のキャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/State/RenderState.hpp>
#include <Core/Logger/LogOnceFilter.hpp>
#include "../../../State/PipelineCompileWorkers.hpp"
#include "../../../State/PipelineTable.hpp"
#include "DX12PipelineCacheFile.hpp"
#include <d3d12.h>
#include <cstdint>
#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

namespace fbzz::renderer {

class DX12Shader;

/// @note 流れ: 生産側が描画を積んだ時点で Precompile (ワーカーで並列に作成) → 描画スレッドが記録時に GetOrCreate で引く。
/// @note GetOrCreate は作成中なら待ち、誰も作っていなければその場で作る。その場で作った件数はパス名別に数える (GetLateBuildsByPass)。
/// @note 作った PSO の作り方はファイル (SetPersistentFile) へ残し、次の起動で読み戻してワーカーで先に作る。
/// @note Precompile・SetPersistentFile・SavePersistentFile は任意のスレッドから、それ以外は描画スレッドから呼ぶ。流れは Docs/design/graphics-library.md 6.1.2。
class DX12PsoCache final {
public:
    /// @brief Graphics PSO を作るための入力一式。Precompile と GetOrCreate が同じ鍵を作る。
    struct GraphicsPipelineInputs {
        const DX12Shader* shader = nullptr; ///< 作成に使うシェーダー。呼び出しの間だけ生存していればよい (ワーカーへは複製を渡す)。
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
    /// @note        (DX12DeviceFeatures::SupportsBindless)。true のときだけルートシグネチャへ
    /// @note        CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED を立てる。非対応機で立てると生成が失敗する。
    /// @see  Docs/design/bindless.md
    FBZZ_GRAPHICS_API bool Initialize(ID3D12Device* device, bool bindlessEnabled);
    FBZZ_GRAPHICS_API void Shutdown();
    /// @brief 作成中の PSO が終わるのを待ってから、作成済みの PSO をすべて捨てる。
    /// @note このキャッシュを参照する GPU コマンドがすべて完了していること。
    FBZZ_GRAPHICS_API void ClearPipelines();
    ID3D12RootSignature* GetRootSignature() const { return m_rootSignature.Get(); }
    ID3D12RootSignature* GetComputeRootSignature() const { return m_computeRootSignature.Get(); }
    ID3D12CommandSignature* GetIndexedInstanceOffsetCommandSignature() const {
        return m_indexedInstanceOffsetCommandSignature.Get();
    }
    /// @brief PSO の作成をワーカーで始める。待たない。作成中・作成済み・失敗済みの鍵は何もしない。
    /// @param[in] inputs 作る PSO の入力。シェーダーのバイトコードはここで複製するので、呼び出しが戻れば解放してよい。
    /// @note 任意のスレッドから呼べる。生産側の ThreadedRenderer が描画を積むたびに、初めて見る組み合わせで呼ぶ。
    FBZZ_GRAPHICS_API void Precompile(const GraphicsPipelineInputs& inputs);
    /// @brief 以降の、描画スレッドでその場で作った件数を数えるパス名を設定する。空文字はパス外。
    FBZZ_GRAPHICS_API void SetDiagnosticPassName(std::string_view name);
    /// @return 先回りの作成が間に合わず、描画スレッドでその場で作った累計件数。
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t GetLateBuildCount() const;
    /// @return その場で作った件数のパス名別の内訳。
    [[nodiscard]] FBZZ_GRAPHICS_API const std::map<std::string, uint32_t>& GetLateBuildsByPass() const;
    /// @brief その場で作った件数を 0 に戻す。
    FBZZ_GRAPHICS_API void ResetLateBuildStats();
    /// @brief 作成済みの PSO を引く。作成中なら終わるまで待ち、誰も作っていなければその場で作る。描画スレッドから呼ぶ。
    /// @param[in] inputs 作る PSO の入力。reversedZ は束縛中の RT の深度が Reversed-Z か (深度比較の向き GREATER / LESS を決める)。meshShader でメッシュシェーダー用か通常用かを選ぶ。
    /// @return PSO。作成に失敗した鍵では nullptr (失敗は作成時に 1 回だけログへ出し、再試行しない)。
    /// @note 返すポインターはキャッシュが持つ参照で、ClearPipelines まで有効。
    FBZZ_GRAPHICS_API ID3D12PipelineState* GetOrCreate(const GraphicsPipelineInputs& inputs);
    FBZZ_GRAPHICS_API ID3D12PipelineState* GetOrCreateCompute(const DX12Shader& shader);
    /// @brief PSO の記録を読み書きするファイルを決める。今のファイルへ記録を書いてから切り替え、新しいファイルに載っている PSO の作成をワーカーで始める。
    /// @param[in] path 記録のファイル。空なら記録を書いた後、以後は残さない。
    /// @note プロジェクトを開き直すたびに呼んでよい。同じパスなら何もしない。
    FBZZ_GRAPHICS_API void SetPersistentFile(const std::filesystem::path& path);
    /// @brief 記録をファイルへ書く。使われない起動が続いた PSO は落とす。ファイルが決まっていなければ何もしない。
    /// @return 書けたら true。
    FBZZ_GRAPHICS_API bool SavePersistentFile();

private:
    struct Key {
        /// @note シェーダーの中身のハッシュ (DX12Shader::GetContentHash)。起動をまたいで同じ値になるので、ファイルから作った PSO とも一致する。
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
    using PipelineHandle = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
    using Table = PipelineTable<Key, KeyHash, PipelineHandle>;

    using SharedShader = std::shared_ptr<const DX12ShaderSnapshot>;
    /// @brief 記録 1 件と、この起動で使ったかの印。
    struct PersistEntry {
        DX12PersistedPipeline record; ///< ファイルへ書く中身。unusedSessions はファイルから読んだ値のまま持つ。
        bool used = false; ///< この起動で描画に使ったか。書くときに unusedSessions を 0 へ戻すか 1 進めるかを決める。
    };
    using PersistMap = std::unordered_map<Key, PersistEntry, KeyHash>;

    /// @brief 入力から鍵を作る。シェーダーは中身のハッシュで識別する。
    [[nodiscard]] static Key MakeKey(uint64_t shaderHash, const GraphicsPipelineInputs& inputs);
    Table& TableFor(bool meshShader);
    /// @brief 1 件の Graphics / Mesh PSO を作る。失敗はログへ出す。任意のスレッドから呼べる。
    bool BuildPipeline(const DX12ShaderSnapshot& shader, const GraphicsPipelineInputs& inputs, PipelineHandle& out) const;
    FBZZ_GRAPHICS_API PipelineHandle BuildGraphicsPipeline(const DX12ShaderSnapshot& shader,
                                                           const GraphicsPipelineInputs& inputs) const;
    FBZZ_GRAPHICS_API PipelineHandle BuildMeshPipeline(const DX12ShaderSnapshot& shader,
                                                       const GraphicsPipelineInputs& inputs) const;
    /// @brief 作れた PSO を記録へ足し、この起動で使った印を付ける。任意のスレッドから呼べる。
    void Remember(const Key& key, const GraphicsPipelineInputs& inputs, const SharedShader& shader);
    /// @brief 記録にある鍵へ、この起動で使った印を付ける。無ければ何もしない。任意のスレッドから呼べる。
    void MarkUsed(const Key& key, bool meshShader);
    /// @brief ファイルから読んだ PSO 1 件の作成。
    struct PrewarmJob {
        Key key; ///< 表の鍵。
        GraphicsPipelineInputs inputs; ///< 作成の入力。shader は使わない (nullptr)。
        SharedShader shader; ///< シェーダーの中身。
    };
    /// @brief ファイルの記録を今の記録へ足し、まだ表に無い PSO の作成を返す。既に知っている鍵は今の記録を残す。m_persistMutex を持って呼ぶ。
    [[nodiscard]] std::vector<PrewarmJob> MergePersistentFileLocked(const DX12PipelineCacheFile& file);
    /// @brief PSO の作成を急がない列へ積む。鍵の予約はジョブの実行が始まってから行う (描画スレッドが列の後ろを待たないため)。
    void Prewarm(std::vector<PrewarmJob> jobs);
    /// @brief 今の記録から、ファイルへ書く中身を作る。使われない起動の回数を進め、上限を超えたものを落とす。m_persistMutex を持って呼ぶ。
    [[nodiscard]] DX12PipelineCacheFile BuildPersistentFileLocked() const;
    /// @brief その場で作った PSO を数え、パスと鍵の組ごとに 1 回だけ警告する。描画スレッドだけが呼ぶ。
    void ReportLateBuild(const GraphicsPipelineInputs& inputs, double milliseconds);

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
    Table m_graphicsTable; ///< 通常の Graphics PSO の表。
    Table m_meshTable; ///< メッシュシェーダー PSO の表。
    PipelineCompileWorkers m_workers; ///< Precompile の作成を受け持つワーカー。宣言順により表より先に止まる。
    std::string m_diagnosticPassName; ///< その場での作成を数えるパス名。描画スレッドで設定する。
    core::LogOnceFilter m_lateBuildWarnings; ///< その場での作成を警告済みの「パス名と鍵」。描画スレッドだけが触る。
    uint64_t m_lateBuildTotal = 0; ///< その場で作った累計件数。描画スレッドだけが触る。
    std::map<std::string, uint32_t> m_lateBuildsByPass; ///< その場で作った件数のパス名別の内訳。描画スレッドだけが触る。
    /// @note m_readyGraphics / m_readyMesh は描画ごとに表の錠と参照数の操作を払わないための写し。指す PSO は表が参照を持ち続けるので、ClearPipelines (写しも空にする) まで有効。
    std::unordered_map<Key, ID3D12PipelineState*, KeyHash> m_readyGraphics; ///< 完成した PSO の、描画スレッドだけが触る写し。
    std::unordered_map<Key, ID3D12PipelineState*, KeyHash> m_readyMesh; ///< m_readyGraphics のメッシュシェーダー版。
    std::mutex m_persistMutex; ///< 以下の記録を守る。ワーカー・描画スレッド・生産側スレッドが触る。
    std::filesystem::path m_persistPath; ///< 記録のファイル。空なら残さない。
    std::unordered_map<uint64_t, SharedShader> m_persistShaders; ///< 中身のハッシュからシェーダーの中身。
    PersistMap m_persistGraphics; ///< 通常の PSO の記録。
    PersistMap m_persistMesh; ///< メッシュシェーダー PSO の記録。
    std::atomic<bool> m_cancelPrewarm{false}; ///< 終了時に立てる。まだ始まっていない、ファイルから読んだ PSO の作成を飛ばす。
    std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<ID3D12PipelineState>> m_computeCache;  ///< シェーダー識別子からコンピュート PSO へのキャッシュ。
};

} // namespace fbzz::renderer
