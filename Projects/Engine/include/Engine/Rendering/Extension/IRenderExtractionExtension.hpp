/// @file    IRenderExtractionExtension.hpp
/// @brief   描画入力の抽出へ機能ごとの処理を差し込む Engine の拡張点。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 抽出は拡張の一覧を順に呼ぶだけで、どの拡張が登録されているかを知らない。
/// @note 開発保留中の RayTracing / PathTracing は、Graphics の IRenderExtension と対になるこの拡張の向こうに置く。
/// @note 拡張固有の入力は Engine の資産データから作るため、Graphics の拡張だけでは作れない。Engine 側の拡張が抽出し、
/// @note       描画入力の RenderExtensionPayloads へ載せ、Graphics 側の拡張が読む。
/// @note 抽出は RenderExtensionRegistry の Extract* を呼ぶだけで、拡張の中身 (RT の型や計算) を知らない。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Engine/Api.hpp>
#include <cstdint>
#include <span>
#include <string_view>

namespace fbzz::renderer {
class Material;
class ResourceManager;
class RenderExtensionPayloads;
struct EffectRenderInputs;
struct RenderMeshItem;
struct RenderMaterial;
struct RenderPassContext;
struct RenderSettings;
}

namespace fbzz::scene {

class Scene;
struct MaterialSlot;

/// @brief 材質 1 つの抽出で、拡張が読む入力。借用は呼び出しの間だけ有効。
/// @note 通常経路が解決済みの材質 (RenderMaterial) は、書き込み先として ExtractMaterial の引数に別に渡す。
struct MaterialExtractionSource {
    const renderer::Material* source; ///< 材質の実体。無ければ nullptr。
    const MaterialSlot& slot; ///< 材質のスロット (材質アセットと上書きを読む)。
    renderer::ResourceManager& resources; ///< 材質・シェーダーの GPU 資源の管理器。
    renderer::RenderMeshItem& item; ///< 材質を抽出している描画項目。拡張が変形の版の検証・更新に使う (形状の版は拡張が更新してよい)。
    bool skinned; ///< 項目の物体がスキニングされているか。
    bool restoringBindings; ///< 省略したバインディングの復元中か。復元時は形状を抽出した後の更新も取り込む。
};

/// @brief 光源・環境・エフェクトの抽出で、拡張が読む入力。借用は呼び出しの間だけ有効。
/// @note 光源の抽出はビューの描画文脈ができる前に走るため、文脈そのものではなく、抽出が使う値だけを渡す。
struct ExtractionExtensionContext {
    Scene& scene; ///< 抽出元のシーン。
    renderer::ResourceManager* resources; ///< GPU 資源の管理器。光源の抽出は GPU 資源を使わないので null。
    const renderer::RenderSettings* settings; ///< 描画設定。無ければ null (環境・エフェクトの抽出)。
    bool experimentalFeaturesEnabled; ///< ホストが実験機能 (開発保留中の機能) を許可しているか。false なら拡張は何も抽出しない。
    uint64_t frameCount; ///< 起動からのフレーム数。材質キャッシュの最終使用フレームに使う。光源の抽出では 0。
};

/// @brief LODGroup の最上位 LOD (LOD0) の描画物を解決できなかった発生元。メッシュ抽出が見つけ、拡張が診断に使う。
struct UnresolvedLodSource {
    uint32_t sourceIndex = 0; ///< 抽出元 Entity の添字。
    uint32_t sourceGeneration = 0; ///< Entity の添字を再利用した別個体と区別する世代。
    uint32_t layerMask = UINT32_MAX; ///< 発生元を含む描画レイヤーのビット集合。
};

class IRenderExtractionExtension {
public:
    virtual ~IRenderExtractionExtension() = default;

    /// @return 拡張を識別する名前。Graphics 側の拡張と同じ名前にする。同じ名前の拡張は 1 つしか登録されない。
    [[nodiscard]] virtual std::string_view Name() const = 0;

    /// @brief 当該ビューが、拡張固有の入力 (メッシュ・スキニング・材質の追加入力) を要るかを答える。
    /// @param[in] context 描画方式・設定・実験機能の許可を持つビューの描画文脈。
    /// @return 要る場合は true。1 つでも true を返す拡張があれば、抽出は拡張固有の入力を作る。
    [[nodiscard]] virtual bool NeedsSceneInputs([[maybe_unused]] const renderer::RenderPassContext& context) const
    {
        return false;
    }

    /// @brief メッシュ抽出が見つけた、拡張固有の診断の入力を、ビューのペイロードの箱へ載せる。
    /// @note 拡張固有の入力を作るビュー (NeedsSceneInputs が true) のメッシュ抽出でだけ呼ばれる。
    /// @param[in] context 抽出の入力。experimentalFeaturesEnabled は true で渡る。
    /// @param[in] unresolvedLodSources LOD0 の描画物を解決できなかった LODGroup の発生元。
    /// @param[in,out] payloads メッシュのビュー入力が持つ、拡張ごとのペイロードの箱。
    virtual void ExtractMeshView([[maybe_unused]] const ExtractionExtensionContext& context,
        [[maybe_unused]] std::span<const UnresolvedLodSource> unresolvedLodSources,
        [[maybe_unused]] renderer::RenderExtensionPayloads& payloads) const
    {
    }

    /// @brief 材質の拡張固有の入力を抽出する。
    /// @param[in] source 材質の入力。
    /// @param[in,out] material 通常経路が解決済みの材質。拡張固有の値は material.extensionPayloads に載せる。
    ///                         拡張が決める通常経路の値 (切り抜きのしきい値など) は、RenderMaterial の対応する欄へ書く。
    virtual void ExtractMaterial([[maybe_unused]] const MaterialExtractionSource& source,
        [[maybe_unused]] renderer::RenderMaterial& material) const
    {
    }

    /// @brief 光源の拡張固有の入力を抽出する。
    /// @param[in] context 抽出の入力。
    /// @param[in,out] payloads 光源の入力が持つ、拡張ごとのペイロードの箱。
    virtual void ExtractLights([[maybe_unused]] const ExtractionExtensionContext& context,
        [[maybe_unused]] renderer::RenderExtensionPayloads& payloads) const
    {
    }

    /// @brief 環境の拡張固有の入力を抽出する。
    /// @param[in] context 抽出の入力。
    /// @param[in,out] payloads 環境の入力が持つ、拡張ごとのペイロードの箱。
    virtual void ExtractEnvironment([[maybe_unused]] const ExtractionExtensionContext& context,
        [[maybe_unused]] renderer::RenderExtensionPayloads& payloads) const
    {
    }

    /// @brief エフェクトの拡張固有の入力を抽出する。通常経路のエフェクト (繊維・粒子など) を抽出した後に呼ばれる。
    /// @param[in] context 抽出の入力。
    /// @param[in] extracted 通常経路が抽出済みのエフェクト入力。拡張が地形の描画件数などを読む。
    /// @param[in,out] payloads エフェクトの入力が持つ、拡張ごとのペイロードの箱。
    virtual void ExtractEffects([[maybe_unused]] const ExtractionExtensionContext& context,
        [[maybe_unused]] const renderer::EffectRenderInputs& extracted,
        [[maybe_unused]] renderer::RenderExtensionPayloads& payloads) const
    {
    }
};

} // namespace fbzz::scene
