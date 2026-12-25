/// @file    RenderTargetStore.cpp
/// @brief   RenderTargetStore の実装: 描画先・キューブマップ・計算テクスチャ・動的テクスチャの生成と、色・深度のテクスチャの引き当て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 色・深度の SRV ラッパーはテクスチャのプールへ登録し、登録簿の色・深度の表 (Key(描画先) で引く) へ控える。
#include <Graphics/RHI/Resources/RenderTargetStore.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/TextureStore.hpp>
#include "../Commands/RenderThreadBoundary.hpp"
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>
#include <cstdint>
#include <utility>
#include <vector>

namespace fbzz::renderer {

// レンダーターゲット (描画結果の書き込み先となる画像) を作る窓口を、リソース管理に結び付ける。
RenderTargetStore::RenderTargetStore(ResourceManager& manager)
    : m_registry(manager)
{
}

// 色の枚数だけを指定してレンダーターゲットを作る簡易版。
// 色の形式は RGBA16F (16 ビット浮動小数。HDR の明るさを表せて、32 ビットより帯域が半分で済む)、深度付きで作る。
ResourceHandle<RenderTargetTag> RenderTargetStore::Create(uint32_t width, uint32_t height, uint32_t colorCount,
                                                                    Where where)
{
    return Create(width, height, RenderTargetDesc{ colorCount, Format::RGBA16F, true }, where);
}

// 指定サイズ・設定でレンダーターゲットを作り、色テクスチャと深度テクスチャを後から読めるよう登録して、ハンドルを返す。
// 描画 API 側の実体 → 色ごとの読み取り用テクスチャ (SRV) → 深度の読み取り用 → 登録簿の順に作る。失敗時は null ハンドル。
ResourceHandle<RenderTargetTag> RenderTargetStore::Create(uint32_t width, uint32_t height,
                                                                    const RenderTargetDesc& desc,
                                                                    Where where)
{
    // 描画 API に、描画先の実体 (GPU メモリ上の画像) を作らせる。失敗したらここで終わる。
    auto rt = m_registry.m_renderer.CreateNativeRenderTarget(width, height, desc);
    if (!rt) {
        return ResourceHandle<RenderTargetTag>::Null();
    }
    return Register(std::move(rt), desc, true, where);
}

// 作れた描画先の色・深度の SRV を作って登録簿へ載せる。Create と CreatePlaced が共有する。
ResourceHandle<RenderTargetTag> RenderTargetStore::Register(std::unique_ptr<IRenderTarget> rt,
                                                            const RenderTargetDesc& desc, bool countsMemory, Where where)
{
    const uint32_t colorCount = desc.colorCount;
    // 色ごとに、後続のパスがシェーダーから読めるテクスチャ (SRV: シェーダーが読む用の見え方) を作って登録する。
    std::vector<ResourceHandle<TextureTag>> colors;
    colors.reserve(colorCount);
    for (uint32_t i = 0; i < colorCount; ++i) {
        auto colorTexture = m_registry.m_renderer.CreateNativeTextureFromRenderTarget(
            *rt,
            i,
            RenderTargetTextureKind::Color);
        // メモリ使用量を見積もって登録する。これは診断用の集計で、実際の確保には影響しない。
        const std::size_t colorBytes = (colorTexture && countsMemory) ? TextureStore::EstimateBytes(*colorTexture) : 0;
        colors.push_back(m_registry.m_textures.Insert(std::move(colorTexture), colorBytes,
                                           "RenderTargetColorTexture", where.file_name(), static_cast<int>(where.line())));
    }

    // 深度つきの場合だけ、深度を読み取る用のテクスチャも作る。
    // 深度を持たない RT では SRV も作らない。GetDepthTexture は無効ハンドルを返し、
    // 束縛しようとした側で «読めない» ことが分かる。
    ResourceHandle<TextureTag> depth = ResourceHandle<TextureTag>::Null();
    if (desc.withDepth) {
        auto depthTexture = m_registry.m_renderer.CreateNativeTextureFromRenderTarget(
            *rt,
            0,
            RenderTargetTextureKind::Depth);
        const std::size_t depthBytes = (depthTexture && countsMemory) ? TextureStore::EstimateBytes(*depthTexture) : 0;
        depth = m_registry.m_textures.Insert(std::move(depthTexture), depthBytes,
                                  "RenderTargetDepthTexture", where.file_name(), static_cast<int>(where.line()));
    }

    // 0 バイトとして登録: RT のメモリは上で登録した色/深度テクスチャ側に計上済みで、
    // ここでも数えると同じ実体を二重に積む。
    // 実体の登録。RT 自体のメモリは上の色/深度テクスチャ側に計上済みで、ここでも数えると同じ実体を二重に積むので 0 バイトとして登録する。
    ResourceHandle<RenderTargetTag> handle =
        m_registry.m_renderTargets.Insert(std::move(rt), 0, "RenderTarget", where.file_name(), static_cast<int>(where.line()));
    // 登録簿の表に、この RT の色テクスチャ一覧と深度テクスチャを記録する。GetColorTexture / GetDepthTexture が後で引く。
    const uint64_t key = ResourceRegistry::Key(handle);
    m_registry.m_renderTargetColors[key] = std::move(colors);
    m_registry.m_renderTargetDepths[key] = depth;
    return handle;
}

// 資源を置くヒープを作る。
std::unique_ptr<IResourceHeap> RenderTargetStore::CreateHeap(const ResourceHeapDesc& desc)
{
    return m_registry.m_renderer.CreateNativeResourceHeap(desc);
}

// ヒープを手放す。実体の解放が描画スレッドの遅延解放の列へ触れるので、同期して描画スレッドで行う。
void RenderTargetStore::ReleaseHeap(std::unique_ptr<IResourceHeap>& heap)
{
    if (!heap) {
        return;
    }
    m_registry.m_renderer.ExecuteResourceOperation([&heap] { heap.reset(); });
}

// ヒープの offset へ描画先を置く。色・深度の SRV や登録簿への載せ方は Create と同じ。
ResourceHandle<RenderTargetTag> RenderTargetStore::CreatePlaced(uint32_t width, uint32_t height,
                                                                const RenderTargetDesc& desc, IResourceHeap& heap,
                                                                uint64_t offset, Where where)
{
    auto rt = m_registry.m_renderer.CreateNativePlacedRenderTarget(width, height, desc, heap, offset);
    if (!rt) {
        return ResourceHandle<RenderTargetTag>::Null();
    }
    // ヒープを持たないバックエンドは通常の確保に倒れる。そのときだけ診断の使用量へ数える (実体が本当に確保されるため)。
    return Register(std::move(rt), desc, !heap.BacksMemory(), where);
}

// ヒープの offset へ GPU が書く 2D テクスチャを置く。
ResourceHandle<TextureTag> RenderTargetStore::CreatePlacedComputeTexture(uint32_t width, uint32_t height,
                                                                         IResourceHeap& heap, uint64_t offset, Where where)
{
    auto texture = m_registry.m_renderer.CreateNativePlacedComputeTexture(width, height, heap, offset);
    // ヒープへ置いたものはメモリをヒープ側で数える。ヒープを持たないバックエンドの通常の確保だけ、診断へ RGBA16F 相当を数える。
    const std::size_t bytes = heap.BacksMemory() ? 0 : static_cast<std::size_t>(width) * height * 8u;
    return m_registry.m_textures.Insert(std::move(texture), bytes, "PlacedComputeTexture", where.file_name(),
                                        static_cast<int>(where.line()));
}

// 描画先をヒープへ置くのに要る大きさ・位置の単位を問い合わせる。
PlacedAllocationInfo RenderTargetStore::QueryRenderTargetAllocation(uint32_t width, uint32_t height,
                                                                    const RenderTargetDesc& desc) const
{
    return m_registry.m_renderer.QueryNativeRenderTargetAllocation(width, height, desc);
}

// GPU が書く 2D テクスチャをヒープへ置くのに要る大きさ・位置の単位を問い合わせる。
PlacedAllocationInfo RenderTargetStore::QueryComputeTextureAllocation(uint32_t width, uint32_t height) const
{
    return m_registry.m_renderer.QueryNativeComputeTextureAllocation(width, height);
}

// キューブマップ (立方体の 6 面を持つ画像。空の反射などに使う) を描画先として作る。
// mipCount はミップ (縮小画像の連なり) の段数。
ResourceHandle<RenderTargetTag> RenderTargetStore::CreateCubemap(uint32_t size, uint32_t mipCount,
                                                                           Where where)
{
    // 描画 API に、6 面のレンダーターゲットを作らせる。失敗したらここで終わる。
    auto rt = m_registry.m_renderer.CreateNativeCubemapRenderTarget(size, mipCount);
    if (!rt) {
        return ResourceHandle<RenderTargetTag>::Null();
    }

    // Cube の色 SRV は通常 RT と同じ解放経路で管理し、face 描画用の内部 depth は backend が所有する。
    // 内部 depth は公開 SRV として登録しないため、GetDepthTexture は無効ハンドルを返す。
    std::vector<ResourceHandle<TextureTag>> colors;
    // 6 面をまとめて 1 つのテクスチャとして読めるようにして登録する。
    if (auto cubeTex = m_registry.m_renderer.CreateNativeCubeTextureFromRenderTarget(*rt)) {
        // 6 面ぶん。GetWidth/GetHeight は 1 面の寸法しか返さない。
        const std::size_t cubeBytes = TextureStore::EstimateBytes(*cubeTex) * 6u;
        colors.push_back(m_registry.m_textures.Insert(std::move(cubeTex), cubeBytes,
                                           "CubemapRenderTargetTexture", where.file_name(), static_cast<int>(where.line())));
    }

    ResourceHandle<RenderTargetTag> handle =
        m_registry.m_renderTargets.Insert(std::move(rt), 0, "CubemapRenderTarget", where.file_name(), static_cast<int>(where.line()));
    // 色テクスチャの一覧を登録簿に記録する。深度は公開しないので記録しない。
    m_registry.m_renderTargetColors[ResourceRegistry::Key(handle)] = std::move(colors);
    return handle;
}

// 計算シェーダーが書き込めるテクスチャ (UAV: 書き込み可能な見え方) を作る。形式は RGBA16F で、1 画素 8 バイトとして使用量を見積もる。
ResourceHandle<TextureTag> RenderTargetStore::CreateComputeTexture(uint32_t width, uint32_t height, Where where)
{
    return m_registry.m_textures.Insert(m_registry.m_renderer.CreateNativeComputeTexture(width, height),
                             // RGBA16F
                             static_cast<std::size_t>(width) * height * 8u,
                             "ComputeTexture", where.file_name(), static_cast<int>(where.line()));
}

// 計算シェーダーが書き込める 3D テクスチャ (煙や流体のような体積データ用) を作る。
// 描画 API が対応していなければ警告を出して null ハンドルを返す。
ResourceHandle<TextureTag> RenderTargetStore::CreateComputeTexture3D(
    uint32_t width, uint32_t height, uint32_t depth, Where where)
{
    auto texture = m_registry.m_renderer.CreateNativeComputeTexture3D(width, height, depth);
    if (!texture) {
        FBZZ_LOG_WARN("CreateComputeTexture3D: backend does not support 3D compute textures (%ux%ux%u)",
                      width, height, depth);
        return ResourceHandle<TextureTag>::Null();
    }
    // RGBA16F
    const std::size_t bytes = TextureStore::EstimateBytes(*texture, 8u);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "ComputeTexture3D", where.file_name(), static_cast<int>(where.line()));
}

/// @brief CPU から内容を更新できるテクスチャ (文字のアトラスなど) を作る。形式は R8 (1 画素 1 バイト) か 4 バイト形式。中身は 0。
/// @note 積んだ命令の実行を待たずに作れる。登録簿は描画スレッドも引くので、載せる間だけは止まっているのを待つ。
ResourceHandle<TextureTag> RenderTargetStore::CreateDynamicTexture(
    uint32_t width, uint32_t height, DynamicTextureFormat format, Where where)
{
    auto texture = m_registry.m_renderer.CreateNativeDynamicTexture(width, height, format);
    if (!texture) {
        FBZZ_LOG_WARN("CreateDynamicTexture: backend does not support dynamic textures (%ux%u)", width, height);
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = TextureStore::EstimateBytes(*texture, format == DynamicTextureFormat::R8 ? 1u : 4u);
    ITexture& created = *texture;
    ResourceHandle<TextureTag> handle;
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        handle = m_registry.m_textures.Insert(std::move(texture), bytes, "DynamicTexture", where.file_name(), static_cast<int>(where.line()));
    });
    // 0 を書く命令は実体を借りる。登録した後なら、解放は命令の後ろへ回るので、命令より先に実体が消えない。
    if (!created.ClearDynamicContents()) {
        FBZZ_LOG_ERROR("CreateDynamicTexture: failed to clear the new texture (%ux%u)", width, height);
    }
    return handle;
}

// レンダーターゲットの index 番目の色を、シェーダーから読むためのテクスチャとして返す。登録がなければ null ハンドル。
ResourceHandle<TextureTag> RenderTargetStore::GetColorTexture(ResourceHandle<RenderTargetTag> rt, uint32_t index) const
{
    auto it = m_registry.m_renderTargetColors.find(ResourceRegistry::Key(rt));
    if (it == m_registry.m_renderTargetColors.end()) {
        return ResourceHandle<TextureTag>::Null();
    }
    if (index >= it->second.size()) {
        return ResourceHandle<TextureTag>::Null();
    }
    return it->second[index];
}

// レンダーターゲットの深度を、シェーダーから読むためのテクスチャとして返す。深度なしなら null ハンドル。
ResourceHandle<TextureTag> RenderTargetStore::GetDepthTexture(ResourceHandle<RenderTargetTag> rt) const
{
    auto it = m_registry.m_renderTargetDepths.find(ResourceRegistry::Key(rt));
    if (it == m_registry.m_renderTargetDepths.end()) {
        return ResourceHandle<TextureTag>::Null();
    }
    return it->second;
}

// キューブマップ用レンダーターゲットを、シェーダーから読むためのキューブテクスチャとして返す。
ResourceHandle<TextureTag> RenderTargetStore::GetCubemapTexture(ResourceHandle<RenderTargetTag> rt) const
{
    // キューブ SRV は index 0 のカラーテクスチャとして登録してある。
    return GetColorTexture(rt, 0);
}

} // namespace fbzz::renderer
