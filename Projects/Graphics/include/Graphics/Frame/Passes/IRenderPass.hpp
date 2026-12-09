/// @file    IRenderPass.hpp
/// @brief   レンダーパスの基底インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-06-18

/// @note RenderPipeline::AddPass<T>() で登録し、Execute 時に RenderGraph へ自動組み込みされる。

/// @note 契約は 4 つ (加えて GPU 資源の作成・解放のフック。下記)。
/// @note Name      … グラフ上の名前。プロファイラーと構成テキストにも出る
/// @note Setup     … 読む / 書くものを申告する «唯一の» 場所
/// @note IsEnabled … このフレームに載せるか。Execute 冒頭の早期 return は書かない
/// @note Execute   … 申告した名前からだけ実体を引いて描く。入力 (RenderViewInputs) と、結果の書き先 (RenderPassOutputs) を別の引数で受ける。統計などの結果は RenderPassOutputs へ書く
#pragma once
#include "Graphics/Frame/Resources/PassResources.hpp"
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/State/PipelineRequest.hpp>

#include <string_view>

namespace fbzz::renderer {

struct RenderViewInputs;
struct RenderPassOutputs;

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

/// @note GPU 資源を持つパスは IGpuResourceOwner の CreateResources / ReleaseResources で寿命を持つ。
/// @note 既定は何もしない。Execute の中で資源を初めて作ったり、ResourceManager のリセット世代を
/// @note 比べて作り直したりしない。
/// @note パスは毎フレーム AddPass で作り直されるため、フレームをまたぐ資源は
/// @note ResourceManager::AcquireOwnedSystem<T>() で得る持ち主 T に置き、パスは T を使うだけにする。
/// @note 永続させるパス (自前で保持するもの) は RegisterResourceOwner で自身を登録する。
class IRenderPass : public IGpuResourceOwner {
public:
    ~IRenderPass() override = default;

    void CreateResources(ResourceManager& /*resources*/) override {}
    void ReleaseResources(ResourceManager& /*resources*/) override {}

    virtual std::string_view Name() const = 0;

    /// @note 読み書きするリソースを申告する。RenderGraph の依存解析はここだけを見る。
    virtual void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const = 0;

    /// @note false を返すとこのフレームはグラフに載らない。
    /// @note Execute 冒頭の早期 return と分けない理由: 早期 return だとパスはグラフに載ったまま
    /// @note 依存の鎖を伸ばし続け、デッドパスカリングも効かない。
    virtual bool IsEnabled(const RenderViewInputs& /*ctx*/) const { return true; }

    /// @note false のとき、出力から到達できなくてもカリングされない (外部副作用が目的のパス)。
    virtual bool AllowCulling() const { return true; }

    /// @note 遮蔽カリングの深度をどの段階で書くパスかを宣言する。既定は書かない。
    virtual OcclusionDepthRole GetOcclusionDepthRole() const { return OcclusionDepthRole::NONE; }

    /// @brief このフレームの Execute で引く PSO を要求する。作成は全パスの要求が揃った後、描画の記録前にまとめて行う。
    /// @param[in,out] sink 要求の受け取り口。同じ要求は 1 つにまとまる。
    /// @param[in] ctx このフレームの文脈。描画先は ctx.resourceRegistry から名前で引く。
    /// @note IsEnabled が true のパスだけ呼ばれる。Execute 中に PSO を作る旧経路は件数が数えられ、警告が出る。
    /// @see Docs/design/graphics-library.md PSO の流れ
    virtual void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
    {
        (void)sink;
        (void)ctx;
    }

    /// @brief Setup で申告した名前からだけ資源を引いて描画を記録する。
    /// @param[in,out] resources 申告済みの資源の窓口。
    /// @param[in] ctx このビューの入力。
    /// @param[in,out] out 描画統計・スキニングの受領票・静的影キャッシュの結果の書き込み先。後段のパスは読まない。
    virtual void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs& out) = 0;
};

} // namespace fbzz::renderer
