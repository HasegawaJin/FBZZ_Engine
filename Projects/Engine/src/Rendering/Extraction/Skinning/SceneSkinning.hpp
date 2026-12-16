/// @file    SceneSkinning.hpp
/// @brief   Scene のコンピュートスキニングの入口。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#pragma once
#include <Engine/Api.hpp>

namespace fbzz::renderer {
class IRenderer;
class ResourceManager;
struct RenderPassOutputs;
}

namespace fbzz::scene {

class Scene;
struct RenderViewInputs;

/// @brief 参照ポーズのハンドルを現在のリソース管理者と照合する。
/// @note 参照姿勢を検証し、既存の変形出力を読むビューでは GPU コマンドの先行実行を試みる。
void PrepareViewSkinning(Scene& scene, renderer::IRenderer& renderer, renderer::ResourceManager& resources);

/// @brief スキン付きモデルが共有する参照ポーズバッファを準備する。
void PrepareReferencePoseBuffers(Scene& scene, renderer::ResourceManager& resources);

/// @brief ボーン変形を 1 フレームに 1 回だけ計算し、静的メッシュと同じ頂点レイアウトへ書き出す。
/// @param[in,out] ctx スキニング要求の出力先を持つビューの文脈。
/// @param[in,out] out スキニングの受領票の書き込み先。
/// @param[in] device GPU 計測の記録と準備済みスキニングの backend 照合に使う描画デバイス。ctx の窓口の実体と同じもの。
/// @note 影の描画より前に実行すること (結果を各パスが共有するため)。
FBZZ_ENGINE_API void ExecuteSkinningComputePass(RenderViewInputs& ctx, renderer::RenderPassOutputs& out, renderer::IRenderer& device);

/// @brief Mesh と AnimatorComponent をキーにした内部キャッシュを破棄する。
/// @note シーン切り替えやリソースリセットの際に呼ぶこと。
FBZZ_ENGINE_API void ReleaseSkinningComputeCaches(renderer::ResourceManager& resources);

} // namespace fbzz::scene
