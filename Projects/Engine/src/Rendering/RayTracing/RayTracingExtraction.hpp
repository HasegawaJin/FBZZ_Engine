/// @file    RayTracingExtraction.hpp
/// @brief   RayTracing 拡張の抽出側が、材質・光源・環境・エフェクトの RT 入力を作る内部の境界。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note RayTracingExtractionExtension だけが呼ぶ。Engine の資産データ (材質アセット・シーンのコンポーネント) から
/// @note       Graphics の RT の型 (RayRenderPayloads.hpp) を組み立てる。通常経路の抽出はここを知らない。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Engine/Rendering/Extension/IRenderExtractionExtension.hpp>
#include <cstdint>

namespace fbzz::renderer {
struct RayEffectPayload;
struct RayLightingPayload;
struct RayEnvironmentInput;
}

namespace fbzz::scene::ray_tracing_extraction_detail {

/// @brief 材質の RT 用の表面・被覆能力を抽出し、通常経路が読む 3 つの欄 (切り抜き・被覆・G-buffer の印) へも写す。
/// @param[in] input 材質の入力。
/// @param[in,out] material 通常経路が解決済みの材質。RT のペイロードと、拡張が決める欄を書く。
void ExtractRayMaterial(const MaterialExtractionSource& input, renderer::RenderMaterial& material);

/// @brief シーンの全光源 (コンポーネント・粒子・昼夜サイクルの空) から、ラスタの上限に依存しない RT 用光源を集める。
/// @param[in] context 抽出の入力。settings は null でないこと。
/// @param[in,out] output 光源の RT 入力。完全性 (complete) を true にして、光源を追記する。
void ExtractRayLights(const ExtractionExtensionContext& context, renderer::RayLightingPayload& output);

/// @brief 環境光コンポーネントの生の HDR キューブから、RT 用の環境入力を作る。環境光が無ければ output を変更しない。
/// @param[in] context 抽出の入力。resources は null でないこと。
/// @param[in,out] output 環境光の RT 入力。
void ExtractRayEnvironment(const ExtractionExtensionContext& context, renderer::RayEnvironmentInput& output);

/// @brief 環境の RT 入力が使う CPU 放射輝度のキャッシュを捨てる。実験機能の許可が外れたときに呼ぶ。
void ResetRayEnvironmentCache();

/// @brief レイで描けない繊維の発生元を集める。形状の有無は CPU 上の個数と、抽出済みの地形の描画件数で確認する。
/// @param[in,out] scene 抽出元のシーン。
/// @param[in,out] resources 繊維の材質キャッシュを持つ資源の管理器。
/// @param[in] extracted 通常経路が抽出済みのエフェクト入力。
/// @param[in,out] output エフェクトの RT 入力。発生元を追記する。
/// @param[in] frameCount 現在のフレーム番号。材質キャッシュの最終使用フレームに使う。
void ExtractRayFiberSources(Scene& scene, renderer::ResourceManager& resources,
    const renderer::EffectRenderInputs& extracted, renderer::RayEffectPayload& output, uint64_t frameCount);

/// @brief レイで描けない粒子の発生元を集める。CPU から GPU の生存数は取得できないため、描画可能数が正なら数える。
/// @param[in] scene 抽出元のシーン。
/// @param[in,out] output エフェクトの RT 入力。発生元を追記する。
void ExtractRayParticleSources(const Scene& scene, renderer::RayEffectPayload& output);

} // namespace fbzz::scene::ray_tracing_extraction_detail
