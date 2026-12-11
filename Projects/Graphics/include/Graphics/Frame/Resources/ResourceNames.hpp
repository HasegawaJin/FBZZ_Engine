/// @file    ResourceNames.hpp
/// @brief   RenderGraph の資源名の定数 (ビュー共通)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <array>
#include <cstddef>
#include <string>
#include <string_view>

/// @note RenderGraph の資源は文字列名で申告し、名前で引く。綴りを誤るとグラフの計画を立てる段階まで
/// @note 気付けないため、名前はここへ 1 つずつ定数にして使う側はリテラルを書かない。
/// @note 資源を宣言する側 (ViewPipeline) と引く側 (各パスの Setup / Execute) は同じ定数を使う。
/// @note レイ追跡だけが使う資源名は、RayTracing ディレクトリの RayResourceNames.hpp に置く。
namespace fbzz::renderer::resname {

inline constexpr std::string_view OUTPUT = "Output"; ///< ビューの最終出力 (LDR チェーンの終端)。
inline constexpr std::string_view UPSCALE_SRC = "UpscaleSrc"; ///< アップスケール前の内部解像度での最終色。
inline constexpr std::string_view HDR = "HDR"; ///< トーンマップ前のシーン色 (HDR)。
inline constexpr std::string_view LDR = "LDR"; ///< トーンマップ後の色 (LDR)。
inline constexpr std::string_view GBUFFER = "GBuffer"; ///< ジオメトリバッファ (深度を含む)。
inline constexpr std::string_view VELOCITY = "Velocity"; ///< 画面空間の速度ベクトル。
inline constexpr std::string_view BLOOM = "Bloom"; ///< ブルームの合成前の明部。
inline constexpr std::string_view SSAO = "SSAO"; ///< SSAO のぼかし後の遮蔽率。
inline constexpr std::string_view GTAO_RESULT = "GTAOResult"; ///< GTAO のぼかし後の遮蔽率。
inline constexpr std::string_view CONTACT_SHADOW_RESULT = "ContactShadowResult"; ///< コンタクトシャドウの結果。
inline constexpr std::string_view SSR_RESULT = "SSRResult"; ///< SSR の結果。
inline constexpr std::string_view EXTERNAL_REFLECTION_RESULT = "RayReflectionResult"; ///< 画面空間以外の経路 (拡張) が書く反射の最終結果。合成が読む。
inline constexpr std::string_view EXTERNAL_REFLECTION_RAW = "RayReflectionRaw"; ///< 画面空間以外の経路 (拡張) が書く反射の再構成前の結果。照明合成が読む。
inline constexpr std::string_view MOTION_BLUR_RESULT = "MotionBlurResult"; ///< モーションブラーの結果。
inline constexpr std::string_view VOLUMETRIC_RESULT = "VolumetricResult"; ///< ボリュメトリックライトの合成用の結果。
inline constexpr std::string_view VOLUMETRIC_RAW = "VolumetricRaw"; ///< ボリュメトリックライトのぼかし前の結果。
inline constexpr std::string_view LENS_FLARE_SOURCE = "LensFlareSource"; ///< レンズフレアの入力に使う縮小した明部。
inline constexpr std::string_view SELECTION_MASK = "SelectionMask"; ///< 選択ハイライト用のマスク。
inline constexpr std::string_view OUTLINE = "Outline"; ///< 選択ハイライトのアウトライン合成後の色。
inline constexpr std::string_view OBJECT_MASK = "ObjectMask"; ///< オブジェクトマスク (カスタムポストが参照する)。
/// @brief カスタムポストプロセスが交互に使う中間ターゲットの資源名。グラフが所有する一時資源。
inline constexpr std::array<std::string_view, 2> CUSTOM_POST_TARGETS{"CustomPostProcess0", "CustomPostProcess1"};
inline constexpr std::string_view DECAL_DEPTH = "DecalDepth"; ///< デカールが参照する深度のコピー。
inline constexpr std::string_view DECAL_MASK = "DecalMask"; ///< デカールのマスク。
inline constexpr std::string_view SSAO_RAW = "SSAORaw"; ///< SSAO のぼかし前の遮蔽率。
inline constexpr std::string_view GTAO_RAW = "GTAORaw"; ///< GTAO のぼかし前の遮蔽率。
inline constexpr std::string_view BLOOM_CHAIN_PREFIX = "BloomChain"; ///< ブルームのダウンサンプル連鎖の名前の前半。後ろに段の番号を付ける。
inline constexpr std::string_view BLOOM_UP_CHAIN_PREFIX = "BloomUpChain"; ///< ブルームの足し戻し連鎖の名前の前半。後ろに段の番号を付ける。
inline constexpr std::string_view WATER_MEDIUM_ATLAS = "WaterMediumAtlas"; ///< 水中媒質のアトラス。
inline constexpr std::string_view WATER_INTERFACE = "WaterInterface"; ///< 水面の境界情報。
inline constexpr std::string_view SHADOW_MAP = "ShadowMap"; ///< 太陽光の影アトラス。
inline constexpr std::string_view STATIC_SHADOW_MAP = "StaticShadowMap"; ///< 太陽光の静的影キャッシュ。
inline constexpr std::string_view PUNCTUAL_SHADOW_MAP = "PunctualShadowMap"; ///< 点光源・スポットライトの影アトラス。
inline constexpr std::string_view STATIC_PUNCTUAL_SHADOW_MAP = "StaticPunctualShadowMap"; ///< 点光源・スポットライトの静的影キャッシュ。
inline constexpr std::string_view LIGHT_COOKIE_ATLAS = "LightCookieAtlas"; ///< ライトクッキーのアトラス。

} // namespace fbzz::renderer::resname

namespace fbzz::renderer {

/// @brief 添字付きの資源名 ("RayReadBuffer0" など) を作る。
/// @param[in] prefix 添字を除いた名前。resname の *_PREFIX を渡す。
/// @param[in] index 添字。
/// @return prefix の後ろに 10 進の添字を連結した名前。
[[nodiscard]] inline std::string IndexedResourceName(std::string_view prefix, std::size_t index)
{
    std::string name(prefix);
    name += std::to_string(index);
    return name;
}

} // namespace fbzz::renderer
