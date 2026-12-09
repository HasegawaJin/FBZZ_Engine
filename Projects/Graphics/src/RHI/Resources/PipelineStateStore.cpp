/// @file    PipelineStateStore.cpp
/// @brief   PipelineStateStore の実装: PSO を作って登録簿のプールへ載せる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Resources/PipelineStateStore.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include <utility>

namespace fbzz::renderer {

// PSO (パイプラインステートオブジェクト: シェーダーや描画設定をひとまとめにして GPU に渡す設定の束) を作る窓口を、
// リソース管理 (ResourceManager) に結び付ける。実際の登録先は管理側が持つ登録簿を使う。
PipelineStateStore::PipelineStateStore(ResourceManager& manager)
    : m_registry(manager)
{
}

// 描画 API 側に PSO を作らせ、登録簿へ入れてハンドル (実体の代わりに持ち歩く番号) を返す。
// 呼び出し元のファイル名と行番号も渡し、リソースのリーク調査で作った場所が分かるようにする。
ResourceHandle<PipelineStateTag> PipelineStateStore::Create(const PipelineStateDesc& desc, Where where)
{
    // PSO は状態の束で、専有メモリと呼べる実体を持たない。
    // 第 3 引数のバイト数は 0。PSO は GPU メモリの使用量として数えない。
    return m_registry.m_pipelineStates.Insert(m_registry.m_renderer.CreateNativePipelineState(desc), 0,
                                   "PipelineState", where.file_name(), static_cast<int>(where.line()));
}

} // namespace fbzz::renderer
