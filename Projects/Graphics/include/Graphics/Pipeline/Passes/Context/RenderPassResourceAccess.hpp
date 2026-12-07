/// @file    RenderPassResourceAccess.hpp
/// @brief   パスの資源アクセス (登録簿と申告済みアクセス)。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Renderer/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/Renderer/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Pipeline/Resources/PassResources.hpp>
#include <Graphics/RenderGraph/RenderGraph.hpp>
#include <Graphics/Effects/Animation/RenderSkinningInput.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @note グラフの外から引くときの «申告» (空)。申告チェックを素通しにするために使う。
inline const std::vector<renderer::RenderGraph::ResourceAccess> kOutsideGraphAccesses{};

/// @brief 名前から GPU 資源を引く登録簿と、実行中パスの申告済みアクセス。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderPassResourceAccess {
    /// @note 名前 → 実ハンドルの対応表。パイプラインを組む側が毎フレーム埋め、
    /// @note パスは PassResources 越しに «申告した名前» でだけ引く。
    RenderResourceRegistry resourceRegistry; ///< パスが申告した論理名と現在の GPU 資源ハンドルの対応表。
    /// @note 実行中のパスの引き出し口。RenderPipeline が Execute の直前に差し、直後に外す。
    /// @note 自由関数の引数にしないのは、パス本体が 35 本以上の自由関数とヘルパーに
    /// @note 散っていて、署名を全部変えても «申告した名前からしか引けない» という保証
    /// @note (強制しているのは PassResources 自身) が強くならないため。
    PassResources* passResources = nullptr; ///< 現在実行中のパスの資源アクセス。グラフ外とパス間では null。
    /// @note グラフの外 (反射プローブ捕捉・IBL ベイク・単体テストの直接呼び出し) で Res().Blackboard() が読み書きする領域。
    /// @note グラフの中では RenderPipeline が持つブラックボードが使われ、ここは使われない。
    mutable RenderBlackboard outsideGraphBlackboard; ///< グラフ外の呼び出しでパス間の値を保持するブラックボード。
    /// @note 名前から実体を引く。パス実行中は «申告した名前しか引けない» PassResources を通す。
    /// @note グラフの外から呼ばれる処理 (反射プローブ捕捉・空のキャプチャ・IBL ベイク) は
    /// @note 申告する相手が居ないので登録簿を直接引く。
    /// @note 以前は *passResources を無条件に返しており、グラフ外の呼び出しが null 参照に
    /// @note なっていた。ExecuteReflectionProbeCapturePass がそこを踏み、影マップを引けず
    /// @note «プローブが真っ黒 = 環境光が死ぬ» という形で出た。
    [[nodiscard]] PassResources Res() const
    {
        return passResources
            ? *passResources
            : PassResources{ resourceRegistry, kOutsideGraphAccesses, "<outside graph>", &outsideGraphBlackboard };
    }
};

}
