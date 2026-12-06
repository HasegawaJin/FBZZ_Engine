/// @file    IRenderPass.hpp
/// @brief   レンダーパスの基底インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-06-18

/// @note RenderPipeline::AddPass<T>() で登録し、Execute 時に RenderGraph へ自動組み込みされる。

/// @note 契約は 4 つ。
/// @note Name      … グラフ上の名前。プロファイラーと構成テキストにも出る
/// @note Setup     … 読む / 書くものを申告する «唯一の» 場所
/// @note IsEnabled … このフレームに載せるか。Execute 冒頭の早期 return は書かない
/// @note Execute   … 申告した名前からだけ実体を引いて描く
#pragma once
#include "Graphics/Pipeline/Resources/PassResources.hpp"

#include <string_view>

namespace fbzz::renderer {

struct RenderPassContext;

/// @brief パスが GPU 遮蔽カリングの深度として使える深度を、どの段階で書くか。
/// @note 遮蔽カリングは実行計画に含まれるパスの組から、遮蔽物の深度の出どころ (メッシュ / 地形、
/// @note GBuffer / フォワード) を決める。パス名の文字列比較にすると改名で黙って外れるため、
/// @note パス自身が宣言する。
enum class OcclusionDepthRole {
    NONE,              ///< 遮蔽物の深度を書かない。
    MESH_GBUFFER,      ///< ディファード経路のメッシュ GBuffer 描画。深度コピーと組で有効になる。
    MESH_FORWARD,      ///< フォワード描画のメッシュ不透明パス。
    TERRAIN_GBUFFER,   ///< ディファード経路の地形 GBuffer 描画。深度コピーと組で有効になる。
    TERRAIN_FORWARD,   ///< フォワード描画の地形パス。
    DEFERRED_DEPTH_COPY, ///< ディファード経路の深度コピー。MESH_GBUFFER / TERRAIN_GBUFFER を有効にする条件。
};

class IRenderPass {
public:
    virtual ~IRenderPass() = default;

    virtual std::string_view Name() const = 0;

    /// @note 読み書きするリソースを申告する。RenderGraph の依存解析はここだけを見る。
    virtual void Setup(PassBuilder& builder, const RenderPassContext& ctx) const = 0;

    /// @note false を返すとこのフレームはグラフに載らない。
    /// @note Execute 冒頭の早期 return と分けない理由: 早期 return だとパスはグラフに載ったまま
    /// @note 依存の鎖を伸ばし続け、デッドパスカリングも効かない。
    virtual bool IsEnabled(const RenderPassContext& /*ctx*/) const { return true; }

    /// @note false のとき、出力から到達できなくてもカリングされない (外部副作用が目的のパス)。
    virtual bool AllowCulling() const { return true; }

    /// @note 遮蔽カリングの深度をどの段階で書くパスかを宣言する。既定は書かない。
    virtual OcclusionDepthRole GetOcclusionDepthRole() const { return OcclusionDepthRole::NONE; }

    virtual void Execute(PassResources& resources, RenderPassContext& ctx) = 0;
};

} // namespace fbzz::renderer
