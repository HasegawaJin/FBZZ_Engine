/// @file    AnimationPreview.hpp
/// @brief   Animation アセット用プレビュー API。
/// @author  Hasegawa Jin
/// @date    2026-08-19
#pragma once

#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <string>
#include <memory>
#include <string_view>

namespace fbzz::editor {

struct EditorContext;
struct EditorSettings;
namespace animpreview { struct AnimationPreviewContext; }

/// @brief Animation Preview のセッション状態の持ち主を作る。
/// @note EditorApp が 1 つ保持し、EditorContext::animationPreview から各パネルへ渡す。
[[nodiscard]] std::shared_ptr<animpreview::AnimationPreviewContext> CreateAnimationPreviewContext();

/// @note Inspector 埋め込みと Preview パネルで共有する Animation プレビュー。
bool DrawAnimationPreviewWidget(EditorContext& ctx, float previewHeight);
/// @note Preview ウィンドウが閉じていても、選択対象と再生時刻を保持・更新する。
/// @note Unity の Inspector Preview に合わせ、パネルの表示状態に依存せず対象を保持し、
/// @note       再表示や Inspector への再接続なしで同じクリップを続きから確認できるようにする。
void TickAnimationPreview(EditorContext& ctx);
/// @note フレーム内に記録する直接APIの撮影要求を処理する。描画スレッドへの同期はIRendererが行う。
void ProcessAnimationPreviewRequests(EditorContext& ctx);
/// @note 描画完了後、次の更新で画像を読み戻す。DX12のキャプチャはフレーム外で行う。
void CompleteAnimationPreviewRequests(EditorContext& ctx);
/// @note Editor 終了時に Preview のセッション状態と GPU ハンドルを破棄する。
void ShutdownAnimationPreview(EditorContext& ctx);

/// @note 表示トグル・再生速度・カメラ角などを EditorSettings と往復させる。
/// @note ボーン表示や背景は「今追っている問題」に紐づくため、起動のたびに既定へ戻ると
/// @note       同じクリップを開くたび同じ設定をやり直すことになる。
void LoadAnimationPreviewSettings(EditorContext& ctx, const EditorSettings& settings);
void SaveAnimationPreviewSettings(EditorContext& ctx, EditorSettings& settings);

/// @note 選択 FBX のメッシュを Avatar Mask のウェイトで色分けする専用プレビュー。
/// @note Inspector 埋め込みではなく独立パネルからも同じ描画経路を利用する。
bool DrawAnimationMaskPreviewWidget(EditorContext& ctx,
                                    std::string_view modelPath,
                                    std::string_view maskPath,
                                    float previewHeight,
                                    const asset::AvatarMaskAsset* maskOverride = nullptr);

/// @note Inspector と Preview 間で、現在フォーカスしている Mask ノードのパスを共有する。
void SetAnimationMaskPreviewSelection(EditorContext& ctx, std::string_view nodePath);
bool ConsumeAnimationMaskPreviewSelection(EditorContext& ctx, std::string& nodePath);
void ClearAnimationMaskPreviewSelection(EditorContext& ctx);

/// @note Animation Mask Preview Panel の対象を外部から差し替える。modelPath が空なら .mask の Skeleton Source を使う。
/// @note Animation Graph のレイヤー一覧から「このレイヤーのマスクを 3D で見る」へ直行させるための経路。
/// @note       Asset Browser で .mask を選び直す遠回りを挟むと、どのレイヤーの話か途中で分からなくなる。
void RequestAnimationMaskPreview(EditorContext& ctx, std::string_view maskPath, std::string_view modelPath = {});

/// @note Animation Mask Preview Panel の本文を描画する。
void DrawAnimationMaskPreviewPanelContent(EditorContext& ctx);

} // namespace fbzz::editor
