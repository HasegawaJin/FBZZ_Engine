/// @file    FakeRayTracingDevice.hpp
/// @brief   GPU を使わずに RT の計画・資源・持ち主を確かめる偽のデバイス。加速構造の作成と構築の呼び出しを記録する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note RayQuery と bindless が使える能力を返し、頂点・インデックス・構造化バッファは中身を写して持つ (表の中身を比べるため)。
#pragma once
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/AccelerationStructure.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::tests {

/// @brief 偽のデバイスが記録した加速構造の作成 1 件。
struct FakeAccelerationCreate {
    renderer::AccelerationStructureKind kind = renderer::AccelerationStructureKind::BOTTOM_LEVEL; ///< BLAS か TLAS か。
    renderer::AccelerationStructureDesc desc; ///< 作成に渡された入力の写し (形状またはインスタンス)。
};

/// @brief 偽のデバイスが記録した呼び出しの列。テストが読み、偽のデバイスが書く。
struct FakeRayTracingLog {
    std::vector<FakeAccelerationCreate> creates; ///< 作成した加速構造 (作った順)。
    std::vector<std::string> events; ///< 構築とテストの観測の順序 ("build:BLAS"・"build:TLAS"・テストが足す印)。
    bool rejectBuilds = false; ///< true なら構築を拒む (非同期コンピュートの区間などで拒まれる場合の代わり)。

    /// @param[in] kind 数える種類。
    /// @return 作成した加速構造のうち kind の数。
    [[nodiscard]] size_t CreatedCount(renderer::AccelerationStructureKind kind) const
    {
        size_t count = 0;
        for (const auto& create : creates) {
            count += create.kind == kind ? 1u : 0u;
        }
        return count;
    }

    /// @param[in] event 数える印。
    /// @return events のうち event と一致する数。
    [[nodiscard]] size_t EventCount(const std::string& event) const
    {
        size_t count = 0;
        for (const auto& recorded : events) {
            count += recorded == event ? 1u : 0u;
        }
        return count;
    }
};

/// @brief 頂点・インデックスの偽のバッファ。中身の版は作成時に 1、更新のたびに増える。
class FakeRayBuffer final : public renderer::IBuffer {
public:
    /// @param[in] size 大きさ [byte]。
    /// @param[in] stride 要素の間隔 [byte]。
    /// @param[in] srvIndex bindless の SRV 添字。
    FakeRayBuffer(size_t size, uint32_t stride, uint32_t srvIndex) : m_size(size), m_stride(stride), m_srvIndex(srvIndex) {}
    void Update(const void*, size_t) override { ++m_contentVersion; }
    size_t GetSize() const override { return m_size; }
    uint32_t GetStride() const override { return m_stride; }
    uint32_t GetBindlessSrvIndex() const override { return m_srvIndex; }
    uint64_t GetContentVersion() const override { return m_contentVersion; }
private:
    size_t m_size = 0; ///< 大きさ [byte]。
    uint32_t m_stride = 0; ///< 要素の間隔 [byte]。
    uint32_t m_srvIndex = 0; ///< bindless の SRV 添字。
    uint64_t m_contentVersion = 1; ///< 中身の版。
};

/// @brief ヒット表・材質表の偽の構造化バッファ。作成時の中身を写して持つ。
class FakeRayStructuredBuffer final : public renderer::IStructuredBuffer {
public:
    /// @param[in] data 初期の中身。null なら 0 で埋める。
    /// @param[in] count 要素数。
    /// @param[in] stride 要素の大きさ [byte]。
    /// @param[in] bindlessIndex bindless の添字。
    FakeRayStructuredBuffer(const void* data, uint32_t count, uint32_t stride, uint32_t bindlessIndex)
        : m_bytes(static_cast<size_t>(count) * stride), m_count(count), m_stride(stride), m_bindlessIndex(bindlessIndex)
    {
        if (data != nullptr && !m_bytes.empty()) {
            std::memcpy(m_bytes.data(), data, m_bytes.size());
        }
    }
    void Update(const void* data, size_t sizeBytes) override { std::memcpy(m_bytes.data(), data, (std::min)(sizeBytes, m_bytes.size())); }
    uint32_t GetElementCount() const override { return m_count; }
    uint32_t GetStride() const override { return m_stride; }
    size_t GetSize() const override { return m_bytes.size(); }
    uint32_t GetBindlessIndex() const override { return m_bindlessIndex; }
    /// @return 作成時 (または最後の Update) の中身。
    [[nodiscard]] const std::vector<uint8_t>& Bytes() const { return m_bytes; }
private:
    std::vector<uint8_t> m_bytes; ///< 中身の写し。
    uint32_t m_count = 0; ///< 要素数。
    uint32_t m_stride = 0; ///< 要素の大きさ [byte]。
    uint32_t m_bindlessIndex = 0; ///< bindless の添字。
};

/// @brief 偽の加速構造。構築の呼び出しで構築済みになる。
class FakeAccelerationStructure final : public renderer::IAccelerationStructure {
public:
    /// @param[in] kind BLAS か TLAS か。
    /// @param[in] bindlessIndex 構築後の TLAS が返す bindless の添字。
    FakeAccelerationStructure(renderer::AccelerationStructureKind kind, uint32_t bindlessIndex) : m_kind(kind), m_bindlessIndex(bindlessIndex) {}
    renderer::AccelerationStructureKind GetKind() const override { return m_kind; }
    size_t GetSize() const override { return 256; }
    bool IsBuilt() const override { return m_built; }
    uint32_t GetBindlessIndex() const override
    {
        return m_built && m_kind == renderer::AccelerationStructureKind::TOP_LEVEL ? m_bindlessIndex : renderer::INVALID_BINDLESS_INDEX;
    }
    /// @brief 構築済みにする。偽のデバイスの構築の呼び出しだけが使う。
    void MarkBuilt() { m_built = true; }
private:
    renderer::AccelerationStructureKind m_kind; ///< BLAS か TLAS か。
    uint32_t m_bindlessIndex = 0; ///< 構築後の TLAS の bindless 添字。
    bool m_built = false; ///< 構築の呼び出しを受けたか。
};

/// @brief RT の能力を返し、加速構造の作成と構築を記録する偽のデバイス (IRenderer の束ね全体を満たす)。
/// @note 描画・ディスパッチは何もしない。計画 (パスの順と依存)・資源 (alias の有無)・持ち主 (準備の回数) の確かめ専用。
class FakeRayTracingDevice final : public renderer::IRenderer {
public:
    /// @param[in,out] log 呼び出しの記録先。デバイスより長く生きること。
    explicit FakeRayTracingDevice(FakeRayTracingLog& log) : m_log(log) {}
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall&, renderer::ResourceManager&) override {}
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override {}
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 8; }
    uint32_t GetHeight() const override { return 8; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    renderer::GraphicsCapabilities GetCapabilities() const override
    {
        renderer::GraphicsCapabilities capabilities;
        capabilities.bindless = true;
        capabilities.inlineRayQuery = true;
        return capabilities;
    }
    bool BuildAccelerationStructure(renderer::ResourceHandle<renderer::AccelerationStructureTag> handle,
        renderer::ResourceManager& resources) override
    {
        // 構築を 1 件記録し、拒む指定が無ければ構築済みにする。構築済みの AS をもう一度構築しようとしたら拒む (実機と同じ)。
        auto* structure = static_cast<FakeAccelerationStructure*>(resources.Get(handle));
        if (structure == nullptr || structure->IsBuilt() || m_log.rejectBuilds) {
            m_log.events.push_back("reject");
            return false;
        }
        const bool topLevel = structure->GetKind() == renderer::AccelerationStructureKind::TOP_LEVEL;
        m_log.events.push_back(topLevel ? "build:TLAS" : "build:BLAS");
        structure->MarkBuilt();
        return true;
    }
private:
    std::unique_ptr<renderer::IAccelerationStructure> CreateNativeAccelerationStructure(
        const renderer::AccelerationStructureDesc& desc, renderer::ResourceManager&) override
    {
        m_log.creates.push_back({desc.kind, desc});
        return std::make_unique<FakeAccelerationStructure>(desc.kind, ++m_nextBindless);
    }
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t size, uint32_t stride) override
    {
        return std::make_unique<FakeRayBuffer>(size, stride, ++m_nextBindless);
    }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t count) override
    {
        return std::make_unique<FakeRayBuffer>(static_cast<size_t>(count) * sizeof(uint32_t), static_cast<uint32_t>(sizeof(uint32_t)), ++m_nextBindless);
    }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void* data, uint32_t count, uint32_t stride) override
    {
        return std::make_unique<FakeRayStructuredBuffer>(data, count, stride, ++m_nextBindless);
    }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void* data, uint32_t count, uint32_t stride) override
    {
        return std::make_unique<FakeRayStructuredBuffer>(data, count, stride, ++m_nextBindless);
    }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t) override { return {}; }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }

    FakeRayTracingLog& m_log; ///< 呼び出しの記録先 (非所有)。
    uint32_t m_nextBindless = 0; ///< 次に割り当てる bindless 添字。0 は使わない。
};

} // namespace fbzz::tests
