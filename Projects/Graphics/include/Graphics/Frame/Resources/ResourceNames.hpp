/// @file    ResourceNames.hpp
/// @brief   RenderGraph の資源の ID の定数 (ビュー共通)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>

#include <array>

/// @note RenderGraph の資源は種別つきの ID (GraphResourceId) で申告し、同じ ID で実体を引く。綴りの誤りと種別の取り違えを
/// @note コンパイル時に止めるため、ID はここへ 1 つずつ定数にして、使う側は文字列を書かない (AgentLint の graph-resource-literal)。
/// @note 資源を宣言する側 (ViewPipeline) と引く側 (各パスの Setup / Execute) は同じ定数を使う。名前 (文字列) は構成テキストと Render Pass Viewer に出る。
/// @note レイ追跡だけが使う資源は、RayTracing ディレクトリの RayResourceNames.hpp に置く。
namespace fbzz::renderer::resname {

inline constexpr GraphTargetId OUTPUT{"Output"}; ///< ビューの最終出力 (LDR チェーンの終端)。
inline constexpr GraphTargetId UPSCALE_SRC{"UpscaleSrc"}; ///< アップスケール前の内部解像度での最終色。
inline constexpr GraphTargetId HDR{"HDR"}; ///< トーンマップ前のシーン色 (HDR)。
inline constexpr GraphTargetId LDR{"LDR"}; ///< トーンマップ後の色 (LDR)。
inline constexpr GraphTargetId GBUFFER{"GBuffer"}; ///< ジオメトリバッファ (深度を含む)。
inline constexpr GraphTargetId VELOCITY{"Velocity"}; ///< 画面空間の速度ベクトル。
inline constexpr GraphTextureId BLOOM{"Bloom"}; ///< ブルームの合成前の明部。
inline constexpr GraphTextureId SSAO{"SSAO"}; ///< SSAO のぼかし後の遮蔽率。
inline constexpr GraphTextureId GTAO_RESULT{"GTAOResult"}; ///< GTAO のぼかし後の遮蔽率。
inline constexpr GraphTextureId CONTACT_SHADOW_RESULT{"ContactShadowResult"}; ///< コンタクトシャドウの結果。
inline constexpr GraphTextureId SSR_RESULT{"SSRResult"}; ///< SSR の結果。
inline constexpr GraphTextureId EXTERNAL_REFLECTION_RESULT{"RayReflectionResult"}; ///< 画面空間以外の経路 (拡張) が書く反射の最終結果。合成が読む。
inline constexpr GraphTextureId EXTERNAL_REFLECTION_RAW{"RayReflectionRaw"}; ///< 画面空間以外の経路 (拡張) が書く反射の再構成前の結果。照明合成が読む。
inline constexpr GraphTextureId MOTION_BLUR_RESULT{"MotionBlurResult"}; ///< モーションブラーの結果。
inline constexpr GraphTextureId VOLUMETRIC_RESULT{"VolumetricResult"}; ///< ボリュメトリックライトの合成用の結果。
inline constexpr GraphTextureId VOLUMETRIC_RAW{"VolumetricRaw"}; ///< ボリュメトリックライトのぼかし前の結果。
inline constexpr GraphTextureId LENS_FLARE_SOURCE{"LensFlareSource"}; ///< レンズフレアの入力に使う縮小した明部。
inline constexpr GraphTargetId SELECTION_MASK{"SelectionMask"}; ///< 選択ハイライト用のマスク。
inline constexpr GraphTargetId OUTLINE{"Outline"}; ///< 選択ハイライトのアウトライン合成後の色。
inline constexpr GraphTargetId OBJECT_MASK{"ObjectMask"}; ///< オブジェクトマスク (カスタムポストが参照する)。
/// @brief カスタムポストプロセスが交互に使う中間ターゲット。グラフが所有する一時資源。
inline constexpr std::array<GraphTargetId, 2> CUSTOM_POST_TARGETS{GraphTargetId{"CustomPostProcess0"}, GraphTargetId{"CustomPostProcess1"}};
inline constexpr GraphTargetId DECAL_DEPTH{"DecalDepth"}; ///< デカールが参照する深度のコピー。
inline constexpr GraphTargetId OPAQUE_DEPTH{"OpaqueDepth"}; ///< GBuffer と Forward の不透明物を合わせた深度のコピー (Deferred で Forward の不透明物を照明より先に描く構成だけ)。
inline constexpr GraphTargetId CASCADE_DEBUG{"CascadeDebug"}; ///< 影のカスケードの色を掛けた HDR の作業用コピー (色分け表示を有効にしたときだけ)。
inline constexpr GraphTargetId DECAL_MASK{"DecalMask"}; ///< デカールのマスク。
inline constexpr GraphTextureId SSAO_RAW{"SSAORaw"}; ///< SSAO のぼかし前の遮蔽率。
inline constexpr GraphTextureId GTAO_RAW{"GTAORaw"}; ///< GTAO のぼかし前の遮蔽率。
inline constexpr GraphResourceSeries<TextureTag> BLOOM_CHAIN{"BloomChain"}; ///< ブルームのダウンサンプル連鎖。At(段の番号) で各段 ("BloomChain0" …)。
inline constexpr GraphResourceSeries<TextureTag> BLOOM_UP_CHAIN{"BloomUpChain"}; ///< ブルームの足し戻し連鎖。At(段の番号) で各段 ("BloomUpChain0" …)。
inline constexpr GraphTargetId WATER_MEDIUM_ATLAS{"WaterMediumAtlas"}; ///< 水中媒質のアトラス。
inline constexpr GraphTargetId WATER_INTERFACE{"WaterInterface"}; ///< 水面の境界情報。
inline constexpr GraphTargetId SHADOW_MAP{"ShadowMap"}; ///< 太陽光の影アトラス。
inline constexpr GraphTargetId STATIC_SHADOW_MAP{"StaticShadowMap"}; ///< 太陽光の静的影キャッシュ。
inline constexpr GraphTargetId PUNCTUAL_SHADOW_MAP{"PunctualShadowMap"}; ///< 点光源・スポットライトの影アトラス。
inline constexpr GraphTargetId STATIC_PUNCTUAL_SHADOW_MAP{"StaticPunctualShadowMap"}; ///< 点光源・スポットライトの静的影キャッシュ。
inline constexpr GraphTargetId LIGHT_COOKIE_ATLAS{"LightCookieAtlas"}; ///< ライトクッキーのアトラス。
inline constexpr GraphResourceSeries<RenderTargetTag> TAA_PHASE_HISTORIES{"TaaRawHistory"}; ///< TAA のサンプル位相ごとの履歴 (TaaCycleCB::PHASE_COUNT 枚)。At(n) は n フレーム前の位相で、0 は今フレームに書く面。前フレームから引き継ぐ。

} // namespace fbzz::renderer::resname
