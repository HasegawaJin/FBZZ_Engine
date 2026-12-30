/// @file    MaterialSlotCache.hpp
/// @brief   材質スロットが次のフレームへ持ち越す、描画状態と同期済みの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-26
#pragma once
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Graphics/RHI/Materials/RenderMaterial.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ShaderEpoch.hpp>
#include <Graphics/RHI/Shaders/ShaderDescriptor.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {
class ResourceManager;
}

namespace fbzz::scene::material_detail {

constexpr std::size_t MATERIAL_TEXTURE_COUNT = asset::kMaterialTextureSlotNames.size(); ///< 材質 1 つが持つテクスチャの数。

/// @brief 材質アセットの値にスロットの上書きを重ねた、テクスチャを読む前の材質。作った入力も一緒に持つ。
/// @note ストリーミング前に作る不変データには Sprite の UV、テクスチャの常駐状態・マスク・バインドレス番号、GPU バッファを含めない。
struct EffectiveMaterialTemplate {
    MaterialSlot::AuthoringSnapshotPtr slot; ///< 作成に使ったスロットの原本。
    asset::MaterialAsset::AuthoringSnapshotPtr asset; ///< 作成に使った材質アセットの原本。
    asset::AssetHandle<asset::MaterialAsset> assetHandle; ///< asset を読んだハンドル。
    renderer::ShaderEpoch shaderEpoch; ///< 作成時の資源の世代とシェーダーの版。
    renderer::ResourceHandle<renderer::ShaderTag> shader; ///< 作成時に解決したシェーダー。
    std::shared_ptr<const renderer::ShaderDescriptor> descriptor; ///< bytes の並びを決めるシェーダーの記述子。
    std::vector<uint8_t> bytes; ///< 材質の定数。テクスチャの有無と番号はまだ書いていない。
    std::array<std::string, MATERIAL_TEXTURE_COUNT> texturePaths; ///< テクスチャスロットごとの参照。空は割り当てなし。
    std::array<std::size_t, MATERIAL_TEXTURE_COUNT> textureHashes{}; ///< texturePaths のハッシュ (TextureReferenceKey::hash)。
    bool albedoIsSprite = false; ///< albedo が、画像の一部 (Sprite) を指す参照か。
    bool skinned = false; ///< スキンメッシュ用に作ったか。
    renderer::ShaderVertexContract vertex; ///< シェーダーの頂点契約。
};

/// @brief スロットの設定と材質アセットだけで決まる描画状態。
/// @note 2 つの原本が同じ間は変わらない。原本を所有するので、同じ番地が別の原本に使い回されることはない。
/// @note 既定の値は、何も設定していないスロットの状態と同じにする。原本がどちらも無いスロットは、求めずに既定の値を使う。
struct SlotRenderState {
    MaterialSlot::AuthoringSnapshotPtr slot; ///< 状態を求めたスロットの原本。まだ求めていなければ null。
    asset::MaterialAsset::AuthoringSnapshotPtr asset; ///< 状態を求めた材質アセットの原本。未解決なら null。
    renderer::BlendMode blend = renderer::BlendMode::OPAQUE_BLEND; ///< ブレンドモード。
    bool advancedLobe = false; ///< クリアコートや布のように、GBuffer に収まらない反射を持つか。
    bool doubleSided = false; ///< 両面を描くか。
    int32_t renderQueue = renderer::RenderQueue::GEOMETRY; ///< 描画キュー。
    int32_t depthBias = 0; ///< 深度バイアス。
    float depthBiasSlope = 0.0f; ///< 傾きに対する深度バイアス。
    std::optional<float> leafWindStrength = 0.0f; ///< 葉が風で動く強さ。材質アセットが読み込み待ちで分からなければ空。
    renderer::ResourceHandle<renderer::ShaderTag> shader; ///< supportsGBuffer を読んだシェーダー。まだ読んでいなければ無効。
    renderer::ShaderEpoch shaderEpoch; ///< supportsGBuffer を読んだ時点の、資源の世代とシェーダーの版。
    bool supportsGBuffer = false; ///< shader が GBuffer へ描けるか。
};

/// @brief スロットの材質へ書き込んだ内容と、そこから決まった GPU へ渡す束縛。
struct ResolvedSlotBindings {
    std::shared_ptr<const EffectiveMaterialTemplate> source; ///< 書き込んだ定数の元になったテンプレート。
    renderer::ResourceHandle<renderer::ConstantBufferTag> paramsBuffer; ///< 定数を書き込んだバッファ。所有はスロットの材質が持つ。
    std::array<renderer::ResourceHandle<renderer::TextureTag>, MATERIAL_TEXTURE_COUNT> textures{}; ///< 解決したテクスチャ。
    std::array<uint32_t, MATERIAL_TEXTURE_COUNT> bindlessIndices{}; ///< 定数へ書いた、textures のバインドレス番号。
    float textureCoverage = 1.0f; ///< 面 1 つに貼る範囲がテクスチャ全体に占める割合 (0〜1)。0 は不明。
    renderer::ShaderCapabilities shaderCapabilities; ///< シェーダーの機能宣言。
    std::array<uint8_t, 96> gbufferParams{}; ///< GBuffer の並びへ直した定数。
    bool directGBufferParams = false; ///< paramsBuffer をそのまま GBuffer の定数として使えるか。
};

/// @brief 材質スロット 1 つが、次のフレームへ持ち越す結果。
struct SlotRenderCache {
    SlotRenderState state; ///< 設定だけで決まる描画状態。
    std::shared_ptr<const EffectiveMaterialTemplate> uploaded; ///< スロットの材質へ最後に書いたテンプレート。ほかの値 (Sprite の UV・実行時のテクスチャ) を足して書いたときは null。
    std::shared_ptr<const ResolvedSlotBindings> bindings; ///< uploaded から決まった束縛。まだ覚えていなければ null。
};

/// @brief 材質スロットが非公開で持つキャッシュへの、描画の準備だけが使う入口。
class EffectiveMaterialCache {
public:
    static std::shared_ptr<const EffectiveMaterialTemplate> Read(const MaterialSlot& slot, bool skinned)
    {
        return slot.m_effectiveTemplates[skinned ? 1u : 0u];
    }

    /// @note 公開時には、生成前に観測した項目と照合する。
    static void Publish(MaterialSlot& slot, bool skinned,
        const std::shared_ptr<const EffectiveMaterialTemplate>& expected,
        std::shared_ptr<const EffectiveMaterialTemplate> value)
    {
        auto& current = slot.m_effectiveTemplates[skinned ? 1u : 0u];
        if (current == expected && slot.ReadAuthoring() == value->slot && slot.GetMaterialAsset() == value->assetHandle) {
            current = std::move(value);
        }
    }

    /// @brief スロットが持ち越す結果を返す。まだ無ければ空で作る。
    static SlotRenderCache& RenderCache(MaterialSlot& slot)
    {
        if (!slot.m_renderCache) {
            slot.m_renderCache = std::make_shared<SlotRenderCache>();
        }
        return *slot.m_renderCache;
    }

    /// @brief スロットが覚えている束縛を、参照数を増やさずに見る。まだ無ければ null。
    static const std::shared_ptr<const ResolvedSlotBindings>& Bindings(const MaterialSlot& slot)
    {
        static const std::shared_ptr<const ResolvedSlotBindings> NONE;
        return slot.m_renderCache ? slot.m_renderCache->bindings : NONE;
    }

    /// @brief スロットの材質を書き換える前に、いまの中身について覚えたことを捨てる。
    static void ForgetUpload(MaterialSlot& slot)
    {
        if (slot.m_renderCache) {
            slot.m_renderCache->uploaded.reset();
            slot.m_renderCache->bindings.reset();
        }
    }

    /// @brief スロットの材質の中身が、テンプレートだけで決まったことを記録する。
    static void RecordUpload(MaterialSlot& slot, std::shared_ptr<const EffectiveMaterialTemplate> source)
    {
        RenderCache(slot).uploaded = std::move(source);
    }
};

/// @brief スロットの設定と材質アセットだけで決まる描画状態を返す。どちらかの原本が変わっていれば求め直す。
/// @param[in,out] slot 状態を求めるスロット。求めた結果はスロットが持つ。
/// @return スロットが持つ状態。シェーダーから読む項目 (supportsGBuffer) は、求め直した直後は読んでいない状態へ戻る。
/// @note スロットへ書き込むので、描画の準備をする 1 本のスレッドから呼ぶ。返した参照は、スロットの編集・移動をまたいで使わない。
[[nodiscard]] SlotRenderState& CurrentSlotState(MaterialSlot& slot);

/// @brief テンプレートを作ったシェーダーが今も使え、定数とテクスチャの並びが同じか。
/// @param[in] value 調べるテンプレート。
/// @param[in] resources シェーダーを持つ資源の管理先。
[[nodiscard]] bool EffectiveMaterialLayoutCurrent(const EffectiveMaterialTemplate& value, renderer::ResourceManager& resources);

/// @brief 定数の uvTiling から、面 1 つに貼る範囲がテクスチャ全体に占める割合を求める。
/// @param[in] descriptor 定数の並びを決めるシェーダーの記述子。
/// @param[in] params 材質の定数。
/// @return 0〜1。uvTiling の無いシェーダーは 1、値を読み取れないときは 0 (不明)。
[[nodiscard]] float MeasureTextureCoverage(const renderer::ShaderDescriptor& descriptor, std::span<const uint8_t> params);

/// @brief 物体の画面上の直径を、テクスチャ全体を貼ったときの直径へ直す。
/// @param[in] pixels 物体の画面上の直径 [px]。0 以下は不明。
/// @param[in] coverage MeasureTextureCoverage の結果。
/// @return テクスチャへ要求する直径 [px]。0 以下は不明 (最高品質を保つ)。
/// @note UV の一部分を拡大して描くと、テクスチャ全体に必要な解像度が上がる。繰り返しは品質を落とす根拠にしない。
[[nodiscard]] inline float TextureRequestPixels(float pixels, float coverage)
{
    if (pixels <= 0.0f) {
        return pixels;
    }
    return coverage > 0.0f ? pixels / coverage : 0.0f;
}

} // namespace fbzz::scene::material_detail
