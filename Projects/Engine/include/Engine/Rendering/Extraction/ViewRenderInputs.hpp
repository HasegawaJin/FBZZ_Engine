/// @file    ViewRenderInputs.hpp
/// @brief   Scene から Graphics へ描画入力を組み立てて公開する。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <cstddef>
#include <memory>

namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::renderer { struct RenderPassOutputs; }
namespace fbzz::scene {
class Scene;
struct EntityID;
struct RenderViewInputs;
namespace render_extraction_detail { class RenderMaterialResolver; }
/// @brief 同じフレームの複数ビューでメッシュ候補だけを共有する一時領域。
/// @note 呼び出し元がフレーム末尾で破棄し、描画中に Scene を変更するスクリプトがある場合は使わない。
/// @note 退役後も各 snapshot が共通姿勢の所有権を保持する。材質・選択・変形入力はビューごとに解決する。
/// @see Docs/design/runtime-workset-optimization.md
struct RenderFrameGeometryCache {
    const Scene* scene = nullptr; ///< キャッシュが対象とする Scene の非所有参照。
    const renderer::ResourceManager* resources = nullptr; ///< ハンドルの所有元を照合する資源管理器の非所有参照。
    uint64_t frameStamp = 0; ///< 同一フレームのビューに限定して再利用するための描画フレーム番号。
    renderer::ResourceEpoch resourceEpoch; ///< 資源管理器のリセット後に古いハンドルを再利用しないための世代の印。
    bool rayTracingInputs = false; ///< レイ描画専用のメッシュ入力を含めて抽出したか。
    renderer::ResourceHandle<renderer::ConstantBufferTag> identityPalette; ///< 骨変換を持たない場合に使う単位行列パレットの資源ハンドル。
    std::shared_ptr<const renderer::RenderInputs> geometry; ///< ビュー間で共有する不変のジオメトリスナップショット。
    std::vector<std::shared_ptr<renderer::RenderMeshGeometry>> itemGeometry; ///< フレーム内で共有する形状への参照。
    std::shared_ptr<render_extraction_detail::RenderMaterialResolver> materialResolver; ///< フレーム内で材質の解決結果を共有する。
    uint64_t staticGeometryRevision = 0; ///< 静的メッシュ入力を構築した版。異なる版の抽出結果は再利用しない。
    size_t skinnedObjectBegin = 0; ///< geometry のオブジェクト配列で、スキンドメッシュが始まる添字。geometry と同時に更新する。
    size_t skinnedObjectEnd = 0; ///< geometry のオブジェクト配列で、スキンドメッシュの末尾の次を指す添字。
};
/// @note シーンの更新・抽出スレッドで MeshRenderer への書き込み後に呼ぶ。コンポーネントへの参照を保持せずにキャッシュを無効化する。
/// @note 直接のフィールド更新も、次の形状構築時に現在の入力を照合して検出する。
/// @see Docs/design/static-mesh-render-reuse.md
FBZZ_ENGINE_API void InvalidateCachedMeshInputs(Scene& scene, EntityID entity);
/// @return 品質要求用の投影直径 [px]。境界・射影が不明なら 0 (最高品質)。
[[nodiscard]] FBZZ_ENGINE_API float EstimateRenderTexturePixels(const renderer::RenderObject& object,
    const renderer::RenderMeshItem& item, const math::Vector3& cameraPosition,
    float projectionScaleY, uint32_t height, bool orthographic);

/// @note 材質・テクスチャを解決してから const としてパスへ公開する。GPU スキニング完了後に呼ぶ。
FBZZ_ENGINE_API void PrepareViewRenderInputs(RenderViewInputs& context, renderer::RenderPassOutputs& out, RenderFrameGeometryCache* frameGeometry = nullptr);

}
