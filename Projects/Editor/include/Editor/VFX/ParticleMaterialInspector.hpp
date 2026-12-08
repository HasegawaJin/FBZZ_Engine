/// @file    ParticleMaterialInspector.hpp
/// @brief   .mat の [particle] テーブル (パーティクルの «見た目») 用 Inspector セクション
/// @author  Hasegawa Jin
/// @date    2026-08-24

#pragma once

#include <string>

namespace fbzz::asset { struct MaterialAssetAuthoring; }
namespace fbzz::renderer { class ResourceManager; class IImGuiRenderer; }

namespace fbzz::editor {

struct FlipbookInspectorState;

/// render_path = "particle" の .mat に対して、見た目一式を編集するセクションを描く。
/// @param[in] projectRoot テクスチャ生成の出力先とパス解決に使う (EditorContext::projectRoot)
/// @param[in,out] resources アトラスの参照解決とテクスチャの読み込みに使う。null ならアトラスを表示しない。
/// @param[in,out] imguiRenderer アトラスの描画用テクスチャ ID を取得する。null ならアトラスを表示しない。
/// @return 値を変更したら true (呼び出し側が dirty 登録と保存を行う)
/// @note ParticleEmitter でなくここに置く: ブレンド・フリップブック・歪み・煙・自己影は
///       素材ごとに共有される見た目で、コンポーネント側にあった頃は差し替えるたびに 34 項目を
///       貼り直し、.mat が毎フレーム上書きして «Inspector で変えても戻る» が起きていた。
bool DrawParticleMaterialInspector(FlipbookInspectorState& flipbook, asset::MaterialAssetAuthoring& material, const std::string& projectRoot,
                                   renderer::ResourceManager* resources = nullptr,
                                   renderer::IImGuiRenderer* imguiRenderer = nullptr);

} // namespace fbzz::editor
