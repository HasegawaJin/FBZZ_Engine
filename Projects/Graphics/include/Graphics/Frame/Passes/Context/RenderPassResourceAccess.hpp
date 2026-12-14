/// @file    RenderPassResourceAccess.hpp
/// @brief   パスの資源アクセス (登録簿と申告済みアクセス)。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraph.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @note Frame 層は Features 層の型を include しない (層の規則 Features -> Frame -> RHI)。ポインターで持つので前方宣言だけでよい。
/// @note 完全な型は、この部品を読むパスの .cpp (Graphics/Features/Pipeline/Resources/RenderResources.hpp) でだけ要る。
struct RenderViewResources;

/// @note グラフの外から引くときの «申告» (空)。申告チェックを素通しにするために使う。
inline const std::vector<renderer::RenderResourceAccess> kOutsideGraphAccesses{};

/// @brief 名前から GPU 資源を引く登録簿と、実行中パスの申告済みアクセス。
/// @note RenderViewInputs が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderPassResourceAccess {
    /// @note 名前 → 実ハンドルの対応表。パイプラインを組む側が毎フレーム埋め、
    /// @note パスは PassResources 越しに «申告した名前» でだけ引く。
    /// @note 組み立て側 (RenderPipeline::Execute が GraphResourceTable::BindTo で) 毎フレーム埋め直す。パスは Execute 中に書かない (パス間の値はブラックボードで渡す)。
    RenderResourceRegistry resourceRegistry; ///< パスが申告した論理名と現在の GPU 資源ハンドルの対応表。
    /// @note 実行中のパスの引き出し口。RenderPipeline が Execute の直前に差し、直後に外す。
    /// @note 自由関数の引数にしないのは、パス本体が 35 本以上の自由関数とヘルパーに
    /// @note 散っていて、署名を全部変えても «申告した名前からしか引けない» という保証
    /// @note (強制しているのは PassResources 自身) が強くならないため。
    /// @note 差し替えるのは RenderPipeline とテストの直接呼び出しだけで、どちらも const でない入力を持つ。const の入力を受けるパスは書かない。
    PassResources* passResources = nullptr; ///< 現在実行中のパスの資源アクセス。グラフ外とパス間では null。
    /// @note ビューごとの資源 (ビュー専用の描画先・定数バッファ・水の媒質の表など)。パスは `ReadPart<RenderViewResources>(ctx)` か、
    /// @note RenderPassWith の Plan / Inputs の `const RenderViewResources&` で読む。
    /// @note ViewPipeline (BuildViewPipeline) が組み立て時に代入する。ViewPipeline を通らない入力 (単体テスト・別ビューの撮影) は自分で代入する (読むだけなら null でも空の資源として読める)。
    RenderViewResources* viewResources = nullptr; ///< このビューの資源への借用ポインター。持ち主は RenderResources。未設定なら null。
    /// @note グラフの外 (反射プローブ捕捉・IBL ベイク・単体テストの直接呼び出し) で Res().Blackboard() が読み書きする領域。
    /// @note グラフの中では RenderPipeline が持つブラックボードが使われ、ここは使われない。
    /// @note Res() が const のまま書き込み可能なブラックボードを渡すので、実体はコンテキストが共有ポインターで持つ (mutable にしない)。
    /// @note 持ち主はこのコンテキスト。コンテキストをコピーするとブラックボードは共有される (コピー同士で同じ領域を見る)。
    std::shared_ptr<RenderBlackboard> outsideGraphBlackboard = std::make_shared<RenderBlackboard>(); ///< グラフ外の呼び出しでパス間の値を保持するブラックボード。常に非 null。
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
            : PassResources{ resourceRegistry, kOutsideGraphAccesses, "<outside graph>", outsideGraphBlackboard.get() };
    }
};

}
