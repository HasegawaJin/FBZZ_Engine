/// @file    AuxiliaryViews.hpp
/// @brief   複数の補助カメラをひとつの描画パスへ登録する。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Constants/AtmosphereConstantsCB.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <string>
#include <vector>

namespace fbzz::renderer {

class RenderPipeline;
class ResourceManager;

struct AuxiliaryRenderView {
    GraphTargetId targetId; ///< 合成パスが読み取りを申告するときに使うグラフ内の ID。
    ResourceHandle<RenderTargetTag> target; ///< 呼び出し側が所有する通常 Z 付きの線形 HDR 描画先。
    Camera camera; ///< この描画先に使う独立したワールド空間のカメラ。
    std::vector<uint32_t> excludedIndices; ///< このビューに描画しない実体のシーン内添字。
};

/// @brief すべての補助ビューを描くパスを登録し、合成に使う色・深度ターゲットを宣言する。
/// @param[in,out] pipeline 同じシーンを抽出済みの描画グラフ。後続パスから targetId を読み取れる。
/// @param[in,out] resources 描画先を照合する資源管理器。
/// @param[in] passName グラフ内で一意なパス名。
/// @param[in] views 同時に記録する描画先と投影。各 ID・描画先は一意であること。
/// @param[in] atmosphere すべての補助ビューが使うワールド空間の大気設定。
/// @param[in] allowCulling すべての描画先が未使用の場合にパスを省略するか。
/// @return 登録成功なら true。空集合や無効な描画先がある場合はグラフを変更せず false。
/// @note 既存の Forward 材質と光源を共有する。メインビューの画面空間効果・シャドウアトラスは使わない。
[[nodiscard]] FBZZ_GRAPHICS_API bool AddAuxiliaryViewPass(RenderPipeline& pipeline, ResourceManager& resources,
    std::string passName, std::vector<AuxiliaryRenderView> views, const AtmosphereCB& atmosphere,
    bool allowCulling = true);

} // namespace fbzz::renderer
