/// @file    OcclusionBlackboardKeys.hpp
/// @brief   GPU 遮蔽カリングの作業領域と準備完了を、パス間へ渡すブラックボードキー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

#include <cstdint>
#include <vector>

namespace fbzz::renderer::bbkey {

/// @note 書き手は OccluderDepthPass、読み手は OcclusionHiZPass・MeshOcclusionPass と GBuffer 描画を行うパス。
inline constexpr BlackboardKey<bool> OCCLUDER_DEPTH_READY{ "occluderDepthReady" }; ///< 当該ビューの GPU 遮蔽深度を読み取れるかどうか。
/// @note 書き手は OccluderDepthPass (描いた項目だけ true)。毎フレーム空から詰め直す。
inline constexpr BlackboardKey<std::vector<bool>> OCCLUDER_ITEMS{ "occluderItems" }; ///< メッシュ項目ごとに GPU 遮蔽深度へ描く候補かどうかを示す列。
/// @note 書き手は MeshOcclusionPass。要素が UINT32_MAX の項目は間接引数を持たない。毎フレーム空から詰め直す。
inline constexpr BlackboardKey<std::vector<uint32_t>> OCCLUSION_MESH_ARGUMENTS{ "occlusionMeshArguments" }; ///< スナップショットのメッシュ項目をグラフの間接引数行へ対応付ける添字列。
/// @note 書き手は MeshOcclusionPass (全 false で詰める) と、間接引数で描くパス (描いた物体を true にして統計へ 1 度だけ計上する)。
inline constexpr BlackboardKey<std::vector<bool>> OCCLUSION_COUNTED{ "occlusionCounted" }; ///< RenderInputs::Objects() の添字ごとに GPU 遮蔽の統計へ計上したかどうかを示す列。

/// @note 書き手は OcclusionHiZPass (画面サイズが一致して Hi-Z を作れたときだけ。書かなければ無効ハンドル)。毎 Execute の最初に無効へ戻す。
/// @note 読み手は MeshOcclusionPass と、Hi-Z を使って描くパス (GBuffer・Forward の不透明)。グラフ資源 OCCLUSION_HIZ は依存と状態遷移の申告に使い、実体のハンドルはこちらで渡す。
inline constexpr BlackboardKey<ResourceHandle<StructuredBufferTag>> OCCLUSION_HIZ_BUFFER{ "occlusionHiZBuffer" }; ///< 遮蔽判定が読む Hi-Z (深度の階層) のバッファ。
/// @note 書き手は MeshOcclusionPass (判定のディスパッチが成功したときだけ。書かなければ無効ハンドル)。毎 Execute の最初に無効へ戻す。
/// @note 読み手は GBuffer・Forward の不透明・Deferred の Forward 不透明パス。グラフ資源 OCCLUSION_DRAW_ARGUMENTS は依存の申告に使い、実体のハンドルはこちらで渡す。
inline constexpr BlackboardKey<ResourceHandle<StructuredBufferTag>> OCCLUSION_ARGUMENTS_BUFFER{ "occlusionArgumentsBuffer" }; ///< 遮蔽判定の結果 (間接描画の引数) を持つバッファ。

/// @brief 間接引数でメッシュを描くパスが、GPU 遮蔽の作業領域を使うと申告する。
/// @param[in,out] builder 申告先。
/// @note 計上済みの列を更新するので ReadWrite になる。書き手が載らない構成でも Plan は失敗しない。
inline void DeclareOcclusionWorkspaceUse(PassBuilder& builder)
{
    builder.ReadBlackboardIfWritten(OCCLUDER_DEPTH_READY)
           .ReadBlackboardIfWritten(OCCLUDER_ITEMS)
           .ReadBlackboardIfWritten(OCCLUSION_MESH_ARGUMENTS)
           .ReadWriteBlackboard(OCCLUSION_COUNTED);
}

}
