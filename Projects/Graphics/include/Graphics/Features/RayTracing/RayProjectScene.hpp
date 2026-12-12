/// @file    RayProjectScene.hpp
/// @brief   プロジェクト (ゲーム側) のパスがレイ照会に使う TLAS と表の準備と、抽出がレイ用の入力を集めるかの判定。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/Scene/RayTracingScene.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {
struct ComputeCall;

enum class ProjectRayQueryStatus : uint8_t {
    NOT_REQUESTED,
    UNSUPPORTED,
    DISABLED,
    PREPARATION_FAILED,
    READY
};

/// @brief プロジェクトの各パスが同じフレームに参照する Ray Scene の公開結果。
/// @note ハンドルは借用。準備したビューの記録終了後に保持しない。
struct ProjectRayQueryScene {
    ProjectRayQueryStatus status = ProjectRayQueryStatus::NOT_REQUESTED; ///< 機能・許可・準備を区別する状態。
    RaySceneGpu gpu; ///< 当該対象集合の TLAS と表、および間接参照資源。
    bool coverageComplete = false; ///< レイヤー内の形状と標準 PBR 材質に未対応入力がなかったか。

    /// @param[in,out] pipeline 当該ビューのグラフ。準備グラフで記録済みの資源を取り込む。
    /// @param[in] resources GPU 資源を準備した管理器。
    FBZZ_GRAPHICS_API void DeclareResources(RenderPipeline& pipeline, ResourceManager& resources) const;
    /// @param[in,out] builder 照会を実行するプロジェクトパスの申告先。
    FBZZ_GRAPHICS_API void DeclareReads(PassBuilder& builder) const;
    /// @param[in] resources 同じパスで申告した資源の参照先。
    /// @param[in,out] call 照会を実行する DIRECT キューの呼び出し。既存の出力や定数を保持する。
    /// @return TLAS のある非空シーンの束縛に成功した場合だけ true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Bind(const PassResources& resources, ComputeCall& call) const;
};

/// @brief プロジェクトのパスがレイ照会に使う TLAS と表を、シーン単位で準備する。
/// @param[in,out] rayScene シーン単位の持ち主。照会用の対象集合と TLAS をフレーム × レイヤー集合ごとに 1 回だけ作る。
/// @param[in] device 資源の管理器・能力・フレーム番号・実験機能の許可。
/// @param[in] scene 当該フレームの抽出済みシーン。null ならシーン入力が無い (PREPARATION_FAILED)。
/// @param[in] layerMask 照会の対象にする Engine レイヤーのビット集合。視錐台や遮蔽では絞らない。
/// @param[in] requested 実際にレイ照会を行うパスを登録する場合に true。
/// @return 準備状態と借用ハンドル。空集合は READY になり、TLAS の構築を省く。
[[nodiscard]] FBZZ_GRAPHICS_API ProjectRayQueryScene PrepareProjectRayQueryScene(RayTracingScene& rayScene,
    const RaySceneDevice& device, const RenderInputs* scene, uint32_t layerMask, bool requested);

/// @brief 当該ビューの抽出が、レイ照会向けの変形・材質・LOD データを集めるかを決める。
/// @param[in] experimentalFeaturesEnabled ホストがこのセッションで実験機能を許可したか。
/// @param[in] modeRequest 保存された描画方式の要求。
/// @param[in] plan 表示モード (交差診断か) とプロジェクトのレイ照会の要求。
/// @param[in] capabilities デバイスの能力 (RayQuery と bindless)。
/// @return 実験機能が許可されていて、RASTER 以外・交差診断・能力のあるプロジェクトの照会のどれかなら true。
[[nodiscard]] FBZZ_GRAPHICS_API bool NeedsRaySceneInputs(bool experimentalFeaturesEnabled,
    const RenderModeRequest& modeRequest, const RenderPlanSettings& plan, const GraphicsCapabilities& capabilities);
} // namespace fbzz::renderer
