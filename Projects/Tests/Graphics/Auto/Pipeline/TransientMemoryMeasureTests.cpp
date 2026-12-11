/// @file    TransientMemoryMeasureTests.cpp
/// @brief   1 ビューの中間資源の確保量・寿命の区間でオフセット詰めしたときのピーク・1 フレームの遷移の数を、GPU なしで測って出力する。
/// @author  Hasegawa Jin
/// @date    2026-12-11
///
/// @note 設計メモ Design-TransientBarriers.md §2 の T0 (計測)。実装 (T2〜T4) の前に、どれだけ浮くかを数字で決めるための測定テスト。
/// @note 実際の RenderResources::PrepareView・BuildViewPipeline・RenderPipeline::Execute を偽の描画器 (ResourceTrackingRenderer) の上で動かし、
/// @note       確保の要求と束縛の呼び出しを偽の描画器に記録させる。大きさは確保の要求から求めるので、寸法や形式の対応表をこのファイルに持たない。
/// @note 寿命は既存の寿命解析 (RenderGraphPlanner::AnalyzeLifetimes) の結果 (RenderPipeline::LastReport().lifetimes) と、構成テキスト (LastPlanDescription) から読む。
/// @note 時間は測らない。数値は printf と RecordProperty に出し、検証するのは «求め方が矛盾しないこと» だけ (下限 <= 詰めた結果 <= 合計)。
/// @note テスト専用の公開関数やスイッチは製品コードへ足していない。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace r = fbzz::renderer;
namespace tk = fbzz::testkit;

constexpr uint32_t SCREEN_WIDTH = 1920; ///< 代表的な設定の描画解像度 (幅)。
constexpr uint32_t SCREEN_HEIGHT = 1080; ///< 代表的な設定の描画解像度 (高さ)。
constexpr uint32_t SCENE_VIEW_WIDTH = 1280; ///< Scene View の描画解像度 (幅)。Game View より小さいのが普通。
constexpr uint32_t SCENE_VIEW_HEIGHT = 720; ///< Scene View の描画解像度 (高さ)。
constexpr double BYTES_PER_MIB = 1024.0 * 1024.0; ///< 1 MiB のバイト数。
constexpr uint32_t COMPUTE_TEXEL_BYTES = 8; ///< Compute 用テクスチャ (RGBA16F) の 1 テクセルのバイト数。DX12 の CreateComputeTexture と同じ。
constexpr uint32_t DEPTH_BYTES = 4; ///< 深度面 (D32) の 1 画素のバイト数。
constexpr uint32_t DEPTH_STENCIL_BYTES = 8; ///< 深度とステンシル (D32 + S8、パディング込み) の 1 画素のバイト数。
constexpr uint64_t PLACEMENT_ALIGNMENT = 64 * 1024; ///< 配置リソースの大きさと位置を揃える単位 [byte]。D3D12 の既定の配置アラインメント。

/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createplacedresource ID3D12Device::CreatePlacedResource
/// @see https://www.gdcvault.com/play/1024612/FrameGraph-Extensible-Rendering-Architecture-in FrameGraph: Extensible Rendering Architecture in Frostbite (GDC 2017) の Transient Resources

/// @brief 描画の品質の組。既定は RenderSettings の初期値、高品質は画面空間の効果をできるだけ有効にしたもの。
enum class Quality { DEFAULT, HIGH };

/// @brief 品質の組の表示名。
const char* QualityName(Quality quality)
{
    return quality == Quality::HIGH ? "high" : "default";
}

/// @brief 品質の組に合わせた描画設定を作る。
r::RenderSettings MakeSettings(Quality quality)
{
    // 既定は RenderSettings の初期値のまま。高品質は Deferred・TAA・SSR・モーションブラー・体積光・フロクセル霧・接触影・ブルーム・自動露出を有効にする。
    r::RenderSettings settings;
    if (quality == Quality::HIGH) {
        settings.plan.pipeline = r::RenderingPipeline::Deferred;
        settings.taa.enabled = true;
        settings.postProcess.fxaaEnabled = false;
        settings.gtao.enabled = true;
        settings.postProcess.ambientOcclusion.enabled = false;
        settings.ssr.enabled = true;
        settings.motionBlur.enabled = true;
        settings.volumetricLight.enabled = true;
        settings.froxelFog.enabled = true;
        settings.contactShadow.enabled = true;
        settings.postProcess.bloom.enabled = true;
        settings.autoExposure.enabled = true;
    }
    return settings;
}

/// @brief 偽の描画器が記録した確保 1 件のバイト数。実描画器の確保と同じ式 (色 + 深度) で求める。
uint64_t AllocationBytes(const tk::ResourceTrackingRenderer::Allocation& allocation)
{
    using Kind = tk::ResourceTrackingRenderer::Allocation::Kind;
    const uint64_t pixels = static_cast<uint64_t>(allocation.width) * allocation.height;
    if (allocation.kind == Kind::COMPUTE_TEXTURE_2D) {
        return pixels * COMPUTE_TEXEL_BYTES;
    }
    if (allocation.kind == Kind::COMPUTE_TEXTURE_3D) {
        return pixels * allocation.depth * COMPUTE_TEXEL_BYTES;
    }
    const auto& desc = allocation.desc;
    uint64_t perPixel = static_cast<uint64_t>(desc.colorCount) * r::BytesPerPixel(desc.format);
    if (desc.withDepth) {
        perPixel += desc.withStencil ? DEPTH_STENCIL_BYTES : DEPTH_BYTES;
    }
    return pixels * perPixel;
}

/// @brief グラフの資源宣言から求めたバイト数。宣言と実体の大きさが食い違っていないかを見るのに使う。
uint64_t DescriptionBytes(const r::RenderGraphResourceDesc& desc)
{
    const uint64_t pixels = static_cast<uint64_t>(desc.width) * desc.height;
    if (desc.kind == r::RenderGraphResourceKind::RenderTarget) {
        uint64_t perPixel = static_cast<uint64_t>(desc.colorCount) * r::BytesPerPixel(desc.format);
        perPixel += desc.withDepth ? DEPTH_BYTES : 0;
        return pixels * perPixel;
    }
    if (desc.kind == r::RenderGraphResourceKind::Texture) {
        return pixels * r::BytesPerPixel(desc.format);
    }
    return desc.kind == r::RenderGraphResourceKind::Buffer ? desc.byteSize : 0;
}

/// @brief 確保の形を 1 行の文字列にする。同じ形かの判定にも使う。
std::string DescribeAllocation(const tk::ResourceTrackingRenderer::Allocation& allocation)
{
    using Kind = tk::ResourceTrackingRenderer::Allocation::Kind;
    std::ostringstream text;
    text << allocation.width << 'x' << allocation.height;
    if (allocation.kind == Kind::COMPUTE_TEXTURE_3D) {
        text << 'x' << allocation.depth << " 3D RGBA16F";
    } else if (allocation.kind == Kind::COMPUTE_TEXTURE_2D) {
        text << " tex RGBA16F";
    } else {
        text << " RT c" << allocation.desc.colorCount << ' ' << r::RenderGraphPlanner::DescribeFormat(allocation.desc.format);
        if (allocation.desc.withDepth) {
            text << (allocation.desc.withStencil ? " +DS" : " +D");
        }
    }
    return text.str();
}

/// @brief 寿命を持つ確保 1 件。区間の詰め込みの入力になる。
struct Block {
    std::string name; ///< 資源の名前 (RenderViewResources 側のメンバー名)。
    int first = 0; ///< 使い始めのパス (実行順内の位置)。
    int last = 0; ///< 使い終わりのパス (実行順内の位置)。
    uint64_t bytes = 0; ///< 大きさ [byte]。64KiB 単位へ切り上げ済み。
    std::string shape; ///< 形。今の方式 (形が同じものだけ共有) の判定に使う。
};

/// @brief 2 つの確保の寿命が 1 つでも同じパスで重なるか。
bool Overlaps(const Block& a, const Block& b)
{
    return a.first <= b.last && b.first <= a.last;
}

/// @brief 配置の単位 (64KiB) へ切り上げる。
uint64_t AlignUp(uint64_t value)
{
    return (value + PLACEMENT_ALIGNMENT - 1) / PLACEMENT_ALIGNMENT * PLACEMENT_ALIGNMENT;
}

/// @brief 全部を別々に確保したときの合計。
uint64_t SumBytes(const std::vector<Block>& blocks)
{
    uint64_t total = 0;
    for (const auto& block : blocks) {
        total += block.bytes;
    }
    return total;
}

/// @brief どの時点でも同時に生きている確保の合計の最大値。どんな詰め方でもこれより小さくはできない下限。
uint64_t LiveLowerBound(const std::vector<Block>& blocks)
{
    int lastPass = 0;
    for (const auto& block : blocks) {
        lastPass = (std::max)(lastPass, block.last);
    }
    uint64_t peak = 0;
    for (int pass = 0; pass <= lastPass; ++pass) {
        uint64_t live = 0;
        for (const auto& block : blocks) {
            live += (block.first <= pass && pass <= block.last) ? block.bytes : 0;
        }
        peak = (std::max)(peak, live);
    }
    return peak;
}

/// @brief 今の方式 (AnalyzeLifetimes の alias グループと同じ規則) で共有したときの合計。形が完全に同じで寿命が重ならないものだけが 1 つのグループへ入る。
uint64_t SameShapeSharing(std::vector<Block> blocks)
{
    // 使い始めの早い順 (同じなら名前順) に並べ、空いている同形のグループがあればそこへ相乗りする。AnalyzeLifetimes と同じ順序。
    std::sort(blocks.begin(), blocks.end(), [](const Block& a, const Block& b) {
        return a.first != b.first ? a.first < b.first : a.name < b.name;
    });
    struct Group {
        int last = 0; ///< グループで最後に使うパス。
        std::string shape; ///< グループの形。
        uint64_t bytes = 0; ///< グループの実体の大きさ。
    };
    std::vector<Group> groups;
    for (const auto& block : blocks) {
        const auto found = std::find_if(groups.begin(), groups.end(), [&](const Group& group) {
            return group.last < block.first && group.shape == block.shape;
        });
        if (found == groups.end()) {
            groups.push_back({block.last, block.shape, block.bytes});
        } else {
            found->last = block.last;
        }
    }
    uint64_t total = 0;
    for (const auto& group : groups) {
        total += group.bytes;
    }
    return total;
}

/// @brief オフセット詰めの結果。
struct PackResult {
    uint64_t heapSize = 0; ///< ヒープの大きさ [byte]。
    size_t aliasingBarriers = 0; ///< 先に使い終わった別の資源とメモリを共有する資源の数。従来のバリア方式では、その最初の使用の前に aliasing barrier が 1 本ずつ要る。
};

/// @brief 配置の結果から、メモリを共有する (先に使い終わった別の資源と領域が重なる) 資源の数を数える。
size_t CountAliasingBarriers(const std::vector<Block>& blocks, const std::vector<uint64_t>& offsets)
{
    size_t count = 0;
    for (size_t index = 0; index < blocks.size(); ++index) {
        for (size_t other = 0; other < blocks.size(); ++other) {
            const bool earlier = blocks[other].last < blocks[index].first;
            const bool sharesMemory = offsets[other] < offsets[index] + blocks[index].bytes
                && offsets[index] < offsets[other] + blocks[other].bytes;
            if (earlier && sharesMemory) {
                ++count;
                break;
            }
        }
    }
    return count;
}

/// @brief 寿命の区間でオフセット詰めしたときのヒープの大きさ。形が違っても寿命が重ならなければ同じ領域を使う。
/// @note 大きい順に並べ、寿命が重なる既配置のブロックを避けた最も低い空き位置へ置く貪欲法 (区間グラフの彩色)。
PackResult PackOffsets(const std::vector<Block>& blocks)
{
    std::vector<size_t> order(blocks.size());
    for (size_t index = 0; index < order.size(); ++index) {
        order[index] = index;
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return blocks[a].bytes != blocks[b].bytes ? blocks[a].bytes > blocks[b].bytes : blocks[a].first < blocks[b].first;
    });
    std::vector<uint64_t> offsets(blocks.size(), 0);
    std::vector<size_t> placed;
    uint64_t heapSize = 0;
    for (const size_t index : order) {
        // 寿命が重なる既配置のブロックが使っている範囲を、位置の低い順に集める。
        std::vector<std::pair<uint64_t, uint64_t>> busy;
        for (const size_t other : placed) {
            if (Overlaps(blocks[index], blocks[other])) {
                busy.emplace_back(offsets[other], offsets[other] + blocks[other].bytes);
            }
        }
        std::sort(busy.begin(), busy.end());
        // 下から順に見て、大きさが収まる最初の隙間を選ぶ。
        uint64_t cursor = 0;
        for (const auto& range : busy) {
            if (range.first >= cursor + blocks[index].bytes) {
                break;
            }
            cursor = (std::max)(cursor, range.second);
        }
        offsets[index] = cursor;
        placed.push_back(index);
        heapSize = (std::max)(heapSize, cursor + blocks[index].bytes);
    }
    return {heapSize, CountAliasingBarriers(blocks, offsets)};
}

/// @brief ビューの確保の記録 1 行。RenderViewResources が握る資源 1 つ。
struct InventoryRow {
    std::string label; ///< RenderViewResources 側のメンバー名。
    std::string graphName; ///< グラフ上の論理名。グラフへ宣言していなければ空。
    std::string shape; ///< 確保の形。未確保なら「未確保」。
    double areaRatio = -1.0; ///< ビューの描画解像度に対する面積の比。3D は -1。
    uint64_t bytes = 0; ///< 確保したバイト数。未確保は 0。
    int first = -1; ///< 使い始めのパス (実行順内の位置)。不明は -1。
    int last = -1; ///< 使い終わりのパス。不明は -1。
    std::string intervalSource; ///< 区間の出どころ。「グラフ」「パス名から推定」「今フレーム未使用」。
    bool crossFrame = false; ///< フレームをまたいで中身を持ち越すか (履歴・キャッシュ・持ち越しの状態)。
    bool declared = false; ///< 今フレームの計画にグラフ上の論理資源として載っているか。
    bool doubleManaged = false; ///< グラフへ transient として申告しているのに、実体は RenderViewResources が持っているか (二重管理)。計画に載らない資源は ViewPipeline.cpp の申告を読んだ前提で判定する。
    bool sizeMatchesGraph = true; ///< 宣言から求めたバイト数が実体と一致するか。宣言が無ければ true。
};

/// @brief 資源 1 つの登録に添える補足。
struct InventoryOptions {
    bool crossFrame = false; ///< フレームをまたいで中身を持ち越すか。
    std::vector<std::string> usedBy; ///< グラフへ宣言していない資源を使うパスの名前。区間の推定に使う。
    bool declaredNonTransient = false; ///< ViewPipeline.cpp が transient=false で申告しているか (GBuffer など)。今フレームの計画に載らない資源の二重管理の判定に使う。
};

/// @brief 構成テキスト (RenderGraphPlanner::Describe の出力) から、実行順のパス名を取り出す。
std::vector<std::string> ParsePassNames(const std::string& description)
{
    std::vector<std::string> names;
    std::istringstream stream(description);
    std::string line;
    while (std::getline(stream, line)) {
        if (line.rfind("pass ", 0) != 0) {
            continue;
        }
        const auto space = line.find(' ', 5);
        if (space != std::string::npos) {
            names.push_back(line.substr(space + 1));
        }
    }
    return names;
}

/// @brief ビューが握る資源を 1 つずつ登録して、確保の記録・グラフの寿命と突き合わせた一覧を作る。
class ViewInventory {
public:
    /// @param[in] device 確保の記録を持つ偽の描画器。
    /// @param[in] resources 資源の実体を引く管理者。
    /// @param[in] width ビューの描画解像度 (幅)。
    /// @param[in] height ビューの描画解像度 (高さ)。
    ViewInventory(const tk::ResourceTrackingRenderer& device, r::ResourceManager& resources, uint32_t width, uint32_t height)
        : m_device(device), m_resources(resources), m_pixels(static_cast<double>(width) * height) {}

    /// @brief グラフの寿命とパス名の並びを渡す。登録より前に呼ぶ。
    void SetPlan(const std::vector<r::RenderGraphResourceLifetime>& lifetimes, const std::vector<std::string>& passNames)
    {
        m_lifetimes = lifetimes;
        m_passNames = passNames;
    }

    /// @brief 描画先 1 つを登録する。
    void AddTarget(std::string_view label, std::string_view graphName, r::ResourceHandle<r::RenderTargetTag> handle,
        const InventoryOptions& options = {})
    {
        AddRow(label, graphName, handle.IsValid() ? m_resources.Get(handle) : nullptr, options);
    }

    /// @brief Compute 用テクスチャ 1 つを登録する。
    void AddTexture(std::string_view label, std::string_view graphName, r::ResourceHandle<r::TextureTag> handle,
        const InventoryOptions& options = {})
    {
        AddRow(label, graphName, handle.IsValid() ? m_resources.Get(handle) : nullptr, options);
    }

    /// @brief 取り出した一覧。
    [[nodiscard]] const std::vector<InventoryRow>& Rows() const { return m_rows; }

private:
    /// @brief 実体のアドレスから、最後に作られた確保の記録を探す。
    const tk::ResourceTrackingRenderer::Allocation* FindAllocation(const void* native) const
    {
        for (auto it = m_device.m_allocations.rbegin(); it != m_device.m_allocations.rend(); ++it) {
            if (it->native == native) {
                return &*it;
            }
        }
        return nullptr;
    }

    /// @brief パス名の並びでの位置。無ければ -1。
    int PassPosition(const std::string& name) const
    {
        const auto found = std::find(m_passNames.begin(), m_passNames.end(), name);
        return found == m_passNames.end() ? -1 : static_cast<int>(found - m_passNames.begin());
    }

    /// @brief 区間を決める。グラフに宣言があればその寿命を、無ければ使うパス名から推定する。
    void ResolveInterval(InventoryRow& row, const InventoryOptions& options) const
    {
        const auto declared = std::find_if(m_lifetimes.begin(), m_lifetimes.end(),
            [&](const r::RenderGraphResourceLifetime& lifetime) { return !row.graphName.empty() && lifetime.name == row.graphName; });
        if (declared != m_lifetimes.end()) {
            row.first = declared->firstPass;
            row.last = declared->lastPass;
            row.intervalSource = "グラフ";
            row.declared = true;
            row.doubleManaged = declared->desc.transient && !declared->desc.external;
            row.sizeMatchesGraph = DescriptionBytes(declared->desc) == row.bytes;
            return;
        }
        for (const auto& pass : options.usedBy) {
            const int position = PassPosition(pass);
            if (position < 0) {
                continue;
            }
            row.first = row.first < 0 ? position : (std::min)(row.first, position);
            row.last = (std::max)(row.last, position);
        }
        row.intervalSource = row.first < 0 ? "今フレーム未使用" : "パス名から推定";
        row.doubleManaged = !row.graphName.empty() && !options.crossFrame && !options.declaredNonTransient;
    }

    /// @brief 一覧へ 1 行足す。native は ResourceManager::Get が返した実体のアドレス。
    void AddRow(std::string_view label, std::string_view graphName, const void* native, const InventoryOptions& options)
    {
        InventoryRow row;
        row.label = label;
        row.graphName = graphName;
        row.crossFrame = options.crossFrame;
        const auto* allocation = native ? FindAllocation(native) : nullptr;
        if (!allocation) {
            row.shape = "未確保";
            row.intervalSource = "-";
            m_rows.push_back(std::move(row));
            return;
        }
        row.bytes = AllocationBytes(*allocation);
        row.shape = DescribeAllocation(*allocation);
        row.areaRatio = allocation->kind == tk::ResourceTrackingRenderer::Allocation::Kind::COMPUTE_TEXTURE_3D
            ? -1.0 : static_cast<double>(allocation->width) * allocation->height / m_pixels;
        ResolveInterval(row, options);
        m_rows.push_back(std::move(row));
    }

    const tk::ResourceTrackingRenderer& m_device; ///< 確保の記録を持つ偽の描画器。
    r::ResourceManager& m_resources; ///< 資源の実体を引く管理者。
    double m_pixels = 0.0; ///< ビューの描画解像度の画素数。面積の比の分母。
    std::vector<r::RenderGraphResourceLifetime> m_lifetimes; ///< グラフが知っている資源の寿命。
    std::vector<std::string> m_passNames; ///< 実行順のパス名。
    std::vector<InventoryRow> m_rows; ///< 登録した資源の一覧。
};

/// @brief RenderViewResources の描画先・Compute テクスチャをすべて一覧へ登録する。名前は C++ のメンバー名、グラフ名は ViewPipeline が申告する名前。
void CollectViewResources(const r::RenderViewResources& view, ViewInventory& inventory)
{
    // ビューが固定で確保する描画先 (PrepareView が解像度ごとに作る)。
    inventory.AddTarget("hdr", "HDR", view.hdr);
    inventory.AddTarget("ldr", "LDR", view.ldr);
    inventory.AddTarget("selectionMask", "SelectionMask", view.selectionMask);
    inventory.AddTarget("outline", "Outline", view.outline);
    inventory.AddTarget("objectMask", "ObjectMask", view.objectMask);
    inventory.AddTarget("customPostProcess[0]", "CustomPostProcess0", view.customPostProcess[0]);
    inventory.AddTarget("customPostProcess[1]", "CustomPostProcess1", view.customPostProcess[1]);
    inventory.AddTarget("upscaleSrc", "UpscaleSrc", view.upscaleSrc);
    inventory.AddTarget("gbuffer", "GBuffer", view.gbuffer, {false, {}, true});
    inventory.AddTarget("velocity", "Velocity", view.velocity);
    inventory.AddTarget("decalDepth", "DecalDepth", view.decalDepth);
    inventory.AddTarget("decalMask", "", view.decalMask, {false, {"Decal"}});
    // Compute 用テクスチャ。bloomHalf は bloomChain[0] の別名なので数えない。
    for (size_t mip = 0; mip < r::kBloomMipCount; ++mip) {
        inventory.AddTexture("bloomChain[" + std::to_string(mip) + "]", "", view.bloomChain[mip], {false, {"Bloom"}});
    }
    for (size_t mip = 0; mip < r::kBloomMipCount; ++mip) {
        inventory.AddTexture("bloomUpChain[" + std::to_string(mip) + "]", "", view.bloomUpChain[mip], {false, {"Bloom"}});
    }
    inventory.AddTexture("bloomFull", "Bloom", view.bloomFull);
    inventory.AddTexture("ssaoRaw", "", view.ssaoRaw, {false, {"SSAO"}});
    inventory.AddTexture("ssaoBlur", "SSAO", view.ssaoBlur, {false, {"SSAO"}});
    inventory.AddTexture("gtaoRaw", "", view.gtaoRaw, {false, {"GTAO"}});
    inventory.AddTexture("gtaoBlur", "GTAOResult", view.gtaoBlur, {false, {"GTAO"}});
    inventory.AddTexture("contactShadowResult", "ContactShadowResult", view.contactShadowResult);
    inventory.AddTexture("ssrResult", "SSRResult", view.ssrResult);
    inventory.AddTexture("motionBlurResult", "MotionBlurResult", view.motionBlurResult);
    inventory.AddTexture("volumetricRaw", "VolumetricRaw", view.volumetricRaw);
    inventory.AddTexture("volumetricResult", "VolumetricResult", view.volumetricResult);
}

/// @brief パスが必要になったときに確保される作業用の描画先と、フレームをまたぐ履歴・キャッシュを一覧へ登録する。
void CollectLazyAndPersistentResources(const r::RenderViewResources& view, ViewInventory& inventory)
{
    // パスが Ensure で確保する作業用の描画先。使うパスの名前から区間を推定する。
    inventory.AddTarget("occluderDepth", "OccluderDepth", view.occluderDepth.Handle());
    inventory.AddTarget("cloudRT", "", view.cloudRT.Handle(), {false, {"VolumetricCloud"}});
    inventory.AddTarget("cloudDepthRT", "", view.cloudDepthRT.Handle(), {false, {"VolumetricCloud"}});
    inventory.AddTarget("waterSceneColorRT", "", view.waterSceneColorRT.Handle(), {false, {"WaterForward"}});
    inventory.AddTarget("waterSceneDepthRT", "", view.waterSceneDepthRT.Handle(), {false, {"WaterForward"}});
    inventory.AddTarget("waterMediumAtlasRT", "WaterMediumAtlas", view.waterMediumAtlasRT.Handle());
    inventory.AddTarget("waterInterfaceRT", "WaterInterface", view.waterInterfaceRT.Handle());
    inventory.AddTarget("particleSceneColorRT", "", view.particleSceneColorRT.Handle(), {false, {"Particle"}});
    inventory.AddTarget("particleOverdrawRT", "", view.particleOverdrawRT.Handle(), {false, {"ParticleOverdraw"}});
    inventory.AddTarget("particleReactiveRT", "", view.particleReactiveRT.Handle(), {false, {"ParticleReactive"}});
    inventory.AddTarget("causticsDepthRT", "", view.causticsDepthRT.Handle(), {false, {"WaterCaustics"}});
    // フレームをまたぐもの: TAA の履歴・フロクセル霧の散乱ボリューム (前フレームを読む)・固定影のキャッシュ。
    const InventoryOptions persistent{true, {}};
    inventory.AddTarget("taa.colorA", "", view.taa.ColorA(), persistent);
    inventory.AddTarget("taa.colorB", "", view.taa.ColorB(), persistent);
    for (size_t phase = 0; phase < r::TaaCycleCB::PHASE_COUNT; ++phase) {
        inventory.AddTarget("taa.phase[" + std::to_string(phase) + "]", "TaaRawHistory" + std::to_string(phase),
            view.taa.PhaseHistory(phase), persistent);
    }
    inventory.AddTexture("froxelScatter", "", view.froxelScatter, persistent);
    inventory.AddTexture("froxelScatterHistory", "", view.froxelScatterHistory, persistent);
    inventory.AddTexture("froxelIntegrated", "", view.froxelIntegrated, {false, {"FroxelFog"}});
    inventory.AddTarget("staticShadowAtlas", "", view.staticShadowAtlas.Handle(), persistent);
    inventory.AddTarget("staticPunctualShadowAtlas", "", view.staticPunctualShadowAtlas.Handle(), persistent);
}

/// @brief 偽の描画器の束縛の記録を、実描画器の状態追跡 (DX12StateTracker) と同じ規則でたどったときの数。
struct TransitionStats {
    size_t transitions = 0; ///< 溜めた遷移バリアの本数 (状態が変わった資源の数)。
    size_t flushes = 0; ///< 遷移を 1 件以上溜めた状態で発行した回数 (ID3D12GraphicsCommandList::ResourceBarrier の呼び出し回数)。
    size_t targetBinds = 0; ///< 描画先の設定の回数。
    size_t draws = 0; ///< 描画の回数。
    size_t dispatches = 0; ///< Dispatch の回数。
};

/// @brief 資源の状態の種類。DX12StateTracker が覚える D3D12_RESOURCE_STATES のうち、束縛が要求するものだけ。
enum class ResourceState { RENDER_TARGET, DEPTH_WRITE, PIXEL_SHADER_READ, NON_PIXEL_SHADER_READ, UNORDERED_ACCESS };

/// @brief 書く束縛が要求する状態。Dispatch の UAV は UNORDERED_ACCESS、描画先の深度面は DEPTH_WRITE、色の面は RENDER_TARGET。
ResourceState WrittenState(bool compute, bool depth)
{
    if (compute) {
        return ResourceState::UNORDERED_ACCESS;
    }
    return depth ? ResourceState::DEPTH_WRITE : ResourceState::RENDER_TARGET;
}

/// @brief 束縛の記録をたどり、from 件目以降の呼び出しが溜める遷移を数える。それ以前の呼び出しは状態を覚えるためだけにたどる。
/// @note DX12StateTracker::QueueTransition と同じく、資源ごとに今の状態を覚え、要求が違うときだけ遷移を 1 本溜める。
/// @note 初めて触る資源は、要求どおりの状態で作られたとみなして数えない (実描画器の初期状態は資源の種類ごとに違うため、少なめの見積もり)。
/// @note 前提と限界: 偽の描画器が記録するのは描画のテクスチャ・Compute の SRV と UAV・構造化バッファ・描画先だけ。定数バッファと頂点・インデックス・間接引数のバッファは含まない。
TransitionStats SimulateStateTracker(const std::vector<tk::ResourceTrackingRenderer::BindingEvent>& events, size_t from)
{
    using Event = tk::ResourceTrackingRenderer::BindingEvent;
    using Key = tk::ResourceTrackingRenderer::BindingKey;
    std::map<std::pair<const void*, uint32_t>, ResourceState> states;
    TransitionStats stats;
    for (size_t index = 0; index < events.size(); ++index) {
        const bool counted = index >= from;
        size_t pending = 0;
        const auto queue = [&](const Key& key, ResourceState required) {
            const auto id = std::make_pair(key.base, key.sub);
            const auto found = states.find(id);
            if (found == states.end()) {
                states[id] = required;
                return;
            }
            if (found->second == required) {
                return;
            }
            found->second = required;
            ++pending;
            stats.transitions += counted ? 1 : 0;
        };
        const Event& event = events[index];
        const bool compute = event.kind == Event::Kind::DISPATCH;
        for (const auto& key : event.sampled) {
            queue(key, compute ? ResourceState::NON_PIXEL_SHADER_READ : ResourceState::PIXEL_SHADER_READ);
        }
        for (const auto& key : event.written) {
            queue(key, WrittenState(compute, key.sub == tk::ResourceTrackingRenderer::DEPTH_SUB));
        }
        stats.flushes += (counted && pending > 0) ? 1 : 0;
        stats.targetBinds += (counted && event.kind == Event::Kind::SET_TARGET) ? 1 : 0;
        stats.draws += (counted && event.kind == Event::Kind::DRAW) ? 1 : 0;
        stats.dispatches += (counted && compute) ? 1 : 0;
    }
    return stats;
}

/// @brief 1 つのビューを 2 フレーム実行して測った結果。
struct ViewMeasure {
    bool ok = false; ///< 2 フレームとも計画と実行に成功したか。
    uint32_t width = 0; ///< ビューの内部描画解像度 (幅)。
    uint32_t height = 0; ///< ビューの内部描画解像度 (高さ)。
    std::string description; ///< 2 フレーム目の構成テキスト (RenderPipeline::LastPlanDescription)。
    std::vector<std::string> passNames; ///< 実行順のパス名。
    std::vector<r::RenderGraphResourceLifetime> lifetimes; ///< グラフが知っている資源の寿命 (AnalyzeLifetimes の結果)。
    std::vector<InventoryRow> inventory; ///< RenderViewResources が握っている資源の一覧。
    TransitionStats transitions; ///< 2 フレーム目の遷移の見積もり。
};

/// @brief 一覧から、寿命の区間を詰め込みの入力へ変える。区間が不明な資源とフレームをまたぐ資源は含めない (毎フレーム使い回せないため)。
std::vector<Block> ToBlocks(const std::vector<InventoryRow>& rows, int passOffset)
{
    std::vector<Block> blocks;
    for (const auto& row : rows) {
        if (row.bytes == 0 || row.first < 0 || row.crossFrame) {
            continue;
        }
        blocks.push_back({row.label, row.first + passOffset, row.last + passOffset, AlignUp(row.bytes), row.shape});
    }
    return blocks;
}

/// @brief バイト数を MiB で表す。
double Mib(uint64_t bytes)
{
    return static_cast<double>(bytes) / BYTES_PER_MIB;
}

/// @brief ビューが握る資源の一覧を表として出す。
void PrintInventory(const char* quality, const ViewMeasure& measure)
{
    std::printf("[Transient:%s] ## 1 ビューの資源一覧 %ux%u\n", quality, measure.width, measure.height);
    std::printf("[Transient:%s] 名前 | グラフ名 | 形 | 面積比 | MiB | 使い始め→使い終わり | 区間の出どころ | 持ち越し | グラフ宣言 | 二重管理 | 宣言と実体のバイト数\n", quality);
    for (const auto& row : measure.inventory) {
        const std::string first = row.first < 0 ? "-" : measure.passNames[static_cast<size_t>(row.first)];
        const std::string last = row.last < 0 ? "-" : measure.passNames[static_cast<size_t>(row.last)];
        const std::string ratio = row.areaRatio < 0.0 ? "-" : std::to_string(row.areaRatio).substr(0, 6);
        std::printf("[Transient:%s] %s | %s | %s | %s | %.2f | %s→%s | %s | %s | %s | %s | %s\n", quality, row.label.c_str(),
            row.graphName.empty() ? "(未宣言)" : row.graphName.c_str(), row.shape.c_str(), ratio.c_str(), Mib(row.bytes),
            first.c_str(), last.c_str(), row.intervalSource.c_str(), row.crossFrame ? "はい" : "いいえ",
            row.declared ? "あり" : "なし", row.doubleManaged ? "二重" : "-", row.sizeMatchesGraph ? "一致" : "不一致");
    }
}

/// @brief グラフが知っている資源 (寿命解析の結果) を表として出す。ビューの外 (影の共有資源・出力) も含む。
void PrintGraphResources(const char* quality, const ViewMeasure& measure)
{
    std::printf("[Transient:%s] ## グラフが知っている資源 (AnalyzeLifetimes の結果)\n", quality);
    for (const auto& lifetime : measure.lifetimes) {
        const auto& desc = lifetime.desc;
        std::printf("[Transient:%s] %s | first=%d last=%d alias=%d | %ux%u c%u %s%s | %.2f MiB | %s%s%s\n", quality,
            lifetime.name.c_str(), lifetime.firstPass, lifetime.lastPass, lifetime.aliasGroup, desc.width, desc.height, desc.colorCount,
            r::RenderGraphPlanner::DescribeFormat(desc.format), desc.withDepth ? " +D" : "", Mib(DescriptionBytes(desc)),
            desc.external ? "external " : "", desc.transient ? "transient " : "", desc.allowAliasing ? "" : "noalias");
    }
}

/// @brief 持ち越しを含むビューの確保の合計と、フレーム内だけの資源の合計。
std::pair<uint64_t, uint64_t> OwnedTotals(const std::vector<InventoryRow>& rows)
{
    uint64_t owned = 0;
    uint64_t crossFrame = 0;
    for (const auto& row : rows) {
        owned += row.bytes;
        crossFrame += row.crossFrame ? row.bytes : 0;
    }
    return {owned, crossFrame};
}

/// @brief 確保済みだが今フレームの計画で使わない (区間が分からない) 資源の合計。持ち越しの資源は含めない。
uint64_t IdleBytes(const std::vector<InventoryRow>& rows)
{
    uint64_t idle = 0;
    for (const auto& row : rows) {
        idle += (!row.crossFrame && row.first < 0) ? row.bytes : 0;
    }
    return idle;
}

/// @brief 確保量と詰め込みの見積もりをまとめて出し、RecordProperty へ残す。
void ReportEstimates(const char* quality, const ViewMeasure& sceneView, const ViewMeasure& gameView,
    std::function<void(const std::string&, double)> record)
{
    const auto gameBlocks = ToBlocks(gameView.inventory, 0);
    const auto sceneBlocks = ToBlocks(sceneView.inventory, 0);
    const auto [owned, crossFrame] = OwnedTotals(gameView.inventory);
    const uint64_t sum = SumBytes(gameBlocks);
    const uint64_t sameShape = SameShapeSharing(gameBlocks);
    const auto packedResult = PackOffsets(gameBlocks);
    const uint64_t packed = packedResult.heapSize;
    const uint64_t lower = LiveLowerBound(gameBlocks);
    // 2 ビューは同じキューで順に描くので、Scene View の全パスの後に Game View のパスが続くものとして寿命を並べる。
    auto both = ToBlocks(sceneView.inventory, 0);
    const auto shifted = ToBlocks(gameView.inventory, static_cast<int>(sceneView.passNames.size()) + 1);
    both.insert(both.end(), shifted.begin(), shifted.end());
    const uint64_t bothSum = SumBytes(both);
    const uint64_t bothSameShape = SameShapeSharing(both);
    const auto bothPackedResult = PackOffsets(both);
    const uint64_t bothPacked = bothPackedResult.heapSize;
    const uint64_t sceneOwned = OwnedTotals(sceneView.inventory).first;
    const uint64_t idle = IdleBytes(gameView.inventory);
    std::printf("[Transient:%s] ## 見積もり (Game View %ux%u / Scene View %ux%u、64KiB 単位)\n", quality, gameView.width, gameView.height,
        sceneView.width, sceneView.height);
    std::printf("[Transient:%s] Game View: RenderViewResources が握る合計 = %.2f MiB (うちフレームをまたぐ %.2f MiB)\n", quality, Mib(owned), Mib(crossFrame));
    std::printf("[Transient:%s] Game View: 確保済みだがこの設定・空のシーンでは今フレーム使わない資源 = %.2f MiB\n", quality, Mib(idle));
    std::printf("[Transient:%s] 2 ビューの現状 (全部常時確保) = %.2f MiB\n", quality, Mib(owned + sceneOwned));
    std::printf("[Transient:%s] Game View: フレーム内だけの中間資源 (区間が分かるもの) の合計 = %.2f MiB (%zu 件)\n", quality, Mib(sum), gameBlocks.size());
    std::printf("[Transient:%s] Game View: 今の方式 (形が同じものだけ共有) = %.2f MiB\n", quality, Mib(sameShape));
    std::printf("[Transient:%s] Game View: 寿命でオフセット詰め (形は問わない) = %.2f MiB / 同時に生きる量の下限 = %.2f MiB\n", quality, Mib(packed), Mib(lower));
    std::printf("[Transient:%s] 2 ビュー: 別々 = %.2f MiB / 形が同じものだけ共有 = %.2f MiB / ビューをまたいでオフセット詰め = %.2f MiB\n", quality, Mib(bothSum), Mib(bothSameShape), Mib(bothPacked));
    std::printf("[Transient:%s] 詰めたときに増える aliasing barrier (従来方式) : Game View 単独 %zu 本 / 2 ビュー %zu 本\n", quality,
        packedResult.aliasingBarriers, bothPackedResult.aliasingBarriers);
    std::printf("[Transient:%s] Scene View 単独の合計 = %.2f MiB (%zu 件)\n", quality, Mib(SumBytes(sceneBlocks)), sceneBlocks.size());
    record("OwnedMiB", Mib(owned));
    record("CrossFrameMiB", Mib(crossFrame));
    record("IntraFrameSumMiB", Mib(sum));
    record("SameShapeSharingMiB", Mib(sameShape));
    record("OffsetPackedMiB", Mib(packed));
    record("LiveLowerBoundMiB", Mib(lower));
    record("TwoViewSeparateMiB", Mib(bothSum));
    record("TwoViewSameShapeMiB", Mib(bothSameShape));
    record("TwoViewOffsetPackedMiB", Mib(bothPacked));
    record("IdleMiB", Mib(idle));
    record("AliasingBarriersGameView", static_cast<double>(packedResult.aliasingBarriers));
    record("AliasingBarriersTwoViews", static_cast<double>(bothPackedResult.aliasingBarriers));
    EXPECT_LE(lower, packed) << "詰め方に依らない下限より小さくはならない";
    EXPECT_LE(packed, sum) << "詰めた結果が別々の合計を超えない";
    EXPECT_LE(sameShape, sum) << "同形の共有が別々の合計を超えない";
    EXPECT_LE(LiveLowerBound(both), bothPacked);
    EXPECT_LE(bothPacked, bothSum);
}

/// @brief 遷移の見積もりを出し、RecordProperty へ残す。
void ReportTransitions(const char* quality, const char* viewName, const ViewMeasure& measure,
    std::function<void(const std::string&, double)> record)
{
    const auto& stats = measure.transitions;
    std::printf("[Transient:%s] ## %s の 1 フレーム (2 フレーム目、シーンは空): 遷移バリア %zu 本 / ResourceBarrier 呼び出し %zu 回 / 描画先の設定 %zu 回 / 描画 %zu 回 / Dispatch %zu 回\n",
        quality, viewName, stats.transitions, stats.flushes, stats.targetBinds, stats.draws, stats.dispatches);
    record(std::string("Transitions.") + viewName, static_cast<double>(stats.transitions));
    record(std::string("ResourceBarrierCalls.") + viewName, static_cast<double>(stats.flushes));
}

/// @brief 偽の描画器・資源管理・カメラを 1 組そろえ、ビューを 2 フレーム実行して測る土台。
class TransientMemoryMeasureTest : public ::testing::Test {
protected:
    TransientMemoryMeasureTest() : resources(device)
    {
        device.m_measureAllocations = true;
        device.m_recordBindings = true;
        device.m_supportRenderTargetTextures = true;
    }

    /// @brief ビュー key を width x height で 2 フレーム実行し、確保・寿命・遷移を測る。
    ViewMeasure MeasureView(uint32_t key, uint32_t width, uint32_t height, const r::RenderSettings& settings)
    {
        ViewMeasure measure;
        auto& rendering = resources.Lifetime().AcquireOwnedSystem<r::RenderResources>();
        rendering.PrepareFrame(settings);
        const auto output = resources.RenderTargets().Create(width, height, r::RenderTargetDesc{1, r::Format::RGBA8, false});
        auto& view = rendering.View(key);
        const size_t eventsBegin = device.m_events.size();
        size_t secondFrameBegin = eventsBegin;
        for (int frame = 0; frame < 2; ++frame) {
            secondFrameBegin = frame == 1 ? device.m_events.size() : secondFrameBegin;
            if (!RunFrame(rendering, view, output, settings)) {
                return measure;
            }
        }
        measure.ok = true;
        measure.width = view.width;
        measure.height = view.height;
        measure.description = view.pipeline.LastPlanDescription();
        measure.passNames = ParsePassNames(measure.description);
        measure.lifetimes = view.pipeline.LastReport().lifetimes;
        ViewInventory inventory(device, resources, view.width, view.height);
        inventory.SetPlan(measure.lifetimes, measure.passNames);
        CollectViewResources(view, inventory);
        CollectLazyAndPersistentResources(view, inventory);
        measure.inventory = inventory.Rows();
        const std::vector<tk::ResourceTrackingRenderer::BindingEvent> events(
            device.m_events.begin() + static_cast<std::ptrdiff_t>(eventsBegin), device.m_events.end());
        measure.transitions = SimulateStateTracker(events, secondFrameBegin - eventsBegin);
        return measure;
    }

    /// @brief 製品と同じ順序 (ビューの準備 → 計画 → パスの登録 → 実行) で 1 フレーム進める。
    bool RunFrame(r::RenderResources& rendering, r::RenderViewResources& view,
        r::ResourceHandle<r::RenderTargetTag> output, const r::RenderSettings& settings)
    {
        auto& shared = resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>();
        if (!rendering.PrepareView(view, device, output, settings)) {
            return false;
        }
        resources.Lifetime().AdvanceFrame();
        rendering.PrepareViewResources(view);
        r::RenderViewInputs context{{}, {device, resources, camera, settings, output, ~0u}};
        r::RenderPassOutputs passOutputs;
        context.width = view.width;
        context.height = view.height;
        context.outputWidth = view.nativeWidth;
        context.outputHeight = view.nativeHeight;
        context.chainOutputRT = output;
        context.renderInputs = std::make_shared<r::RenderInputs>();
        context.frameStamp = resources.Lifetime().FrameStamp();
        r::PrepareAdvancedConstants(context, view, {});
        if (!r::PrepareViewRenderPlan(resources, device, settings, view, {shared}).IsValid()) {
            return false;
        }
        r::BuildViewPipeline(view.pipeline, context, view, shared, {});
        return view.pipeline.Execute(context, passOutputs);
    }

    /// @brief 品質の組 1 つ分の測定を行って出力する。Game View と Scene View を同じ資源管理の上で順に測る。
    void MeasureQuality(Quality quality)
    {
        const auto settings = MakeSettings(quality);
        const char* name = QualityName(quality);
        const auto gameView = MeasureView(1, SCREEN_WIDTH, SCREEN_HEIGHT, settings);
        const auto sceneView = MeasureView(2, SCENE_VIEW_WIDTH, SCENE_VIEW_HEIGHT, settings);
        ASSERT_TRUE(gameView.ok);
        ASSERT_TRUE(sceneView.ok);
        ASSERT_FALSE(gameView.inventory.empty());
        std::printf("[Transient:%s] ## 構成テキスト (Game View)\n%s", name, gameView.description.c_str());
        PrintInventory(name, gameView);
        PrintGraphResources(name, gameView);
        const auto record = [&](const std::string& key, double value) {
            RecordProperty(key + "." + name, std::to_string(value));
        };
        ReportEstimates(name, sceneView, gameView, record);
        ReportTransitions(name, "GameView", gameView, record);
        ReportTransitions(name, "SceneView", sceneView, record);
    }

    tk::ResourceTrackingRenderer device; ///< 偽の描画器。確保の要求と束縛の呼び出しを記録する。
    r::ResourceManager resources; ///< 資源管理。
    r::Camera camera; ///< 入力が借りるカメラ。
};

TEST_F(TransientMemoryMeasureTest, MeasureDefaultQuality)
{
    // 既定の描画設定 (Forward) で、1 ビューの中間資源・オフセット詰めの見積もり・遷移の数を測る。
    MeasureQuality(Quality::DEFAULT);
}

TEST_F(TransientMemoryMeasureTest, MeasureHighQuality)
{
    // 画面空間の効果 (Deferred・TAA・SSR・モーションブラー・体積光・フロクセル霧・接触影・ブルーム) を有効にした設定で同じ測定をする。
    MeasureQuality(Quality::HIGH);
}

} // namespace
