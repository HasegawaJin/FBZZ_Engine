/// @file    IRenderPass.hpp
/// @brief   レンダーパスの基底インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// RenderPipeline::AddPass<T>() で登録し、Execute 時に RenderGraph へ自動組み込みされる。
///
/// 契約は 4 つ。
///   Name      … グラフ上の名前。プロファイラーと構成テキストにも出る
///   Setup     … 読む / 書くものを申告する «唯一の» 場所
///   IsEnabled … このフレームに載せるか。Execute 冒頭の早期 return は書かない
///   Execute   … 申告した名前からだけ実体を引いて描く
#pragma once
#include "Graphics/Frame/Resources/PassResources.hpp"

#include <string_view>

namespace fbzz::renderer { struct RenderPassOutputs; }

namespace fbzz::scene {

struct RenderViewInputs;

class IRenderPass {
public:
    virtual ~IRenderPass() = default;

    /// @brief グラフ上の名前を返す。プロファイラーと構成テキストにも出る。
    /// @return パス名。
    virtual std::string_view Name() const = 0;

    /// 読み書きするリソースを申告する。RenderGraph の依存解析はここだけを見る。
    /// @param[in,out] builder 読み書きの申告先。
    /// @param[in] ctx このビューの実行文脈。
    virtual void Setup(renderer::PassBuilder& builder, const RenderViewInputs& ctx) const = 0;

    /// false を返すとこのフレームはグラフに載らない。
    /// @note Execute 冒頭の早期 return と分けない理由: 早期 return だとパスはグラフに載ったまま
    ///       依存の鎖を伸ばし続け、デッドパスカリングも効かない。
    virtual bool IsEnabled(const RenderViewInputs& /*ctx*/) const { return true; }

    /// false のとき、出力から到達できなくてもカリングされない (外部副作用が目的のパス)。
    virtual bool AllowCulling() const { return true; }

    /// @brief Setup で申告した名前からだけ資源を引いて描画を記録する。
    /// @param[in,out] resources 申告済みの資源の窓口。
    /// @param[in,out] ctx このビューの入力。
    /// @param[in,out] out 描画統計・スキニングの受領票・静的影キャッシュの結果の書き込み先。
    virtual void Execute(renderer::PassResources& resources, const RenderViewInputs& ctx, renderer::RenderPassOutputs& out) = 0;
};

} // namespace fbzz::scene
