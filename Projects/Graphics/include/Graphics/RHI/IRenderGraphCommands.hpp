/// @file    IRenderGraphCommands.hpp
/// @brief   描画グラフの仕組みがパスの境界で記録する命令 (計画したバリア・撮影のプレビュー) のインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-14
/// @note IRenderer の束ねの 1 つ。呼ぶのは RenderPipeline (バリア) と RenderPassCapture (プレビュー) だけで、描画パスは使わない。
/// @note パスの文脈では RenderPassBinding::graphCommands が持ち、パスが読む窓口 (ViewCore) には出さない。
#pragma once
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include "Graphics/RHI/Commands/GraphBarrier.hpp"
#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include <span>

namespace fbzz::renderer {

class ResourceManager;

class IRenderGraphCommands {
public:
    virtual ~IRenderGraphCommands() = default;

    /// @brief 描画グラフが計画で決めたバリアの並びを記録する。パスの直前と、グラフの最後に呼ばれる。
    /// @param[in] barriers 順に出すバリア。資源は今フレームの実体のハンドル。
    /// @param[in] resources ハンドルを解決する管理器。
    /// @note ここで状態を決めた資源には、束縛のときの自動の遷移を出さない (グラフの外の資源だけを束縛のときに遷移させる)。
    /// @note ヒープへ置いた資源の領域の切り替え (ALIASING) のあと、中身は未定義。前の中身を読んではならない。
    /// @note QUEUE_BEGIN から QUEUE_END までの記録は非同期コンピュートキューへ載る。使えないバックエンドは描画キューのまま記録してよい (絵は変わらない)。
    /// @note 状態を持たないバックエンドは既定の no-op でよい。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html D3D12 Enhanced Barriers
    virtual void SubmitGraphBarriers(std::span<const GraphBarrierCommand>, ResourceManager&) {}

    /// @brief 診断画像を描き、呼び出し前の描画先・ビューポート・シザーへ戻す。
    /// @return 未対応のバックエンドでは false。
    /// @note パス境界でのみ呼ぶ (撮影がパスの直後に結果を写すために使う)。後続の Submit は自身の描画状態を束縛すること。
    virtual bool RenderDebugPreview(const DrawCall&, ResourceHandle<RenderTargetTag>, ResourceManager&) { return false; }
};

} // namespace fbzz::renderer
