/// @file    DX12PipelineCacheFile.cpp
/// @brief   PSO の記録のバイナリ形式の読み書き。
/// @author  Hasegawa Jin
/// @date    2026-12-10
#include "DX12PipelineCacheFile.hpp"

#include "DX12Shader.hpp"
#include <cstring>
#include <fstream>
#include <iterator>
#include <system_error>
#include <type_traits>

namespace fbzz::renderer {

namespace {

/// @brief ファイルの先頭 8 バイト。別の種類のファイルを読み違えないための印。
constexpr char MAGIC[8] = {'F', 'B', 'Z', 'Z', 'P', 'S', 'O', '\0'};
/// @brief 1 つの列 (バイトコードや文字列) の長さの上限。壊れたファイルで巨大な確保をしないための歯止め。
constexpr uint64_t MAX_BLOCK_BYTES = 64ull * 1024ull * 1024ull;

/// @brief 小さい値と列をバイト列へ足していく書き手。値はこの機械の並び (リトルエンディアン) のまま書く。
class Writer {
public:
    template<typename T>
    void Value(T value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        const size_t offset = m_bytes.size();
        m_bytes.resize(offset + sizeof(T));
        std::memcpy(m_bytes.data() + offset, &value, sizeof(T));
    }
    void Bytes(const std::vector<uint8_t>& data)
    {
        Value<uint64_t>(data.size());
        m_bytes.insert(m_bytes.end(), data.begin(), data.end());
    }
    void Text(const std::string& text)
    {
        Value<uint64_t>(text.size());
        m_bytes.insert(m_bytes.end(), text.begin(), text.end());
    }
    [[nodiscard]] const std::vector<char>& Data() const { return m_bytes; }

private:
    std::vector<char> m_bytes; ///< 書いた中身。
};

/// @brief Writer の逆。範囲外を読もうとしたら失敗の印を立て、以後は何も読まない。
class Reader {
public:
    explicit Reader(const std::vector<char>& bytes) : m_bytes(bytes) {}
    template<typename T>
    T Value()
    {
        static_assert(std::is_trivially_copyable_v<T>);
        T value{};
        if (!Take(sizeof(T))) {
            return value;
        }
        std::memcpy(&value, m_bytes.data() + m_offset - sizeof(T), sizeof(T));
        return value;
    }
    std::vector<uint8_t> Bytes()
    {
        const uint64_t size = Value<uint64_t>();
        if (size > MAX_BLOCK_BYTES || !Take(size)) {
            m_failed = true;
            return {};
        }
        const auto* begin = m_bytes.data() + m_offset - size;
        return std::vector<uint8_t>(begin, begin + size);
    }
    std::string Text()
    {
        const uint64_t size = Value<uint64_t>();
        if (size > MAX_BLOCK_BYTES || !Take(size)) {
            m_failed = true;
            return {};
        }
        return std::string(m_bytes.data() + m_offset - size, size);
    }
    [[nodiscard]] bool Failed() const { return m_failed; }
    [[nodiscard]] bool AtEnd() const { return m_offset == m_bytes.size(); }

private:
    bool Take(uint64_t size)
    {
        if (m_failed || size > m_bytes.size() - m_offset) {
            m_failed = true;
            return false;
        }
        m_offset += static_cast<size_t>(size);
        return true;
    }

    const std::vector<char>& m_bytes; ///< 読む中身。
    size_t m_offset = 0; ///< 次に読む位置。
    bool m_failed = false; ///< 範囲外を読もうとしたか。
};

/// @brief D3D12 の記述からバイトコードを複製する。
std::vector<uint8_t> CopyBytecode(D3D12_SHADER_BYTECODE bytecode)
{
    const auto* bytes = static_cast<const uint8_t*>(bytecode.pShaderBytecode);
    return bytes ? std::vector<uint8_t>(bytes, bytes + bytecode.BytecodeLength) : std::vector<uint8_t>{};
}

} // namespace

DX12ShaderSnapshot DX12ShaderSnapshot::From(const DX12Shader& shader)
{
    // 作成に要る中身だけを値で写す。入力レイアウトの意味名はシェーダーが持つ文字列を指しているので、文字列ごと写す。
    DX12ShaderSnapshot snapshot;
    snapshot.path = shader.GetPath();
    if (shader.IsMeshShader()) {
        snapshot.mesh = CopyBytecode(shader.GetMeshBytecode());
    } else {
        snapshot.vertex = CopyBytecode(shader.GetVertexBytecode());
    }
    snapshot.pixel = CopyBytecode(shader.GetPixelBytecode());
    snapshot.inputLayout = shader.GetInputLayout();
    snapshot.semanticNames.reserve(snapshot.inputLayout.size());
    for (auto& element : snapshot.inputLayout) {
        snapshot.semanticNames.emplace_back(element.SemanticName ? element.SemanticName : "");
        element.SemanticName = nullptr;
    }
    return snapshot;
}

bool DX12PipelineCacheFile::Write(const std::filesystem::path& path) const
{
    // 先頭の印・版・ルートシグネチャの種類、シェーダーの表、PSO の鍵の順に書く。
    Writer out;
    for (const char c : MAGIC) {
        out.Value(c);
    }
    out.Value<uint32_t>(FORMAT_VERSION);
    out.Value<uint8_t>(bindlessEnabled ? 1u : 0u);

    out.Value<uint64_t>(shaders.size());
    for (const auto& [hash, shader] : shaders) {
        out.Value<uint64_t>(hash);
        out.Text(shader.path);
        out.Bytes(shader.vertex);
        out.Bytes(shader.pixel);
        out.Bytes(shader.mesh);
        out.Value<uint64_t>(shader.inputLayout.size());
        for (size_t index = 0; index < shader.inputLayout.size(); ++index) {
            const auto& element = shader.inputLayout[index];
            out.Text(index < shader.semanticNames.size() ? shader.semanticNames[index] : std::string{});
            out.Value<uint32_t>(element.SemanticIndex);
            out.Value<uint32_t>(static_cast<uint32_t>(element.Format));
            out.Value<uint32_t>(element.InputSlot);
            out.Value<uint32_t>(element.AlignedByteOffset);
            out.Value<uint32_t>(static_cast<uint32_t>(element.InputSlotClass));
            out.Value<uint32_t>(element.InstanceDataStepRate);
        }
    }

    out.Value<uint64_t>(pipelines.size());
    for (const auto& pipeline : pipelines) {
        out.Value<uint64_t>(pipeline.shaderHash);
        out.Value<uint8_t>(static_cast<uint8_t>(pipeline.state.rasterizer));
        out.Value<uint8_t>(static_cast<uint8_t>(pipeline.state.blend));
        out.Value<uint8_t>(static_cast<uint8_t>(pipeline.state.depth));
        out.Value<int32_t>(pipeline.state.depthBias);
        out.Value<float>(pipeline.state.depthBiasSlope);
        out.Value<uint8_t>(static_cast<uint8_t>(pipeline.state.stencil));
        out.Value<uint8_t>(static_cast<uint8_t>(pipeline.topology));
        out.Value<uint32_t>(static_cast<uint32_t>(pipeline.renderTargetFormat));
        out.Value<uint32_t>(pipeline.renderTargetCount);
        out.Value<uint8_t>(pipeline.reversedZ ? 1u : 0u);
        out.Value<uint8_t>(pipeline.withStencil ? 1u : 0u);
        out.Value<uint8_t>(pipeline.meshShader ? 1u : 0u);
        out.Value<uint32_t>(pipeline.unusedSessions);
    }

    // 一時ファイルへ書き切ってから置き換える。書く途中で落ちても、前回のファイルは壊れない。
    /// @see https://en.cppreference.com/w/cpp/filesystem/rename std::filesystem::rename (既存の通常ファイルは置き換える)
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            return false;
        }
        file.write(out.Data().data(), static_cast<std::streamsize>(out.Data().size()));
        if (!file) {
            return false;
        }
    }
    std::filesystem::rename(temporary, path, error);
    return !error;
}

std::optional<DX12PipelineCacheFile> DX12PipelineCacheFile::Read(const std::filesystem::path& path, bool bindlessEnabled)
{
    // ファイルを丸ごと読む。無ければ記録なしとして扱う。
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Reader in(bytes);

    // 先頭の印・版・ルートシグネチャの種類が今と合わなければ、中身を信用せず捨てる。
    for (const char expected : MAGIC) {
        if (in.Value<char>() != expected) {
            return std::nullopt;
        }
    }
    if (in.Value<uint32_t>() != FORMAT_VERSION) {
        return std::nullopt;
    }
    DX12PipelineCacheFile result;
    result.bindlessEnabled = in.Value<uint8_t>() != 0;
    if (in.Failed() || result.bindlessEnabled != bindlessEnabled) {
        return std::nullopt;
    }

    // シェーダーの表。
    const uint64_t shaderCount = in.Value<uint64_t>();
    for (uint64_t shaderIndex = 0; shaderIndex < shaderCount && !in.Failed(); ++shaderIndex) {
        const uint64_t hash = in.Value<uint64_t>();
        DX12ShaderSnapshot shader;
        shader.path = in.Text();
        shader.vertex = in.Bytes();
        shader.pixel = in.Bytes();
        shader.mesh = in.Bytes();
        const uint64_t elementCount = in.Value<uint64_t>();
        if (elementCount > D3D12_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT) {
            return std::nullopt;
        }
        for (uint64_t elementIndex = 0; elementIndex < elementCount && !in.Failed(); ++elementIndex) {
            shader.semanticNames.push_back(in.Text());
            D3D12_INPUT_ELEMENT_DESC element{};
            element.SemanticIndex = in.Value<uint32_t>();
            element.Format = static_cast<DXGI_FORMAT>(in.Value<uint32_t>());
            element.InputSlot = in.Value<uint32_t>();
            element.AlignedByteOffset = in.Value<uint32_t>();
            element.InputSlotClass = static_cast<D3D12_INPUT_CLASSIFICATION>(in.Value<uint32_t>());
            element.InstanceDataStepRate = in.Value<uint32_t>();
            shader.inputLayout.push_back(element);
        }
        result.shaders.emplace(hash, std::move(shader));
    }

    // PSO の鍵。表に無いシェーダーを指す鍵は捨てる。
    const uint64_t pipelineCount = in.Value<uint64_t>();
    for (uint64_t pipelineIndex = 0; pipelineIndex < pipelineCount && !in.Failed(); ++pipelineIndex) {
        DX12PersistedPipeline pipeline;
        pipeline.shaderHash = in.Value<uint64_t>();
        pipeline.state.rasterizer = static_cast<RasterizerMode>(in.Value<uint8_t>());
        pipeline.state.blend = static_cast<BlendMode>(in.Value<uint8_t>());
        pipeline.state.depth = static_cast<DepthMode>(in.Value<uint8_t>());
        pipeline.state.depthBias = in.Value<int32_t>();
        pipeline.state.depthBiasSlope = in.Value<float>();
        pipeline.state.stencil = static_cast<StencilMode>(in.Value<uint8_t>());
        pipeline.topology = static_cast<PrimitiveTopology>(in.Value<uint8_t>());
        pipeline.renderTargetFormat = static_cast<DXGI_FORMAT>(in.Value<uint32_t>());
        pipeline.renderTargetCount = in.Value<uint32_t>();
        pipeline.reversedZ = in.Value<uint8_t>() != 0;
        pipeline.withStencil = in.Value<uint8_t>() != 0;
        pipeline.meshShader = in.Value<uint8_t>() != 0;
        pipeline.unusedSessions = in.Value<uint32_t>();
        if (!in.Failed() && result.shaders.contains(pipeline.shaderHash)) {
            result.pipelines.push_back(pipeline);
        }
    }

    // 途中で切れた・余りがあるファイルは壊れているとみなす。
    if (in.Failed() || !in.AtEnd()) {
        return std::nullopt;
    }
    return result;
}

} // namespace fbzz::renderer
