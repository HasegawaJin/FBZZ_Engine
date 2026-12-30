/// @file    ResourceTrackingRenderer.hpp
/// @brief   資源の生成・返却と転送バイトを記録する CPU backend。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fbzz::testkit {

/// @brief GPU を使わず、描画リソースの寿命と転送内容を検査するテスト用レンダラー。
class ResourceTrackingRenderer final : public renderer::IRenderer {
public:
    size_t m_texturesAlive = 0; ///< 現在生存しているテクスチャ数。
    size_t m_buffersAlive = 0; ///< 現在生存している頂点・添字バッファの合計数。
    size_t m_constantsAlive = 0; ///< 現在生存している定数バッファ数。
    size_t m_texturesCreated = 0; ///< このレンダラーが生成したテクスチャの累計数。
    size_t m_shadersCreated = 0; ///< このレンダラーが生成したシェーダーの累計数。
    size_t m_shaderDescriptorsShared = 0; ///< シェーダーから不変の記述子の共有所有権を取得した回数。
    size_t m_structuredAlive = 0; ///< 現在生存している構造化バッファ数。
    size_t m_pipelinesAlive = 0; ///< 現在生存しているパイプライン状態の数。
    size_t m_targetsAlive = 0; ///< 現在生存しているレンダーターゲット数。
    size_t m_dispatches = 0; ///< Dispatch を受け取った累計回数。
    int m_failTargetAfter = -1; ///< 失敗させるまでに許すレンダーターゲット生成回数。負値なら無制限。
    int m_failConstantAfter = -1; ///< 失敗させるまでに許す定数バッファ生成回数。負値なら無制限。
    int m_failVertexAfter = -1; ///< 失敗させるまでに許す頂点バッファ生成回数。負値なら無制限。
    int m_failIndexAfter = -1; ///< 失敗させるまでに許す添字バッファ生成回数。負値なら無制限。
    std::string m_failShader; ///< このパスのシェーダーは作成を失敗させる。空ならどれも失敗させない。
    bool m_supportTexture3D = true; ///< 3D テクスチャの生成を許可する場合に true。
    bool m_supportDynamicTextures = false; ///< 動的テクスチャ (動的フォントのアトラスなど) の生成を許可する場合に true。寿命だけを数え、転送内容は記録しない。
    bool m_supportRenderTargetTextures = false; ///< 描画先の色・深度の SRV ラッパー (テクスチャ) を作る場合に true。既定では作らず、テクスチャの数え方を変えない。
    /// @note true の間は SupportsMeshShaders が true を返し、`.ms.hlsl` のシェーダーをメッシュシェーダーとして作る。メッシュレットの定数を記録するテストだけが使う。
    bool m_supportMeshShaders = false; ///< メッシュシェーダーに対応した描画器として振る舞う場合に true。
    /// @note true の間は SupportsIndirectDraw が true を返し、配置物の GPU カリング (間接描画) の経路に入れる。Dispatch と描画は記録するだけで実行しない。
    bool m_supportIndirectDraw = false; ///< 間接描画に対応した描画器として振る舞う場合に true。
    /// @note true の間は GetCapabilities が非同期コンピュートのキューを持つと答え、描画グラフがパスをコンピュートキューへ渡す計画を作る。受け渡し (QUEUE_*) は記録するだけで実行しない。
    bool m_asyncComputeQueue = false; ///< 非同期コンピュートのキューを持つ描画器として振る舞う場合に true。
    /// @brief 実描画器が確保するはずの描画先・Compute テクスチャ 1 枚の要求。m_measureAllocations が true の間だけ記録する。
    struct Allocation {
        enum class Kind { RENDER_TARGET, COMPUTE_TEXTURE_2D, COMPUTE_TEXTURE_3D }; ///< 確保した資源の種別。
        Kind kind = Kind::RENDER_TARGET; ///< 確保した資源の種別。
        uint32_t width = 0; ///< 横幅 (ピクセル)。
        uint32_t height = 0; ///< 縦幅 (ピクセル)。
        uint32_t depth = 1; ///< 奥行き (3D テクスチャだけ 1 より大きい)。
        renderer::RenderTargetDesc desc{}; ///< 描画先の記述 (RENDER_TARGET のときだけ意味を持つ)。
        const void* native = nullptr; ///< 生成した実体のアドレス。ResourceManager::Get が返すポインターと一致する。
        bool placed = false; ///< ヒープへ置いた資源か。true の間は確保量をヒープ側で数える (m_heaps)。
        const void* heap = nullptr; ///< 置いたヒープの実体のアドレス (placed のときだけ)。
        uint64_t offset = 0; ///< ヒープ先頭からの位置 [byte] (placed のときだけ)。
    };
    /// @brief 作られたヒープ 1 つの記録。m_measureAllocations が true の間だけ記録する。
    struct HeapRecord {
        const void* native = nullptr; ///< ヒープの実体のアドレス。Allocation::heap と一致する。
        uint64_t sizeBytes = 0; ///< 要求された大きさ [byte]。
        renderer::ResourceHeapKind kind = renderer::ResourceHeapKind::ALL; ///< 置ける資源の種類。
        bool alive = true; ///< まだ解放されていないか。
    };
    std::vector<HeapRecord> m_heaps; ///< 作成順のヒープの記録。解放されたものも alive=false で残る。
    size_t m_graphBarrierSubmissions = 0; ///< SubmitGraphBarriers を受け取った累計回数。
    /// @note 実描画器 (DX12) の確保量を GPU なしで数える測定テスト用。バイト数は記録から BytesPerPixel で求める。既定 (false) の挙動は変えない。
    bool m_measureAllocations = false; ///< true の間、描画先の色面の数を要求どおりに返し、Compute テクスチャ (2D) も作り、確保の要求を m_allocations へ記録する。
    std::vector<Allocation> m_allocations; ///< m_measureAllocations が true の間に確保した資源の要求を作成順に並べたもの。
    /// @brief 束縛の記録で資源 1 つを識別する値。描画先の面 (色の番号または深度) か、テクスチャ単体の実体。
    struct BindingKey {
        const void* base = nullptr; ///< 描画先またはテクスチャ単体の実体のアドレス。
        uint32_t sub = 0; ///< 描画先の面。色は面の番号、深度は DEPTH_SUB。テクスチャ単体は 0。
        bool operator==(const BindingKey&) const = default;
    };
    static constexpr uint32_t DEPTH_SUB = 0xFFFFu; ///< BindingKey::sub が深度面を指す値。
    /// @brief SubmitGraphBarriers で受け取ったバリア 1 本を、資源の面の識別へ引いたもの。
    struct GraphBarrierRecord {
        renderer::GraphBarrierKind kind = renderer::GraphBarrierKind::TRANSITION; ///< 種類。
        renderer::GraphResourceUse before = renderer::GraphResourceUse::EXTERNAL; ///< 計画が見込む前の使い方。
        renderer::GraphResourceUse after = renderer::GraphResourceUse::EXTERNAL; ///< 後の使い方。
        std::vector<BindingKey> planes; ///< 対象の面の識別 (描画先の色の面なら色の全面、深度の面なら深度、テクスチャは 1 枚)。AS_SYNC・QUEUE_* と実体の無い資源は空。
        renderer::GraphQueue queue = renderer::GraphQueue::GRAPHICS; ///< QUEUE_* の相手のキュー、または切り替えた後に面を触るキュー。
        bool operator==(const GraphBarrierRecord&) const = default;
    };
    /// @brief 描画先の設定・描画・Dispatch・グラフのバリアを、実行順に 1 件ずつ記録したもの。
    struct BindingEvent {
        enum class Kind { SET_TARGET, DRAW, DISPATCH, GRAPH_BARRIERS }; ///< 記録した呼び出しの種別。GRAPH_BARRIERS は SubmitGraphBarriers (barriers に中身)。
        Kind kind = Kind::DRAW; ///< 記録した呼び出しの種別。
        std::vector<BindingKey> sampled; ///< 読む資源 (描画のテクスチャ、Dispatch の SRV)。
        std::vector<BindingKey> written; ///< 書く資源 (描画先の面、Dispatch の UAV)。
        std::vector<GraphBarrierRecord> barriers; ///< GRAPH_BARRIERS で受け取ったバリアを、受け取った順に並べたもの。
    };
    /// @note 実描画器の状態追跡 (DX12StateTracker) が溜める遷移の数を GPU なしで見積もる測定テスト用。m_measureAllocations と m_supportRenderTargetTextures も true にして使う。
    bool m_recordBindings = false; ///< true の間、Submit・Dispatch・SetRenderTarget が触る資源を m_events へ記録する。
    std::vector<BindingEvent> m_events; ///< m_recordBindings が true の間に記録した呼び出しの列。
    bool m_captureStructuredBytes = false; ///< 内容を検証するテストでだけ構造化バッファの転送バイトをコピーする。
    bool m_supportStructuredRegions = false; ///< 構造化バッファの部分転送をこのバックエンドが処理する場合に true。
    renderer::ShaderDescriptor m_shaderDescriptor; ///< 新しいシェーダーへ返す記述子のひな型。
    std::unordered_map<const renderer::IConstantBuffer*, std::vector<uint8_t>> m_constantBytes; ///< 生存中の定数バッファごとに保持する転送内容。
    std::unordered_map<const renderer::IStructuredBuffer*, std::vector<uint8_t>> m_structuredBytes; ///< 収集を有効にして生成した構造化バッファごとの転送内容。
    std::vector<renderer::DrawCall>* m_drawCalls = nullptr; ///< Submit の引数を追記する非所有の記録先。nullptr なら無記録。

    /// @name この描画器が作った資源へ、上位が付けたデバッグ用の名前
    /// @param[in] resource この描画器の CreateNative* が作った資源。
    /// @{
    static const std::string& DebugName(const renderer::ITexture& resource) { return static_cast<const Texture&>(resource).m_debugName; }
    static const std::string& DebugName(const renderer::IRenderTarget& resource) { return static_cast<const Target&>(resource).m_debugName; }
    static const std::string& DebugName(const renderer::IBuffer& resource) { return static_cast<const Buffer&>(resource).m_debugName; }
    static const std::string& DebugName(const renderer::IStructuredBuffer& resource) { return static_cast<const StructuredBuffer&>(resource).m_debugName; }
    /// @}

    void Shutdown() override {}
    bool SupportsMeshShaders() const override { return m_supportMeshShaders; }
    bool SupportsIndirectDraw() const override { return m_supportIndirectDraw; }
    renderer::GraphicsCapabilities GetCapabilities() const override
    {
        renderer::GraphicsCapabilities capabilities;
        capabilities.asyncComputeQueue = m_asyncComputeQueue;
        return capabilities;
    }
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall& call, renderer::ResourceManager& resources) override
    {
        if (m_drawCalls) {
            m_drawCalls->push_back(call);
        }
        if (m_recordBindings) {
            RecordDraw(call, resources);
        }
    }
    void Dispatch(const renderer::ComputeCall& call, renderer::ResourceManager& resources) override
    {
        ++m_dispatches;
        if (m_recordBindings) {
            RecordDispatch(call, resources);
        }
    }
    /// @note 間接描画に対応した振る舞いの間だけ Dispatch を受け付けて記録する。そうでなければ既定どおり失敗を返し、呼び出し側は CPU の経路へ戻る。
    bool TryDispatch(const renderer::ComputeCall& call, renderer::ResourceManager& resources) override
    {
        if (!m_supportIndirectDraw) {
            return false;
        }
        Dispatch(call, resources);
        return true;
    }
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 1; }
    uint32_t GetHeight() const override { return 1; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag> handle, renderer::ResourceManager& resources) override
    {
        if (m_recordBindings) {
            RecordSetTarget(handle, resources);
        }
    }
    void ClearDepth() override {}
    void SubmitGraphBarriers(std::span<const renderer::GraphBarrierCommand> barriers, renderer::ResourceManager& resources) override
    {
        ++m_graphBarrierSubmissions;
        if (m_recordBindings) {
            RecordGraphBarriers(barriers, resources);
        }
    }
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
private:
    /// @brief テクスチャ 1 枚を識別する値へ変える。描画先の SRV ラッパーは元の描画先の面を指す。
    BindingKey KeyOfTexture(const renderer::ITexture* texture) const
    {
        const auto found = m_textureSources.find(texture);
        return found != m_textureSources.end() ? found->second : BindingKey{texture, 0};
    }
    /// @brief 描画のテクスチャ束縛を読む資源として記録する。
    void RecordDraw(const renderer::DrawCall& call, renderer::ResourceManager& resources)
    {
        BindingEvent event;
        event.kind = BindingEvent::Kind::DRAW;
        for (const auto handle : call.textures) {
            if (const auto* texture = handle.IsValid() ? resources.Get(handle) : nullptr) {
                event.sampled.push_back(KeyOfTexture(texture));
            }
        }
        m_events.push_back(std::move(event));
    }
    /// @brief Dispatch のテクスチャ・構造化バッファの束縛を、読む資源と書く資源に分けて記録する。
    void RecordDispatch(const renderer::ComputeCall& call, renderer::ResourceManager& resources)
    {
        BindingEvent event;
        event.kind = BindingEvent::Kind::DISPATCH;
        for (const auto handle : call.srvInputs) {
            if (const auto* texture = handle.IsValid() ? resources.Get(handle) : nullptr) {
                event.sampled.push_back(KeyOfTexture(texture));
            }
        }
        for (const auto handle : call.uavOutputs) {
            if (const auto* texture = handle.IsValid() ? resources.Get(handle) : nullptr) {
                event.written.push_back(KeyOfTexture(texture));
            }
        }
        for (const auto handle : call.srvBuffers) {
            if (const auto* buffer = handle.IsValid() ? resources.Get(handle) : nullptr) {
                event.sampled.push_back({buffer, 0});
            }
        }
        for (const auto handle : call.uavBuffers) {
            if (const auto* buffer = handle.IsValid() ? resources.Get(handle) : nullptr) {
                event.written.push_back({buffer, 0});
            }
        }
        m_events.push_back(std::move(event));
    }
    /// @brief 描画先の設定を、色の全面と深度面を書く資源として記録する。深度の有無は確保の記録から引く。
    void RecordSetTarget(renderer::ResourceHandle<renderer::RenderTargetTag> handle, renderer::ResourceManager& resources)
    {
        const auto* target = handle.IsValid() ? resources.Get(handle) : nullptr;
        if (!target) {
            return;
        }
        BindingEvent event;
        event.kind = BindingEvent::Kind::SET_TARGET;
        event.written = TargetPlanes(target);
        m_events.push_back(std::move(event));
    }
    /// @brief 描画先の面 (色の全面と、深度があれば深度) を並べる。深度の有無は確保の記録から引く。
    std::vector<BindingKey> TargetPlanes(const renderer::IRenderTarget* target) const
    {
        std::vector<BindingKey> planes;
        for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
            planes.push_back({target, index});
        }
        for (auto it = m_allocations.rbegin(); it != m_allocations.rend(); ++it) {
            if (it->native == target) {
                if (it->desc.withDepth) {
                    planes.push_back({target, DEPTH_SUB});
                }
                break;
            }
        }
        return planes;
    }
    /// @brief グラフのバリアを、資源の面の識別へ引いて記録する。
    void RecordGraphBarriers(std::span<const renderer::GraphBarrierCommand> barriers, renderer::ResourceManager& resources)
    {
        BindingEvent event;
        event.kind = BindingEvent::Kind::GRAPH_BARRIERS;
        for (const auto& barrier : barriers) {
            GraphBarrierRecord record{barrier.kind, barrier.before, barrier.after, {}, barrier.queue};
            if (const auto* target = barrier.target.IsValid() ? resources.Get(barrier.target) : nullptr) {
                // バリアが指す面 (色の全面か深度) だけを残す。
                const bool depthPlane = barrier.plane == renderer::GraphResourcePlane::DEPTH;
                for (const BindingKey& key : TargetPlanes(target)) {
                    if ((key.sub == DEPTH_SUB) == depthPlane) {
                        record.planes.push_back(key);
                    }
                }
            }
            if (const auto* texture = barrier.texture.IsValid() ? resources.Get(barrier.texture) : nullptr) {
                record.planes.push_back(KeyOfTexture(texture));
            }
            event.barriers.push_back(std::move(record));
        }
        m_events.push_back(std::move(event));
    }
    std::unordered_map<const renderer::ITexture*, BindingKey> m_textureSources; ///< 描画先の SRV ラッパーから、元の描画先の面への対応。
    class StructuredBuffer final : public renderer::IStructuredBuffer {
    public:
        StructuredBuffer(const void* data, uint32_t count, uint32_t stride, ResourceTrackingRenderer& device)
            : m_count(count), m_stride(stride), m_device(device), m_capture(device.m_captureStructuredBytes)
        {
            ++m_device.m_structuredAlive;

            // 計数だけを使うベンチでは、バッファ本体と同じ大きさの領域を確保しない。
            if (m_capture) {
                auto& bytes = m_device.m_structuredBytes[this];
                bytes.resize(GetSize());
                if (data) {
                    std::memcpy(bytes.data(), data, bytes.size());
                }
            }
        }
        ~StructuredBuffer() override
        {
            --m_device.m_structuredAlive;
            if (m_capture) {
                m_device.m_structuredBytes.erase(this);
            }
        }
        void Update(const void* data, size_t size) override
        {
            if (m_capture && data && size <= GetSize()) {
                std::memcpy(m_device.m_structuredBytes[this].data(), data, size);
            }
        }
        bool UpdateRegion(const void* data, size_t size, size_t offset) override
        {
            // 部分転送を利用できない場合のテストは、基底インターフェースと同じ結果を受け取る。
            if (!m_device.m_supportStructuredRegions) {
                return IStructuredBuffer::UpdateRegion(data, size, offset);
            }

            if (!data) {
                return false;
            }
            const size_t bufferBytes = GetSize();
            if (offset > bufferBytes || size > bufferBytes - offset) {
                return false;
            }
            if (m_capture) {
                std::memcpy(m_device.m_structuredBytes[this].data() + offset, data, size);
            }
            return true;
        }
        uint32_t GetElementCount() const override { return m_count; }
        uint32_t GetStride() const override { return m_stride; }
        size_t GetSize() const override { return static_cast<size_t>(m_count) * m_stride; }
        uint32_t GetBindlessIndex() const override { return 1; }
        uint32_t GetBindlessUavIndex() const override { return 1; }
        void SetDebugName(std::string_view name) override { m_debugName = name; }
        std::string m_debugName; ///< 上位が付けた名前。
    private:
        uint32_t m_count; ///< 構造化バッファの要素数。
        uint32_t m_stride; ///< 1 要素あたりのバイト数。
        ResourceTrackingRenderer& m_device; ///< 転送内容と生存件数を持つ生成元。バッファより長く生存する。
        bool m_capture; ///< 生成時に選択した転送内容の記録設定。
    };
    /// @brief 記録付きのヒープ。解放されたら記録へ alive=false を書く。
    class Heap final : public renderer::IResourceHeap {
    public:
        Heap(ResourceTrackingRenderer& device, const renderer::ResourceHeapDesc& desc) : m_device(device), m_desc(desc) {}
        ~Heap() override
        {
            for (auto& record : m_device.m_heaps) {
                if (record.native == this) {
                    record.alive = false;
                }
            }
        }
        uint64_t GetSizeBytes() const override { return m_desc.sizeBytes; }
        renderer::ResourceHeapKind GetKind() const override { return m_desc.kind; }
    private:
        ResourceTrackingRenderer& m_device; ///< 記録先。ヒープより長く生存する。
        renderer::ResourceHeapDesc m_desc; ///< 作成時の記述。
    };
    class Pipeline final : public renderer::IPipelineState {
    public:
        Pipeline(renderer::PipelineStateDesc desc, size_t& alive) : m_desc(desc), m_alive(alive) { ++m_alive; }
        ~Pipeline() override { --m_alive; }
        const renderer::PipelineStateDesc& GetDesc() const override { return m_desc; }
    private:
        renderer::PipelineStateDesc m_desc; ///< 生成時に渡されたパイプライン状態の記述子。
        size_t& m_alive; ///< 生成元が持つ生存パイプライン数。
    };
    class Target final : public renderer::IRenderTarget {
    public:
        Target(uint32_t width, uint32_t height, uint32_t colorCount, size_t& alive)
            : m_width(width), m_height(height), m_colorCount(colorCount), m_alive(alive) { ++m_alive; }
        ~Target() override { --m_alive; }
        uint32_t GetWidth() const override { return m_width; }
        uint32_t GetHeight() const override { return m_height; }
        uint32_t GetColorCount() const override { return m_colorCount; }
        void* GetNativeSRV(int) const override { return nullptr; }
        void SetDebugName(std::string_view name) override { m_debugName = name; }
        std::string m_debugName; ///< 上位が付けた名前。
    private:
        uint32_t m_width; ///< レンダーターゲットの横幅（ピクセル）。
        uint32_t m_height; ///< レンダーターゲットの縦幅（ピクセル）。
        uint32_t m_colorCount; ///< カラー面の数。測定モード以外では常に 1。
        size_t& m_alive; ///< 生成元が持つ生存レンダーターゲット数。
    };
    class Texture final : public renderer::ITexture {
    public:
        Texture(uint32_t width, uint32_t height, uint32_t depth, size_t& count)
            : m_width(width), m_height(height), m_depth(depth), m_count(count) { ++m_count; }
        ~Texture() override { --m_count; }
        uint32_t GetWidth() const override { return m_width; }
        uint32_t GetHeight() const override { return m_height; }
        uint32_t GetDepth() const override { return m_depth; }
        void SetDebugName(std::string_view name) override { m_debugName = name; }
        std::string m_debugName; ///< 上位が付けた名前。
    private:
        uint32_t m_width; ///< テクスチャの横幅（テクセル）。
        uint32_t m_height; ///< テクスチャの縦幅（テクセル）。
        uint32_t m_depth; ///< テクスチャの奥行き（テクセル）。2D では 1。
        size_t& m_count; ///< 生成元が持つ生存テクスチャ数。
    };
    class Buffer final : public renderer::IBuffer {
    public:
        Buffer(const void* data, size_t size, uint32_t stride, size_t& count, uint32_t bindlessSrvIndex)
            : m_size(size), m_stride(stride), m_count(count), m_bytes(size), m_bindlessSrvIndex(bindlessSrvIndex)
        {
            ++m_count;
            if (data) {
                std::memcpy(m_bytes.data(), data, size);
            }
        }
        ~Buffer() override { --m_count; }
        /// @note 共有した内容は書き換えない。実際のバッファと同じく、続きを引き継いだ自分のコピーへ戻してから書く。
        void Update(const void* data, size_t size) override
        {
            const auto readable = Readable();
            if (!data || size > readable.size()) {
                return;
            }
            if (m_shared) {
                m_bytes.assign(readable.begin(), readable.end());
                m_shared.reset();
            }
            std::memcpy(m_bytes.data(), data, size);
        }
        bool CopyData(size_t offset, size_t size, void* output) const override
        {
            if (!output) {
                return false;
            }
            const auto readable = Readable();
            if (offset > readable.size() || size > readable.size() - offset) {
                return false;
            }

            std::memcpy(output, readable.data() + offset, size);
            return true;
        }
        /// @note 手放した後の CopyData は失敗する。CPU から見えない GPU メモリに置かれた実際のバッファと同じ。
        void ReleaseCpuCopy() override
        {
            m_bytes.clear();
            m_shared.reset();
        }
        void ShareCpuCopy(std::shared_ptr<const void> content) override
        {
            m_shared = std::move(content);
            m_bytes.clear();
        }
        size_t GetSize() const override { return m_size; }
        uint32_t GetStride() const override { return m_stride; }
        uint32_t GetBindlessSrvIndex() const override { return m_bindlessSrvIndex; }
        void SetDebugName(std::string_view name) override { m_debugName = name; }
        std::string m_debugName; ///< 上位が付けた名前。
    private:
        /// @return CPU から読める今の内容。手放した後は空。
        std::span<const uint8_t> Readable() const
        {
            return m_shared ? std::span<const uint8_t>(static_cast<const uint8_t*>(m_shared.get()), m_size) : std::span<const uint8_t>(m_bytes);
        }

        size_t m_size; ///< 全バッファの容量（バイト）。
        uint32_t m_stride; ///< 頂点 1 個あたりのバイト数。添字バッファでは 0。
        size_t& m_count; ///< 生成元が持つ生存頂点・添字バッファの合計数。
        std::vector<uint8_t> m_bytes; ///< 生成・更新時に受け取った転送内容。
        std::shared_ptr<const void> m_shared; ///< 作った側が持つ同じ内容。あれば m_bytes の代わりに読む。
        uint32_t m_bindlessSrvIndex; ///< シェーダーから読む SRV の添字。メッシュシェーダーに対応したふりをしている間だけ有効な値 (それ以外は INVALID_BINDLESS_INDEX)。
    };
    /// @return 新しい頂点・添字バッファに与える SRV の添字。メッシュレットの構築は SRV を持つバッファだけを使うので、メッシュシェーダー対応のときだけ番号を振る。
    uint32_t NextBufferSrvIndex() const
    {
        return m_supportMeshShaders ? static_cast<uint32_t>(m_buffersAlive) : renderer::INVALID_BINDLESS_INDEX;
    }
    class ConstantBuffer final : public renderer::IConstantBuffer {
    public:
        ConstantBuffer(size_t size, ResourceTrackingRenderer& device) : m_size(size), m_device(device)
        {
            ++m_device.m_constantsAlive;
            m_device.m_constantBytes[this].resize(size);
        }
        ~ConstantBuffer() override
        {
            --m_device.m_constantsAlive;
            m_device.m_constantBytes.erase(this);
        }
        void Update(const void* data, size_t size) override
        {
            if (data && size <= m_size) {
                std::memcpy(m_device.m_constantBytes[this].data(), data, size);
            }
        }
        size_t GetSize() const override { return m_size; }
    private:
        size_t m_size; ///< 定数バッファの容量（バイト）。
        ResourceTrackingRenderer& m_device; ///< 転送内容と生存件数を持つ生成元。バッファより長く生存する。
    };
    class Shader final : public renderer::IShader {
    public:
        Shader(std::string path, const renderer::ShaderDescriptor& descriptor, size_t& descriptorsShared, bool meshShader)
            : m_path(std::move(path)), m_descriptor(std::make_shared<const renderer::ShaderDescriptor>(descriptor)),
              m_descriptorsShared(descriptorsShared), m_meshShader(meshShader) {}
        const std::string& GetPath() const override { return m_path; }
        bool IsMeshShader() const override { return m_meshShader; }
        const renderer::ShaderDescriptor& GetDescriptor() const override { return *m_descriptor; }
        std::shared_ptr<const renderer::ShaderDescriptor> ShareDescriptor() const override
        {
            ++m_descriptorsShared;
            return m_descriptor;
        }
    private:
        std::string m_path; ///< シェーダー生成時に指定されたソースパス。
        std::shared_ptr<const renderer::ShaderDescriptor> m_descriptor; ///< このシェーダーが公開する不変の記述子。
        size_t& m_descriptorsShared; ///< 生成元が持つ記述子の取得回数。
        bool m_meshShader; ///< メッシュシェーダーとして振る舞うか。生成時の m_supportMeshShaders とパスで決まる。
    };
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void* data, size_t bytes, uint32_t stride) override
    {
        if (m_failVertexAfter == 0) {
            return {};
        }
        if (m_failVertexAfter > 0) {
            --m_failVertexAfter;
        }
        return std::make_unique<Buffer>(data, bytes, stride, m_buffersAlive, NextBufferSrvIndex());
    }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void* data, uint32_t count) override
    {
        if (m_failIndexAfter == 0) {
            return {};
        }
        if (m_failIndexAfter > 0) {
            --m_failIndexAfter;
        }
        return std::make_unique<Buffer>(data, count * sizeof(uint32_t), 0, m_buffersAlive, NextBufferSrvIndex());
    }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t bytes) override
    {
        if (m_failConstantAfter == 0) {
            return {};
        }
        if (m_failConstantAfter > 0) {
            --m_failConstantAfter;
        }
        return std::make_unique<ConstantBuffer>(bytes, *this);
    }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string& path) override
    {
        ++m_shadersCreated;
        if (!m_failShader.empty() && path == m_failShader) {
            return {};
        }
        const bool meshShader = m_supportMeshShaders && path.ends_with(".ms.hlsl");
        return std::make_unique<Shader>(path, m_shaderDescriptor, m_shaderDescriptorsShared, meshShader);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t width, uint32_t height) override
    {
        ++m_texturesCreated;
        return std::make_unique<Texture>(width, height, 1, m_texturesAlive);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t width, uint32_t height, uint32_t depth) override
    {
        if (!m_supportTexture3D) {
            return {};
        }
        ++m_texturesCreated;
        return std::make_unique<Texture>(width, height, depth, m_texturesAlive);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeDynamicTexture(uint32_t width, uint32_t height, renderer::DynamicTextureFormat) override
    {
        if (!m_supportDynamicTextures) {
            return {};
        }
        ++m_texturesCreated;
        return std::make_unique<Texture>(width, height, 1, m_texturesAlive);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromDataMips(const renderer::TextureMipData*, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget& target, uint32_t index, renderer::RenderTargetTextureKind kind) override
    {
        if (!m_supportRenderTargetTextures) {
            return {};
        }
        ++m_texturesCreated;
        auto texture = std::make_unique<Texture>(target.GetWidth(), target.GetHeight(), 1, m_texturesAlive);
        if (m_recordBindings) {
            m_textureSources[texture.get()] = {&target, kind == renderer::RenderTargetTextureKind::Depth ? DEPTH_SUB : index};
        }
        return texture;
    }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc& desc) override
    { return std::make_unique<Pipeline>(desc, m_pipelinesAlive); }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t width, uint32_t height, const renderer::RenderTargetDesc& desc) override
    {
        if (m_failTargetAfter == 0) {
            return {};
        }
        if (m_failTargetAfter > 0) {
            --m_failTargetAfter;
        }
        auto target = std::make_unique<Target>(width, height, m_measureAllocations ? desc.colorCount : 1u, m_targetsAlive);
        if (m_measureAllocations) {
            m_allocations.push_back({Allocation::Kind::RENDER_TARGET, width, height, 1, desc, target.get()});
        }
        return target;
    }
    std::unique_ptr<renderer::IResourceHeap> CreateNativeResourceHeap(const renderer::ResourceHeapDesc& desc) override
    {
        if (!m_measureAllocations) {
            return std::make_unique<renderer::NullResourceHeap>(desc);
        }
        auto heap = std::make_unique<Heap>(*this, desc);
        m_heaps.push_back({heap.get(), desc.sizeBytes, desc.kind, true});
        return heap;
    }
    std::unique_ptr<renderer::IRenderTarget> CreateNativePlacedRenderTarget(uint32_t width, uint32_t height, const renderer::RenderTargetDesc& desc,
                                                                            renderer::IResourceHeap& heap, uint64_t offset) override
    {
        if (!m_measureAllocations || !heap.BacksMemory()) {
            return CreateNativeRenderTarget(width, height, desc);
        }
        auto target = std::make_unique<Target>(width, height, desc.colorCount, m_targetsAlive);
        m_allocations.push_back({Allocation::Kind::RENDER_TARGET, width, height, 1, desc, target.get(), true, &heap, offset});
        return target;
    }
    /// @brief 実デバイスの GetResourceAllocationInfo の代わり。各面を 64 KiB の倍数へ切り上げて足す (D3D12 の最小の単位)。
    renderer::PlacedAllocationInfo QueryNativeRenderTargetAllocation(uint32_t width, uint32_t height, const renderer::RenderTargetDesc& desc) const override
    {
        if (!m_measureAllocations) {
            return {};
        }
        constexpr uint64_t UNIT = 64ull * 1024ull;
        const auto plane = [&](uint64_t bytesPerPixel) { return (static_cast<uint64_t>(width) * height * bytesPerPixel + UNIT - 1) / UNIT * UNIT; };
        uint64_t total = plane(renderer::BytesPerPixel(desc.format)) * desc.colorCount;
        if (desc.withDepth) {
            total += plane(desc.withStencil ? 8 : 4);
        }
        return {total, UNIT, renderer::ResourceHeapKind::ALL};
    }
    std::unique_ptr<renderer::ITexture> CreateNativePlacedComputeTexture(uint32_t width, uint32_t height, renderer::IResourceHeap& heap, uint64_t offset) override
    {
        if (!m_measureAllocations || !heap.BacksMemory()) {
            return CreateNativeComputeTexture(width, height);
        }
        ++m_texturesCreated;
        auto texture = std::make_unique<Texture>(width, height, 1, m_texturesAlive);
        m_allocations.push_back({Allocation::Kind::COMPUTE_TEXTURE_2D, width, height, 1, {}, texture.get(), true, &heap, offset});
        return texture;
    }
    renderer::PlacedAllocationInfo QueryNativeComputeTextureAllocation(uint32_t width, uint32_t height) const override
    {
        if (!m_measureAllocations) {
            return {};
        }
        constexpr uint64_t UNIT = 64ull * 1024ull;
        return {(static_cast<uint64_t>(width) * height * 8u + UNIT - 1) / UNIT * UNIT, UNIT, renderer::ResourceHeapKind::ALL};
    }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t width, uint32_t height) override
    {
        if (!m_measureAllocations) {
            return {};
        }
        ++m_texturesCreated;
        auto texture = std::make_unique<Texture>(width, height, 1, m_texturesAlive);
        m_allocations.push_back({Allocation::Kind::COMPUTE_TEXTURE_2D, width, height, 1, {}, texture.get()});
        return texture;
    }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture3D(uint32_t width, uint32_t height, uint32_t depth) override
    {
        if (!m_supportTexture3D) {
            return {};
        }
        ++m_texturesCreated;
        auto texture = std::make_unique<Texture>(width, height, depth, m_texturesAlive);
        if (m_measureAllocations) {
            m_allocations.push_back({Allocation::Kind::COMPUTE_TEXTURE_3D, width, height, depth, {}, texture.get()});
        }
        return texture;
    }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void* data, uint32_t count, uint32_t stride) override
    { return std::make_unique<StructuredBuffer>(data, count, stride, *this); }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void* data, uint32_t count, uint32_t stride) override
    { return std::make_unique<StructuredBuffer>(data, count, stride, *this); }
};
} // namespace fbzz::testkit
