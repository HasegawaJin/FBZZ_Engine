/// @file    ViewPreparation.hpp
/// @brief   抽出済みの境界・照明から描画定数を作る Graphics の入口。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/View/IRenderExtension.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/RHI/IRendererInfo.hpp>
#include <functional>

namespace fbzz::renderer {

struct RenderPassOutputs;

/// @brief 描画計画の準備で読む、ビュー間で共有する資源。
struct ViewPlanShared {
    const CommonRenderResources& common; ///< 全ビューで共有する描画資源。
};

/// @brief 描画計画の準備の任意設定。
struct ViewPlanOptions {
    bool experimentalFeaturesEnabled = false; ///< ホストが当該セッションで実験機能を許可したか。拡張へそのまま渡す。
    RenderExtensionList extensions{}; ///< 登録された描画拡張の一覧。省略時は拡張なし。
};

/// @note PrepareViewResources 後に呼ぶ。資源の世代・寸法と必須の Raster 経路を確認し、view に保存する。
/// @note RASTER 以外の描画方式 (レイトレーシングなど) の準備状況と被覆は、extensions の ResolveRenderMode が自分の状態から決める。
/// @note       拡張が無い、または引き受けなければ RASTER へ戻し、fallbackReason に RENDER_MODE_EXTENSION_UNAVAILABLE を返す。
/// @param[in] shared ビュー間で共有する描画資源。
/// @param[in] options 実験機能の許可と、登録された描画拡張の一覧。省略時は実験機能なし・拡張なし。
/// @return view.renderPlan への参照。対象ビューの次回の計画更新で内容が変わる。
[[nodiscard]] FBZZ_GRAPHICS_API const ResolvedRenderPlan& PrepareViewRenderPlan(ResourceManager& resources,
    const IRendererInfo& info, const RenderSettings& settings, RenderViewResources& view,
    const ViewPlanShared& shared, const ViewPlanOptions& options = {});

/// @brief このビューの TAA サンプルを選び、カメラのジッターを設定する。
/// @param[in,out] context TAA の設定を読み、NDC のジッター量を更新する。
/// @param[in,out] view 描画寸法を読み、サンプル番号を進める。TAA 無効時は番号と履歴をリセットする。
FBZZ_GRAPHICS_API void PrepareViewJitter(RenderViewInputs& context, RenderViewResources& view);

/// @brief 抽出済みの点・スポット・形状ライトを、描画パスの照明経路へ接続する。
/// @param[in,out] context ライトとビューの設定を読み、照明モードと定数バッファを更新する。
/// @param[in] plan レンダーグラフで実行できる照明経路を確定したビュー構成。
/// @param[in] applicationFrame 時間方向サンプリングに使うアプリケーションのフレーム番号。
FBZZ_GRAPHICS_API void PrepareViewPunctualLighting(RenderViewInputs& context, const ResolvedRenderPlan& plan,
    uint64_t applicationFrame);

struct ShadowBounds {
    math::Vector3 center = math::Vector3::ZERO; ///< 影の描画候補を包む球の中心（ワールド座標）。
    float radius = 0.0f; ///< 影の描画候補を包む球の半径（ワールド単位）。
    bool valid = false; ///< 描画候補から有効な境界球を算出できたか。
    uint64_t terrainRevision = 0; ///< 境界の計算に使用した地形の変更世代。
};
struct PreparedShadows {
    ShadowCascade cascades[kMaxShadowCascades]{}; ///< ビューから近い順に並ぶカスケードの投影と描画領域。
    int count = 0; ///< cascades の有効要素数。
    math::Matrix4 lightVP; ///< 光源から見たビュー射影行列。
    math::Matrix4 lightView; ///< ワールド座標を光源のビュー空間に移す行列。
    math::Vector3 lightPos; ///< 影の投影に用いる光源のワールド位置。
};
/// @brief カスケードシャドウの到達距離・バイアス・キャッシュ用の余白の指定。
struct ShadowFit {
    float distance = 0.0f; ///< 影の最大到達距離。0 以下なら設定の自動値を使う。
    float bias = 0.0f; ///< 影のバイアスの倍率。
    bool padCachedCascades = false; ///< true ならキャッシュ対象の投影に再利用用の余白を加える。
};
/// @param[in] bounds ワールド空間の描画候補を覆う球。半径は正であること。
/// @param[in] fit 到達距離・バイアスと、キャッシュ対象の余白の指定。
FBZZ_GRAPHICS_API PreparedShadows PrepareShadows(const Camera& camera, const RenderSettings& settings,
    const ShadowBounds& bounds, const math::Vector3& lightDirection, const ShadowFit& fit);
/// @brief 遠景カスケードの再利用判定の対象 (フレーム番号とカスケード番号)。
struct CascadeSlot {
    uint64_t frame = 0; ///< 今のフレーム番号。
    int index = 0; ///< 判定するカスケードの番号。
};
/// @return 再利用するときは true。対応する投影も前回の深度とそろえる。
FBZZ_GRAPHICS_API bool PrepareShadowCascadeCache(ShadowCascadeCache& cache, PreparedShadows& shadows,
    const Camera& camera, const math::Vector3& lightDirection, const FarShadowCacheKey& key, const CascadeSlot& slot);
/// @brief ビューの出力とシェーダーに対応する画面空間パスを準備する。
struct ScreenSpaceViewEffects {
    const char* objectMaskDisabledReason = nullptr; ///< マスクを実行できない理由。
    float ambientOcclusionStrength = 0.0f; ///< 合成で使う AO の強さ。
    float contactShadowStrength = 0.0f; ///< 合成で使うコンタクトシャドウの強さ。
};
[[nodiscard]] FBZZ_GRAPHICS_API ScreenSpaceViewEffects PrepareScreenSpaceViewEffects(RenderViewInputs& context,
    const RenderViewResources& view, bool previewSelection, uint64_t frame);

/// @brief ローカル光源の静的な影の再利用面を用意する。
FBZZ_GRAPHICS_API void PrepareViewPunctualShadowCache(RenderViewInputs& context, RenderViewResources& view);

/// @brief 静的遠方影のキャッシュを準備するための入力。
struct DirectionalShadowCacheInput {
    const Camera& camera; ///< 影を作るカメラ。
    const RenderSettings& settings; ///< 描画設定。
    const CommonRenderResources& shared; ///< ビュー間で共有する描画資源。
    const ShadowBounds& bounds; ///< 影の描画候補を包む球。
    const math::Vector3& lightDirection; ///< 平行光源の向き。
    ShadowFit fit; ///< 到達距離とバイアス。余白の指定 (padCachedCascades) は使わない。
    const FarShadowCacheKey* key; ///< キャッシュの鍵。nullptr ならキャッシュを使わない。
    uint64_t frame; ///< 今のフレーム番号。
};
/// @brief 静的遠方影の確保とカスケード再利用を決める。
[[nodiscard]] FBZZ_GRAPHICS_API StaticShadowCacheView PrepareViewDirectionalShadowCache(ResourceManager& resources,
    RenderViewResources& view, const DirectionalShadowCacheInput& input, PreparedShadows& shadows);

struct AdvancedViewInput {
    bool dynamicIblReady = false; ///< ビューの照明で動的環境マップを参照できるか。
    float reflectionProbeIntensity = 1.0f; ///< 選択した反射プローブの照明への寄与を調整する倍率。
    int dynamicIblMipCount = 0; ///< 動的環境マップで参照できるミップレベル数。
    float screenAoStrength = 0.0f; ///< スクリーン空間の環境遮蔽を合成する強さ。
    float screenContactShadowStrength = 0.0f; ///< スクリーン空間の接触影を合成する強さ。
    float weatherWetness = 0.0f; ///< 天候による表面の濡れの度合い。
    float weatherDarkening = 0.0f; ///< 濡れた面の色を暗くする強さ。
    float weatherPuddle = 0.0f; ///< 水たまりの見え方に適用する天候の寄与。
};
/// @note Probe のアセット更新はホスト側で同期実行する。コールバックは保持しない。
FBZZ_GRAPHICS_API void PrepareAdvancedConstants(RenderViewInputs& context, RenderViewResources& view,
    const AdvancedViewInput& input,
    const std::function<void(AdvancedGraphicsCB&)>& prepareProbes = {});

/// @pre Reflection の記録可否が確定した TAA 実行直前に呼ぶ。
/// @note provider 変更・非連続フレームでは現在の画像だけで履歴を再開する。画素別 RT motion は別契約。
/// @note 先行 Draw/Dispatch が確保した定数は IConstantBuffer の immutable submit snapshot により変更されない。
/// @param[in,out] passResources 前段の結果 (レイ反射・SSR の合図) を読むための、実行中のパスの資源。
/// @param[in,out] resources feedback を書く定数バッファの更新先。
/// @param[in] screenSpace 外部の反射解決の計画 (履歴の連続性の照合に使う)。
/// @param[in] frameStamp このビューが属する資源フレームの番号。
/// @param[in] taa TAA の設定 (feedback)。
/// @param[in,out] view TAA の履歴を持つビュー。
FBZZ_GRAPHICS_API void PrepareTaaProviderHistory(PassResources& passResources, ResourceManager& resources,
    const RenderScreenSpaceState& screenSpace, uint64_t frameStamp, const TAASettings& taa, RenderViewResources& view);

/// @brief Graphics が所有するビュー出力とパスの実行状態を設定する。
FBZZ_GRAPHICS_API void PrepareViewPassContext(RenderViewInputs& context, RenderViewResources& view);

/// @brief Scene から渡された照明と影の準備結果を結合し、ビューの光源バッファを更新する。
FBZZ_GRAPHICS_API void PrepareViewLighting(RenderViewInputs& context, RenderViewResources& view,
    RenderLightingInput&& lighting, const PreparedShadows& shadows, uint64_t frame);

/// @brief ビューごとの点光源シャドウのタイル割当を取得する。個別割当モードでは nullptr を返す。
[[nodiscard]] FBZZ_GRAPHICS_API PunctualShadowTileHistory* ViewPunctualShadowHistory(RenderViewResources& view);

/// @brief ビューの履歴と影キャッシュを今回の描画結果で確定する。
FBZZ_GRAPHICS_API void CommitViewRenderState(const RenderPassOutputs& out, RenderViewResources& view, bool graphExecuted);
}
