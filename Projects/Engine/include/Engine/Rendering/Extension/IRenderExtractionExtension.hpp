/// @file    IRenderExtractionExtension.hpp
/// @brief   描画入力の抽出へ機能ごとの処理を差し込む Engine の拡張点。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 抽出は拡張の一覧を順に呼ぶだけで、どの拡張が登録されているかを知らない。
/// @note 開発保留中の RayTracing / PathTracing は、Graphics の IRenderExtension と対になるこの拡張の向こうに置く。
/// @note 拡張固有の入力は Engine の資産データから作るため、Graphics の拡張だけでは作れない。Engine 側の拡張が抽出し、
/// @note       描画入力の RenderExtensionPayloads へ載せ、Graphics 側の拡張が読む。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Engine/Api.hpp>
#include <string_view>

namespace fbzz::renderer {
class Material;
class ResourceManager;
class RenderExtensionPayloads;
struct RenderMaterial;
struct RenderPassContext;
}

namespace fbzz::scene {

class Scene;
struct MaterialSlot;

/// @brief 材質 1 つの抽出で、拡張が読む入力。借用は呼び出しの間だけ有効。
struct MaterialExtractionSource {
    const renderer::RenderMaterial& material; ///< 通常経路が解決済みの材質。
    const renderer::Material* source; ///< 材質の実体。無ければ nullptr。
    const MaterialSlot& slot; ///< 材質のスロット (材質アセットと上書きを読む)。
    renderer::ResourceManager& resources; ///< 材質・シェーダーの GPU 資源の管理器。
    bool currentDeformationVerified; ///< 現在の変形 (スキニングなど) が検証済みか。
};

/// @brief 光源・環境・エフェクトの抽出で、拡張が読む入力。借用は呼び出しの間だけ有効。
struct ExtractionExtensionContext {
    Scene& scene; ///< 抽出元のシーン。
    renderer::ResourceManager& resources; ///< GPU 資源の管理器。
    const renderer::RenderPassContext& pass; ///< 当該ビューの描画文脈。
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

    /// @brief 材質の拡張固有の入力を抽出する。
    /// @param[in] source 材質の入力。
    /// @param[in,out] payloads 材質の入力が持つ、拡張ごとのペイロードの箱。
    virtual void ExtractMaterial([[maybe_unused]] const MaterialExtractionSource& source,
        [[maybe_unused]] renderer::RenderExtensionPayloads& payloads) const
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

    /// @brief エフェクトの拡張固有の入力を抽出する。
    /// @param[in] context 抽出の入力。
    /// @param[in,out] payloads エフェクトの入力が持つ、拡張ごとのペイロードの箱。
    virtual void ExtractEffects([[maybe_unused]] const ExtractionExtensionContext& context,
        [[maybe_unused]] renderer::RenderExtensionPayloads& payloads) const
    {
    }
};

} // namespace fbzz::scene
