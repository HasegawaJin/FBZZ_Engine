/// @file    RenderExtensionRegistry.hpp
/// @brief   描画の拡張 (Graphics の IRenderExtension と Engine の IRenderExtractionExtension) の一覧を持つ登録簿。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 一覧はプロセスに 1 つ。ホスト (Editor・Standalone) が起動時に 1 回登録し、描画は呼び出しごとに一覧の写しを借りる。
/// @note 何も登録しなければ、拡張が足すパス・計画値・抽出は一切走らない。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Rendering/Extension/IRenderExtractionExtension.hpp>
#include <Graphics/Features/Pipeline/View/IRenderExtension.hpp>
#include <memory>
#include <mutex>
#include <vector>

namespace fbzz::scene {

/// @brief 1 つの機能の、Graphics 側と抽出側の拡張の組。どちらかは null でよい。
struct RenderExtensionSet {
    std::shared_ptr<renderer::IRenderExtension> graphics; ///< ビューの準備・構築に差し込む拡張。
    std::shared_ptr<IRenderExtractionExtension> extraction; ///< 描画入力の抽出に差し込む拡張。
};

/// @brief ある時点の一覧の写し。変更されず、呼び出しの間だけ借りて使う。
struct RenderExtensionSnapshot {
    std::vector<RenderExtensionSet> sets; ///< 登録順の拡張の組。
    std::vector<std::shared_ptr<renderer::IRenderExtension>> graphics; ///< sets のうち Graphics 側が null でないものを並べた一覧。
    std::vector<std::shared_ptr<IRenderExtractionExtension>> extraction; ///< sets のうち抽出側が null でないものを並べた一覧。
};

class RenderExtensionRegistry {
public:
    /// @return プロセスで共有する登録簿。
    [[nodiscard]] FBZZ_ENGINE_API static RenderExtensionRegistry& Instance();

    /// @brief 拡張の組を一覧の末尾へ足す。
    /// @param[in] set 足す組。同じ名前の組が登録済みなら何もしない。
    FBZZ_ENGINE_API void Register(RenderExtensionSet set);

    /// @brief 一覧を丸ごと入れ替え、直前の一覧を返す。
    /// @param[in] sets 新しい一覧。
    /// @return 入れ替え前の一覧。
    [[nodiscard]] FBZZ_ENGINE_API std::vector<RenderExtensionSet> Replace(std::vector<RenderExtensionSet> sets);

    /// @return 現在の一覧の写し。空の一覧でも null にならない。
    [[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<const RenderExtensionSnapshot> Acquire() const;

    /// @param[in] context 当該ビューの描画文脈。
    /// @return 登録された抽出側の拡張のどれかが、拡張固有の入力を要ると答えた場合 true。
    [[nodiscard]] FBZZ_ENGINE_API bool NeedsSceneInputs(const renderer::RenderViewInputs& context) const;

    /// @brief 登録された抽出側の拡張の ExtractMaterial を、登録順に呼ぶ。拡張が無ければ何もしない。
    /// @param[in] source 材質の入力。
    /// @param[in,out] material 通常経路が解決済みの材質。拡張が自分のペイロードと拡張固有の欄を書く。
    FBZZ_ENGINE_API void ExtractMaterial(const MaterialExtractionSource& source, renderer::RenderMaterial& material) const;

    /// @brief 登録された抽出側の拡張の ExtractLights を、登録順に呼ぶ。拡張が無ければ何もしない。
    /// @param[in] context 抽出の入力。
    /// @param[in,out] payloads 光源入力の、拡張ごとのペイロードの箱。
    FBZZ_ENGINE_API void ExtractLights(const ExtractionExtensionContext& context, renderer::RenderExtensionPayloads& payloads) const;

    /// @brief 登録された抽出側の拡張の ExtractEnvironment を、登録順に呼ぶ。拡張が無ければ何もしない。
    /// @param[in] context 抽出の入力。
    /// @param[in,out] payloads 環境入力の、拡張ごとのペイロードの箱。
    FBZZ_ENGINE_API void ExtractEnvironment(const ExtractionExtensionContext& context, renderer::RenderExtensionPayloads& payloads) const;

    /// @brief 登録された抽出側の拡張の ExtractMeshView を、登録順に呼ぶ。拡張が無ければ何もしない。
    /// @param[in] context 抽出の入力。
    /// @param[in] unresolvedLodSources LOD0 の描画物を解決できなかった LODGroup の発生元。
    /// @param[in,out] payloads メッシュのビュー入力の、拡張ごとのペイロードの箱。
    FBZZ_ENGINE_API void ExtractMeshView(const ExtractionExtensionContext& context, std::span<const UnresolvedLodSource> unresolvedLodSources,
        renderer::RenderExtensionPayloads& payloads) const;

    /// @brief 登録された抽出側の拡張の ExtractEffects を、登録順に呼ぶ。拡張が無ければ何もしない。
    /// @param[in] context 抽出の入力。
    /// @param[in] extracted 通常経路が抽出済みのエフェクト入力。
    /// @param[in,out] payloads エフェクト入力の、拡張ごとのペイロードの箱。
    FBZZ_ENGINE_API void ExtractEffects(const ExtractionExtensionContext& context, const renderer::EffectRenderInputs& extracted,
        renderer::RenderExtensionPayloads& payloads) const;

private:
    RenderExtensionRegistry() = default;

    void Rebuild(std::vector<RenderExtensionSet> sets);

    mutable std::mutex m_mutex; ///< m_snapshot の差し替えと写しの取得を守る。
    std::shared_ptr<const RenderExtensionSnapshot> m_snapshot = std::make_shared<RenderExtensionSnapshot>(); ///< 現在の一覧の写し。
};

/// @brief 生きている間だけ一覧を入れ替え、破棄で元に戻す。テストで拡張の有無を切り替えるために使う。
class ScopedRenderExtensions {
public:
    /// @param[in] sets 生きている間の一覧。空にすると、拡張が一切無い状態になる。
    FBZZ_ENGINE_API explicit ScopedRenderExtensions(std::vector<RenderExtensionSet> sets = {});
    FBZZ_ENGINE_API ~ScopedRenderExtensions();
    ScopedRenderExtensions(const ScopedRenderExtensions&) = delete;
    ScopedRenderExtensions& operator=(const ScopedRenderExtensions&) = delete;

private:
    std::vector<RenderExtensionSet> m_previous; ///< 入れ替え前の一覧。
};

} // namespace fbzz::scene
