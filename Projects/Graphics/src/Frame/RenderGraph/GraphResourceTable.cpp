/// @file    GraphResourceTable.cpp
/// @brief   描画グラフへ申告する資源と最終出力の表の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include <Graphics/Frame/RenderGraph/GraphResourceTable.hpp>
#include <Graphics/Frame/RenderGraph/GraphFingerprint.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/Resources/RenderResourceRegistry.hpp>

namespace fbzz::renderer {

void GraphResourceTable::Clear()
{
    // 前フレームの申告を捨てる。vector の容量は残るので、毎フレームの確保は起きない。
    m_entries.clear();
    m_outputs.clear();
}

void GraphResourceTable::DeclareTarget(GraphTargetId id, ResourceHandle<RenderTargetTag> handle, RenderGraphResourceDesc desc)
{
    // 描画先 (レンダーターゲット) を申告する。確保はせず、名前とハンドルの対応だけを預かる。
    // 実体は呼び出し側 (ビューの描画先など) が持つので、グラフの所有ではない印 (owned = false) を付ける。
    desc.owned = false;
    m_entries.push_back({ std::string(id.Name()), desc, handle, {} });
}

void GraphResourceTable::DeclareTexture(GraphTextureId id, ResourceHandle<TextureTag> handle, RenderGraphResourceDesc desc)
{
    // 読み書きできるテクスチャを、名前とハンドルの対応で申告する。
    m_entries.push_back({ std::string(id.Name()), desc, {}, handle });
}

void GraphResourceTable::DeclareTransientTarget(GraphTargetId id, RenderGraphResourceDesc desc)
{
    // グラフが所有する一時の描画先を申告する。実体 (ハンドル) は持たず、計画が置き場所を決めたあとに TransientResources が作る。
    desc.kind = RenderGraphResourceKind::RenderTarget;
    desc.owned = true;
    desc.transient = true;
    m_entries.push_back({ std::string(id.Name()), desc, {}, {} });
}

void GraphResourceTable::DeclareTransientTexture(GraphTextureId id, RenderGraphResourceDesc desc)
{
    // グラフが所有する一時の Compute 用テクスチャを申告する。形式は Compute 用の 2D テクスチャに固定 (RGBA16F)。
    desc.kind = RenderGraphResourceKind::Texture;
    desc.format = Format::RGBA16F;
    desc.colorCount = 1;
    desc.owned = true;
    desc.transient = true;
    m_entries.push_back({ std::string(id.Name()), desc, {}, {} });
}

void GraphResourceTable::DeclareBuffer(GraphBufferId id, ResourceHandle<BufferTag> handle, RenderGraphResourceDesc desc)
{
    // 通常のバッファ (GPU が読むデータの置き場) を申告する。種類はバッファに固定する。
    desc.kind = RenderGraphResourceKind::Buffer;
    desc.owned = false;
    m_entries.push_back({ std::string(id.Name()), desc, {}, {}, handle });
}

void GraphResourceTable::DeclareStructuredBuffer(GraphStructuredBufferId id, ResourceHandle<StructuredBufferTag> handle,
                                                 RenderGraphResourceDesc desc)
{
    // 構造化バッファ (同じ形の要素が並んだ GPU のバッファ) を申告する。種類は通常のバッファと同じ Buffer にする。
    desc.kind = RenderGraphResourceKind::Buffer;
    desc.owned = false;
    m_entries.push_back({ std::string(id.Name()), desc, {}, {}, {}, handle });
}

void GraphResourceTable::DeclareAccelerationStructure(GraphAccelId id, ResourceHandle<AccelerationStructureTag> handle,
                                                      RenderGraphResourceDesc desc)
{
    // レイトレーシング用の加速構造 (光線と物の当たりを高速に調べる空間の索引) を申告する。使い回し (エイリアス) は禁止する。
    desc.kind = RenderGraphResourceKind::AccelerationStructure;
    desc.allowAliasing = false;
    desc.owned = false;
    m_entries.push_back({ std::string(id.Name()), desc, {}, {}, {}, {}, handle });
}

void GraphResourceTable::SetOutputNames(std::initializer_list<std::string_view> outputs)
{
    // グラフの最終出力 (最後に必要となる資源) の名前を設定する。出力へ繋がらないパスは、カリング (実行しないこと) の対象になる。
    m_outputs.clear();
    for (const std::string_view output : outputs) {
        m_outputs.emplace_back(output);
    }
}

void GraphResourceTable::BindTo(RenderResourceRegistry& registry) const
{
    // 申告された資源の名前を、パスが ID から実体を取り出せる登録簿へ登録する。
    // 登録簿はこのフレームの申告から «導かれる» もの。毎フレーム空にしてから作り直し、別に持ち回らない。
    // 申告は ID の名前で覚えているので、有効なハンドルの種別に合わせて ID を作り直して登録する (申告した種別のハンドルだけが有効)。
    registry.Clear();
    for (const auto& entry : m_entries) {
        if (entry.target.IsValid()) {
            registry.BindTarget(GraphTargetId(entry.name), entry.target);
        }
        if (entry.texture.IsValid()) {
            registry.BindTexture(GraphTextureId(entry.name), entry.texture);
        }
        if (entry.buffer.IsValid()) {
            registry.BindBuffer(GraphBufferId(entry.name), entry.buffer);
        }
        if (entry.structuredBuffer.IsValid()) {
            registry.BindStructuredBuffer(GraphStructuredBufferId(entry.name), entry.structuredBuffer);
        }
        if (entry.accelerationStructure.IsValid()) {
            registry.BindAccelerationStructure(GraphAccelId(entry.name), entry.accelerationStructure);
        }
    }
}

void GraphResourceTable::MixInto(GraphFingerprint& fingerprint) const
{
    // 資源の名前と記述 (寸法など)、最終出力を計画の鍵へ混ぜる。
    // 寸法を混ぜるのは、パスの依存が同じでも、ビューの大きさが変わったあとは古い寸法の実体を使い回せないため。
    for (const auto& entry : m_entries) {
        fingerprint.MixResource(entry.name, entry.desc);
    }
    for (const auto& output : m_outputs) {
        fingerprint.MixOutput(output);
    }
}

void GraphResourceTable::DeclareInto(RenderGraphDeclaration& declaration) const
{
    // 資源の記述と最終出力を、グラフの宣言へ書く。計画 (依存の解析) はこの宣言を読む。
    for (const auto& entry : m_entries) {
        declaration.DeclareResource(entry.name, entry.desc);
    }
    for (const auto& output : m_outputs) {
        declaration.AddOutput(output);
    }
}

} // namespace fbzz::renderer
