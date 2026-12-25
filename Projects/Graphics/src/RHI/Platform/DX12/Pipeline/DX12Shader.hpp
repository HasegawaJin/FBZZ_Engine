/// @file    DX12Shader.hpp
/// @brief   DXBC / DXIL シェーダーバイトコードと入力レイアウト情報の DirectX 12 表現。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Shaders/IShader.hpp>
#include <d3d12.h>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::renderer {

namespace shader_dependency {
struct SourceState;
}

/// @brief コンパイル済みの結果 (CSO) が古いか、無いときの動き。
enum class StaleShaderPolicy : uint8_t {
    COMPILE, ///< HLSL からコンパイルし直す。1 つに数秒かかることがある。
    REFUSE,  ///< コンパイルせずに、読み込みを諦める。
};

class DX12Shader final : public IShader {
public:
    /// @brief シェーダーを使える状態にする。
    /// @param[in] path HLSL のパス。
    /// @param[in] stale コンパイル済みの結果が古いか、無いときの動き。
    /// @return 使えるようになったら true。
    FBZZ_GRAPHICS_API bool Init(const std::string& path, StaleShaderPolicy stale = StaleShaderPolicy::COMPILE);
    /// @note Process-unique bytecode generation; allocator address reuse and reinitialization must never select a previous shader's PSO.
    uint64_t GetCacheIdentity() const { return m_cacheIdentity; }
    /// @brief 頂点・ピクセル・メッシュのバイトコードと入力レイアウトから作る、起動をまたいで変わらないハッシュ。
    /// @note 中身が同じなら同じ値になるので、PSO の鍵とディスクの PSO 記録 (DX12PipelineCacheFile) の両方に使う。中身が変われば鍵も変わる。
    uint64_t GetContentHash() const { return m_contentHash; }
    const std::string& GetPath() const override { return m_path; }
    const ShaderDescriptor& GetDescriptor() const override
    {
        static const ShaderDescriptor empty;
        return m_descriptor ? *m_descriptor : empty;
    }
    std::shared_ptr<const ShaderDescriptor> ShareDescriptor() const override { return m_descriptor; }
    bool IsMeshShader() const override { return !m_meshBlob.empty(); }
    FBZZ_GRAPHICS_API D3D12_SHADER_BYTECODE GetVertexBytecode() const;
    FBZZ_GRAPHICS_API D3D12_SHADER_BYTECODE GetPixelBytecode() const;
    /// @brief .ms.hlsl の MSMain から作成した DXIL bytecode。
    FBZZ_GRAPHICS_API D3D12_SHADER_BYTECODE GetMeshBytecode() const;
    FBZZ_GRAPHICS_API D3D12_SHADER_BYTECODE GetComputeBytecode() const;
    bool IsCompute() const { return !m_computeBlob.empty(); }
    const std::vector<D3D12_INPUT_ELEMENT_DESC>& GetInputLayout() const { return m_inputElements; }
    /// @note リフレクションで密詰め (tightly packed) を仮定して算出した頂点ストライド。
    /// @note 実際の頂点バッファのストライドと一致しない場合、入力レイアウトのオフセットがずれて
    /// @note ジオメトリが壊れる (描画ゼロピクセル化) ため、Submit 側で照合診断に使う。
    uint32_t GetReflectedStride() const { return m_reflectedStride; }

private:
    /// @brief 1 つのシェーダーが持つステージの読み込みで使い回す入力。
    struct StageSource {
        const std::string& path; ///< HLSL のパス。
        const shader_dependency::SourceState& state; ///< include も含めた HLSL の状態。
        std::string base; ///< CSO の置き場所。拡張子なし。
        StaleShaderPolicy stale; ///< CSO が古いか、無いときの動き。
    };
    FBZZ_GRAPHICS_API static std::string CompiledBase(const std::string& path);
    FBZZ_GRAPHICS_API static std::vector<uint8_t> LoadBinary(const std::string& path);
    /// @note PS バイトコード (DXBC / DXIL) から定数とテクスチャバインドをリフレクションする。
    FBZZ_GRAPHICS_API static ShaderDescriptor BuildDescriptor(const std::vector<uint8_t>& psBlob);
    FBZZ_GRAPHICS_API bool ReflectVertexInput();
    /// @brief CSO が新しければ読む。古いか無ければ、source の指定に従って HLSL からコンパイルし直す。compiled にコンパイルしたかを返す。
    /// @return DXIL のバイト列。読めず、コンパイルもしなかったか、できなかったら空。
    FBZZ_GRAPHICS_API static std::vector<uint8_t> LoadOrCompile(const StageSource& source, const std::string& csoPath,
        const char* entry, const char* profile, bool warnWhenCompiling, bool& compiled);
    /// @brief 種類 (メッシュ・コンピュート・頂点 + ピクセル・エラー表示) ごとの読み込みを振り分ける。Init の本体。
    bool LoadStages(const std::string& path, StaleShaderPolicy stale);
    /// @brief 読み込んだバイトコードと入力レイアウトから m_contentHash を作る。
    void ComputeContentHash();
    /// @brief エラー表示用シェーダー (埋め込みバイトコード) を設定する。
    void InitErrorShader(const std::string& path);
    /// @brief メッシュシェーダー + ピクセルシェーダー (.ms.hlsl) を用意する。
    bool InitMeshShader(const StageSource& source);
    /// @brief コンピュートシェーダー (.cs.hlsl) を用意する。
    bool InitComputeShader(const StageSource& source);
    /// @brief 頂点シェーダー + ピクセルシェーダーを用意し、入力レイアウトとマテリアル情報を作る。
    bool InitVertexPixelShader(const StageSource& source);

    std::string m_path;  ///< 読み込んだシェーダーのパス。
    std::shared_ptr<const ShaderDescriptor> m_descriptor; ///< ピクセルシェーダーから公開した不変のレイアウト。リロード前の抽出が所有を継続できる。
    std::vector<uint8_t> m_vertexBlob;  ///< 頂点シェーダーのバイトコード。
    std::vector<uint8_t> m_meshBlob;  ///< メッシュシェーダーのバイトコード。
    std::vector<uint8_t> m_pixelBlob;  ///< ピクセルシェーダーのバイトコード。
    std::vector<uint8_t> m_computeBlob;  ///< コンピュートシェーダーのバイトコード。
    std::vector<std::string> m_semanticNames;  ///< 入力レイアウトのセマンティクス名。m_inputElements が文字列を借りるため保持する。
    std::vector<D3D12_INPUT_ELEMENT_DESC> m_inputElements;  ///< 頂点シェーダーのリフレクションから得た入力レイアウト。
    uint32_t m_reflectedStride = 0;  ///< リフレクションから得た頂点ストライド [byte]。
    uint64_t m_cacheIdentity = 0;  ///< バイトコードの世代の識別子。Compute PSO のキャッシュのキーに使う。
    uint64_t m_contentHash = 0;  ///< バイトコードと入力レイアウトの中身のハッシュ。Graphics PSO の鍵に使う。
};

} // namespace fbzz::renderer
