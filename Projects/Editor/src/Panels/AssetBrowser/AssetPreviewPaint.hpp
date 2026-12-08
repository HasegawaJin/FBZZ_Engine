/// @file    AssetPreviewPaint.hpp
/// @brief   アセット種別ごとのサムネイル描画 (Paint 関数) が共有する入力・描画部品・再試行の補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note Asset Browser の内部ヘッダー。パネルは PaintAssetPreviewIcon だけを呼ぶ。
#pragma once
#include <Editor/Panels/AssetBrowser/AssetPreviewCaches.hpp>
#include <Editor/Panels/AssetBrowser/AssetPreviewPaths.hpp>
#include <Editor/Panels/AssetBrowser/AssetThumbnailService.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <imgui.h>
#include <algorithm>
#include <cstdint>
#include <string>

namespace fbzz::editor::assetthumbnail {

/// @brief サムネイルを描く一覧項目のうち、描画に必要な分だけを借りて束ねたもの。
/// @note 参照メンバーは呼び出し元の一覧項目 (Entry) の文字列を指す。1 回の描画呼び出しの間だけ有効。
struct PreviewTarget {
    const std::string& path; ///< 一覧項目を識別するパス。仮想サブアセットでは対応する仮想パス。
    const std::string& name; ///< 状態バッジのツールチップに出す項目名。
    const std::string& sourceAssetPath; ///< サブアセットの親となる原本アセットのパス。サブアセットでなければ空。
    asset::AssetKind kind; ///< 拡張子から引いたアセット種別。
    uint32_t spriteIndex; ///< 元テクスチャのスプライト定義配列で、この行が表示する添字。
    bool isSubAsset; ///< 展開した原本に属するサブアセットの行か。
    bool isSpriteSubAsset; ///< テクスチャから切り出された個別スプライトを表すか。
    bool isInstanceSet; ///< InstanceSet アセットを表すか。
};

/// @brief サムネイルを描く画面上の矩形と、ホバーの状態。
struct PreviewArea {
    ImVec2 origin; ///< 矩形の左上 [px]。画面座標。
    float  size; ///< 矩形の 1 辺 [px]。
    bool   hovered; ///< 項目の上にカーソルがあるか。背景の明るさに使う。
};

/// @brief PaintAssetPreviewIcon の結果。
struct PreviewPaintResult {
    bool  drawn = false; ///< サムネイルを描いたか。false なら呼び出し側が拡張子アイコンを描く。
    bool  showBadge = false; ///< 拡張子アイコンの上に状態バッジを重ねるか。drawn が false のときだけ意味を持つ。
    State badge = State::UNSUPPORTED; ///< 重ねる状態バッジの種類。
};

/// @brief アイコン 1 個ぶんのサムネイルを、種別に合う Paint 関数で描く。
/// @param[in,out] service サムネイルのキャッシュと資源の持ち主。
/// @param[in,out] ctx     Editor の文脈。
/// @param[in]     target  描く項目。フォルダーは対象外 (呼び出し側が先に描く)。
/// @param[in]     area    描く矩形。
/// @return 描けたか、描けなかったときにどの状態バッジを重ねるか。
/// @note 1 フレームに生成してよい重い 3D サムネイルは 1 件だけ。2 件目以降は PENDING のバッジを返す。
[[nodiscard]] PreviewPaintResult PaintAssetPreviewIcon(AssetThumbnailService& service, EditorContext& ctx,
                                                       const PreviewTarget& target, const PreviewArea& area);

/// @name アセット種別ごとの Paint 関数
/// @brief どれも、サムネイルを描けたら true を返す。false のときは何も描いていないので、呼び出し側が代わりの絵を描く。
/// @{
bool PaintTexturePreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintTextureDescriptorPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintMaterialPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintModelPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintMeshSubAssetPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintMeshPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintInstanceSetPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintPrefabPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintVfxPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintTerrainPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
bool PaintCurvePreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area);
/// @}

/// @name 描画部品 (AssetPreviewPaintCommon.cpp)
/// @{

/// @brief サムネイルの背景 (角丸の枠と縦グラデーション) を描く。
void DrawThumbnailFrame(ImVec2 origin, float sz, bool hovered);

/// @brief 画像を縦横比を保って枠の中央へ描く。
/// @param[in] rawID ImGui のテクスチャ ID の元になるポインター。
/// @param[in] width  画像の幅 [px]。0 は 1 として扱う。
/// @param[in] height 画像の高さ [px]。0 は 1 として扱う。
void DrawTextureThumbnail(void* rawID, uint32_t width, uint32_t height, ImVec2 origin, float sz, bool hovered);

/// @brief Sprite Texture の元素材は atlas 全体、仮想サブアセットは個別 SpriteRect を切り抜いて描く。
/// @param[in] sprite 切り抜く矩形。null なら画像全体。
/// @param[in] badge  左上に出すバッジ文字列。null または空なら出さない。
void DrawSpriteThumbnail(void* rawID, uint32_t width, uint32_t height, const asset::SpriteRect* sprite,
                         const char* badge, ImVec2 origin, float sz, bool hovered);

/// @brief 右下の種別ラベルを描く。
void DrawThumbnailLabel(ImDrawList* dl, ImVec2 origin, float sz, const char* badge);

/// @brief 3D に焼けない .mat の色見本と種別バッジを描く。
void DrawMaterialSwatchThumbnail(const asset::MaterialAssetAuthoring& asset, const char* badge,
                                 ImVec2 origin, float sz, bool hovered);

/// @brief 球に焼けない .mat の種別バッジ文字列。判定は MaterialPreviewCore と共有する。
[[nodiscard]] const char* MaterialThumbnailBadge(const asset::MaterialAssetAuthoring& asset);

/// @brief 焼き済みのレンダーターゲットを枠と種別ラベル付きで描く。
void DrawRenderTargetThumbnail(renderer::ResourceHandle<renderer::RenderTargetTag> rt, ImVec2 origin, float sz,
                               EditorContext& ctx, bool hovered, const char* badge);

/// @brief メッシュ 1 つを正方形 RT へ焼く。
/// @note 実際の描画は MaterialPreviewCore が持つ。ここは AssetBrowser の «このメッシュをこの色で»
/// @note という呼び出し形をそのまま受けるだけの薄い口で、サムネイルと Inspector / Preview パネルが
/// @note 同じ照明・同じカメラで焼かれる。
/// @param[in] overrideRadius 0 未満ならメッシュ自身の境界を使う。
bool RenderMeshThumbnail(
    renderer::IRenderer& renderer,
    renderer::ResourceManager& resources,
    const renderer::Mesh& mesh,
    renderer::ResourceHandle<renderer::RenderTargetTag> rt,
    renderer::ResourceHandle<renderer::TextureTag> albedoTexture,
    ImVec4 albedoColor,
    const matpreview::GpuData* materialGpu = nullptr,
    matpreview::Flavor flavor = matpreview::Flavor::Surface,
    const asset::MaterialAssetAuthoring* materialAsset = nullptr,
    bool clearRT = true,
    math::Vector3 overrideCenter = {},
    float overrideRadius = -1.0f);

/// @brief .mat の shaderPath / ShaderDescriptor に合わせて、サムネイル描画用の Material CB と Texture を更新する。
/// @note AssetBrowser の Material サムネイルも実際のマテリアルと同じ HLSL を使い、Lit 固定による見た目のズレを避ける。
/// @param[in,out] preview 更新する材質プレビュー。
/// @param[in]     ctx     resources を読む。
/// @return GPU データを作れたら true。ctx.resources が無いときは false。
bool RebuildMaterialThumbnailGpuData(MaterialPreview& preview, EditorContext& ctx);

/// @brief プレビューが未完成であることを示す小さな状態バッジ (読み込み中・失敗・非対応) を右下に重ねる。
/// @param[in] origin 矩形の左上 [px]。
/// @param[in] size   矩形の 1 辺 [px]。
/// @param[in] name   ホバー時のツールチップに出す項目名。
/// @param[in] state  バッジの種類。READY のときは何も描かない。
void DrawPreviewStateBadge(ImVec2 origin, float size, const std::string& name, State state);
/// @}

/// @brief .mat の代表テクスチャのパス。
[[nodiscard]] inline std::string SelectMaterialPreviewTexture(const asset::MaterialAssetAuthoring& mat)
{
    return matpreview::RepresentativeTexturePath(mat);
}

/// @brief .mat のアルベド色を ImGui の色として返す。
[[nodiscard]] inline ImVec4 SelectMaterialColor(const asset::MaterialAssetAuthoring& mat)
{
    const math::Vector4 color = matpreview::AlbedoColor(mat);
    return { color.x, color.y, color.z, color.w };
}

/// @name プレビュー失敗の再試行
/// @brief 規則そのものは AssetPreviewRetryPolicy.hpp。ここは ImGui の時刻を渡す薄い口。
/// @{

/// @brief 失敗フラグと再試行の状態を持つプレビューが、いま生成を試してよいか。
template<typename T>
[[nodiscard]] bool CanAttemptPreview(const T& p)
{
    return CanRetryPreview(p.failed, p.retry, ImGui::GetTime());
}

/// @brief プレビューの失敗を記録する。
template<typename T>
void MarkPreviewFailed(T& p)
{
    RecordPreviewFailure(p.failed, p.retry, ImGui::GetTime());
}

/// @brief プレビューの成功を記録する。
template<typename T>
void MarkPreviewSucceeded(T& p)
{
    RecordPreviewSuccess(p.failed, p.retry);
}
/// @}

/// @note Leases use the existing engine decode/upload budgets; drawing never forces synchronous completion.
template<typename T, typename P>
T* RequestPreviewAsset(asset::AssetLease<T>& lease, P& preview, const std::string& path)
{
    auto& streamer = asset::AssetStreamer::Engine();
    if (!lease.IsHeld() && !preview.unsupported && CanAttemptPreview(preview)) {
        lease = streamer.Request<T>(path, { asset::AssetPriority::Visible, 0 });
        preview.pending = lease.IsHeld();
        preview.unsupported = lease.RequestError() == asset::AssetLoadError::NoChannel;
        if (!lease.IsHeld() && !preview.unsupported) {
            MarkPreviewFailed(preview);
        }
    }
    if (!lease.IsHeld()) {
        return nullptr;
    }
    const auto status = streamer.GetStatus(lease.Handle());
    if (status.state == asset::AssetLoadState::Failed || status.state == asset::AssetLoadState::Canceled) {
        preview.pending = false;
        if (!preview.failed) {
            MarkPreviewFailed(preview);
        }
        if (CanAttemptPreview(preview) && streamer.Retry(lease.Handle())) {
            preview.failed = false;
            preview.pending = true;
        }
        return nullptr;
    }
    T* ready = streamer.TryGet(lease.Handle());
    if (!ready) {
        preview.pending = true;
        return nullptr;
    }
    if (preview.pending || preview.streamRevision != status.publishedRevision) {
        MarkPreviewSucceeded(preview);
        if constexpr (requires { preview.thumbnailRendered; }) {
            preview.thumbnailRendered = false;
        }
    }
    preview.pending = false;
    preview.streamRevision = status.publishedRevision;
    return ready;
}

template<typename T>
void EnsureThumbnailRT(T& t, EditorContext& ctx) {
    if (!t.thumbnailRT.IsValid()) {
        // matpreview は GPU 用 (Reversed-Z) の射影で描くので、深度もそれに揃える。
        t.thumbnailRT = ctx.resources->RenderTargets().Create(128, 128, renderer::CameraDepthTargetDesc(1));
        t.thumbnailRendered = false;
    }
}

/// @brief マテリアルサムネイルの GPU 側キャッシュ (シェーダー / CB / テクスチャ) を捨て、
/// @brief 次フレームで RebuildMaterialThumbnailGpuData から作り直させる。
/// @brief .mat の再読み込み経路がディスク更新と Inspector 編集の 2 つあるので 1 箇所にまとめる。
template<typename T>
void ResetMaterialPreviewGpuState(T& preview, renderer::ResourceManager* resources) {
    preview.previewTexture = {};
    preview.previewTexturePath.clear();
    preview.previewTextureWidth = 0;
    preview.previewTextureHeight = 0;
    matpreview::ResetGpuData(preview.gpu, resources);
    preview.thumbnailRendered = false;
}

/// @brief Returns true if the thumbnail was drawn; caller should `return` immediately.
template<typename T>
bool DrawThumbnailIfReady(T& t, ImVec2 origin, float sz,
                                  EditorContext& ctx, bool hovered, const char* badge) {
    if (!t.thumbnailRendered || !t.thumbnailRT.IsValid() || !ctx.resources || !ctx.imguiRenderer ||
        !ctx.imguiRenderer->GetImTextureID(t.thumbnailRT, *ctx.resources, 0)) {
        return false;
    }
    DrawRenderTargetThumbnail(t.thumbnailRT, origin, sz, ctx, hovered, badge);
    return true;
}

} // namespace fbzz::editor::assetthumbnail
