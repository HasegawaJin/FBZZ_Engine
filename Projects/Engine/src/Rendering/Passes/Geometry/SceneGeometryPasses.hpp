/// @file    SceneGeometryPasses.hpp
/// @brief   Scene に依存する描画準備、材質解決、ジオメトリの抽出補助。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Pipeline/Resources/RenderConstants.hpp>
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <memory>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>
#include <Graphics/Renderer/Visibility/RenderVisibility.hpp>
#include <Engine/Scene/VFX/ParticleCurve.hpp>
#include "Engine/Scene/Hierarchy/Transform.hpp"
#include <Math/Geometry/Frustum.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {

class  GameObject;
struct AnimatorComponent;
struct MaterialSlot;
struct MaterialComponent;
struct ReflectionProbeComponent;
struct LightProbeVolumeComponent;
struct SkinnedMeshRenderer;

/// @note コンピュートスキニング。ボーン変形を 1 フレーム 1 回だけ計算し、静的メッシュと同じ
/// @note 頂点レイアウトへ書き出す。Shadow より前に実行すること (結果を各パスが共有するため)。
FBZZ_ENGINE_API void ExecuteSkinningComputePass            (RenderPassContext& ctx);
/// @note Mesh* / AnimatorComponent* をキーにした内部キャッシュを破棄する。
/// @note シーン切り替えやリソースリセットの際に呼ぶこと。
FBZZ_ENGINE_API void ReleaseSkinningComputeCaches          ();

/// @note ReflectionProbe の動的キューブマップを更新し、メインカメラに最も近い有効プローブを返す。
/// @note 戻り値が nullptr の場合は既存のグローバル IBL をそのまま使う。
FBZZ_ENGINE_API ReflectionProbeComponent* ExecuteReflectionProbeCapturePass(RenderPassContext& ctx);
/// @brief 有効な鏡面ごとの 2D ターゲットをシーン材質の同期前に slot 0 の albedo へ設定する。
FBZZ_ENGINE_API void PrepareSurfaceCaptureMaterials(RenderPassContext& context);
/// @brief 有効な鏡面のみ所有者のワールド姿勢から描画する。主シーンの IBL は変更しない。
FBZZ_ENGINE_API void ExecuteSurfaceCapturePass(RenderPassContext& context);

/// @brief このフレームのライティングが引く Light Probe Volume (最大 2 つ)。
struct LightProbeVolumeSelection {
    struct Entry {
        const GameObject*                owner  = nullptr;
        const LightProbeVolumeComponent* volume = nullptr;
    };
    Entry inner; ///< 小さい箱。外側の上に重なる (t22)
    Entry outer; ///< 大きい箱 (t21)
};
/// @brief 焼きが要るボリュームを probesPerFrame 個ぶん進め、描画に使うボリュームを最大 2 つ選ぶ。
/// @param[in] mainData このフレームの b8。捕捉で描く面にも同じ IBL・天候を効かせるために写す。
/// @return 焼き上がったボリュームのうちカメラに近い 2 つ (箱の中なら距離 0)。小さい方が inner。
/// @note グラフの外で呼ぶ (描画先が RenderGraph 管理外の RT とボリュームのため)。影マップは前フレームの中身を読む。
FBZZ_ENGINE_API LightProbeVolumeSelection ExecuteLightProbeBakePass(RenderPassContext& ctx, const renderer::AdvancedGraphicsCB& mainData);
/// @brief ボリュームの箱と格子を b8 の probeVolumes[i] へ書く。
FBZZ_ENGINE_API void FillLightProbeVolumeConstants(const GameObject& owner, const LightProbeVolumeComponent& volume,
                                   renderer::ProbeVolumeParamsCB& data);
/// @note 主スロット (submesh 0) を同期する。単一マテリアルのオブジェクト向け。
/// @param[in] screenPixels 描く物体の画面上の直径 [px] (EstimateScreenPixels)。テクスチャの品質段の自動選択に使う。0 は不明。
FBZZ_ENGINE_API renderer::Material* SyncMaterial(
    MaterialComponent& mc, renderer::ResourceManager& resources, bool preferSkinnedFallback = false,
    float screenPixels = 0.0f);

/// @note submesh 単位でスロットを同期する。SkinnedMeshRenderer のように 1 GameObject が
/// @note 複数 submesh を描くケースで使う。slotIndex が SlotCount() を超える場合は
/// @note MaterialComponent::SlotAt() が主スロットへフォールバックする。
FBZZ_ENGINE_API renderer::Material* SyncMaterialSlot(
    MaterialComponent& mc, size_t slotIndex, renderer::ResourceManager& resources,
    bool preferSkinnedFallback = false, float screenPixels = 0.0f);

/// @note 抽出呼び出しが不変のアセット・記述子と CPU データを所有し、その後に個別上書き・Sprite の UV・テクスチャ束縛を適用する。
struct PreparedMaterialParams {
    asset::MaterialAsset::AuthoringSnapshotPtr source;
    std::shared_ptr<const renderer::ShaderDescriptor> descriptor;
    renderer::ResourceHandle<renderer::ShaderTag> shader;
    std::string shaderPath;
    uint64_t resourceOwner = 0;
    uint64_t resetVersion = 0;
    uint64_t shaderVersion = 0;
    bool standardDescriptorVerified = false;
    std::vector<uint8_t> bytes;
};
/// @note アセット、シェーダー記述子、資源管理者の世代が一致する場合だけ再利用し、準備結果が無効なら通常の同期を行う。
FBZZ_ENGINE_API renderer::Material* SyncMaterialSlotPrepared(MaterialComponent& mc, size_t slotIndex,
    renderer::ResourceManager& resources, bool preferSkinnedFallback, float screenPixels,
    const PreparedMaterialParams* prepared);

/// @brief メッシュのワールド境界球を画面へ投影した直径 [px]。求められなければ 0。
/// @note 極小カリングと同じ射影の縦倍率 (cullProjScaleY) を使う。NDC の縦 2 が描画先の高さに当たる。
[[nodiscard]] FBZZ_ENGINE_API float EstimateScreenPixels(const RenderPassContext& ctx, const GameObject& go,
                                         const renderer::Mesh& mesh);

FBZZ_ENGINE_API renderer::Material* GetFallbackMaterial(
    renderer::ResourceManager& resources, bool skinned);

FBZZ_ENGINE_API const char* GetFallbackMaterialPath(bool skinned);

FBZZ_ENGINE_API void LogSkinnedSurfaceFallbackWarningOnce(std::string_view shaderPath);

/// @brief AnimatorComponent を自 GO → 親 GO の順に探す。
/// @note 子 GO (submesh ごとの SkinnedMeshRenderer) は AnimatorComponent を持たない。
FBZZ_ENGINE_API AnimatorComponent* FindAnimator(GameObject& go);

/// @brief スロットのブレンド・両面・深度バイアスから PSO を引く。
/// @param[in] slot 深度バイアスと傾斜バイアスは正の値で手前へ寄せる。
/// @note カメラ視点で同じメッシュを描くパスはすべてこちらを通す (バイアスがパス間で食い違うと深度が合わない)。
FBZZ_ENGINE_API renderer::ResourceHandle<renderer::PipelineStateTag> GetOrCreateMaterialPSO(
    renderer::ResourceManager& resources,
    const MaterialSlot&        slot,
    bool                      wireframe = false);

FBZZ_ENGINE_API bool ShouldRenderGameObject(const GameObject& go, fbzz::LayerMask mask);
/// @note シーングローバル天候 (WeatherComponent) の解決結果。既定は「乾いている」。
/// @note b8 を宣言できないシェーダー (Terrain) へ値を手渡すために使う。b8 を持つシェーダーは
/// @note RenderSystem が AdvancedGraphicsCB へ書いた値をそのまま読む。
struct ActiveWeather {
    float wetness      = 0.0f;
    float darkening    = 0.0f;
    float puddleAmount = 0.0f;
};

FBZZ_ENGINE_API ActiveWeather FindActiveWeather(Scene& scene);

/// @note 形状密度の粗い指標。遮蔽登録は別途 Mesh::occlusionRadius と現在の材質被覆を要求する。
[[nodiscard]] FBZZ_ENGINE_API bool IsReliableOccluder(const renderer::Mesh& mesh);

/// @note boundsRadius が 0 なら未確定の半径 0。padding はワールド空間の外接球だけへ加える。
FBZZ_ENGINE_API renderer::WorldBounds ComputeWorldBounds(const Transform& tf, const renderer::Mesh& mesh,
                               float padding = 0.0f);

/// @return 現在のワールド行列の各軸の最大ノルム。非一様・負スケールにも対応する。
FBZZ_ENGINE_API float ComputeWorldBoundsScale(const math::Matrix4& world);
/// @return 選択した材質スロットのワールド空間における葉の変位。境界を解決できない場合は -1 を返し、カリング対象から外す。
/// @note インポーターや GPU のコールバックを起動せず現在の不変設定を読み、スロット上書きは材質同期と同順に適用する。
[[nodiscard]] FBZZ_ENGINE_API float ComputeLeafWindBoundsPadding(const GameObject& go, size_t slotCount);
/// @pre maximumScale はこのワールド行列から求め、両方の値をコールバックなしの同じ抽出で取得すること。
FBZZ_ENGINE_API renderer::WorldBounds ComputeWorldBounds(const math::Matrix4& world, float maximumScale,
                               const renderer::Mesh& mesh, float padding = 0.0f);

/// @brief SkinnedMeshRenderer の全 submesh bounds を 1 つの保守的なワールド球へまとめる。false の場合は CPU bounds 未生成などで安全にカリングできないため、呼び出し側は描画を継続する。
/// @note Transform でなく GameObject を受ける。骨がバインドポーズから大きく離れる構成ではバインドポーズ球が実体と別の場所に残るため、親をたどって Animator を引き、そこに焼かれた «いまの骨の広がり» を使う (AnimatorSystem::UpdateSkinnedBounds)。
FBZZ_ENGINE_API bool ComputeSkinnedWorldBounds(const GameObject& go,
                               const SkinnedMeshRenderer& smr,
                               renderer::WorldBounds& outBounds,
                               float padding = 0.0f);

/// @brief カメラのカリング設定 (距離 / 極小 / 錐台) をこの順で 1 回の bounds 計算から判定し、落とした理由に対応する統計カウンターまでここで加算する。
/// @note パスから個別の判定関数を直接呼ばない理由: (1) Frustum Culling を切ったら全部出ることを保証したいが、パスごとに手書きすると書き漏らす。(2) 統計をパス側で ++ すると判定を足すたびに全パスへ追加が要るため、判定と数え上げは同じ場所に置く。(3) 距離・極小・錐台は同じワールド球を使うため、呼び出し側で分けるとスキンドメッシュの bounds を何度も作り直すことになる。
/// @return false ならこのカメラでは描かない。統計は加算済みなので呼び出し側は continue するだけでよい。
FBZZ_ENGINE_API bool IsMeshVisible(RenderPassContext& ctx,
                   const GameObject& go,
                   const renderer::Mesh& mesh);

FBZZ_ENGINE_API bool IsSkinnedVisible(RenderPassContext& ctx,
                      const GameObject& go,
                      const SkinnedMeshRenderer& smr);

/// @brief 距離カリングの判定だけを単体で行う (ShadowPass 用)。
/// @note 距離で本体を消しても caster を残すと、オブジェクトが無い場所に影だけが落ちる。カリングの中で一番目につく壊れ方なので、同じ距離で揃える。
/// @note 極小オブジェクト判定は共有しない。ShadowPass はシャドウマップのテクセル基準で独自の極小カリングを持ち、そちらの方が影の解像度に即している。
FBZZ_ENGINE_API bool IsWithinCullDistance(const RenderPassContext& ctx,
                          const GameObject& go,
                          const renderer::WorldBounds& bounds);

/// @brief fzmat の mesh_type フィールドから static mesh 専用かを決定する。
/// @note カスタムシェーダーはエンジンコードを触らず mesh_type = "surface"/"skinned"/"any" で対応するメッシュタイプを宣言できるようにするため。
FBZZ_ENGINE_API bool IsSurfaceMaterial(const MaterialSlot& slot);

}
