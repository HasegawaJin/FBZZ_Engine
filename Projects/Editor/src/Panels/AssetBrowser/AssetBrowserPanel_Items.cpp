/// @file    AssetBrowserPanel_Items.cpp
/// @brief   AssetBrowser のフォルダツリーとファイルアイコン描画。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include "AssetBrowserCommon.hpp"
#include "AssetPreviewPaint.hpp"
#include <Editor/Import/ImportRecord.hpp>
#include "../../UI/ContentGlyph.hpp"
#include "AssetBrowserExplorer.hpp"
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetFileOperations.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Asset/Browser/AssetKindPreview.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Widgets/DragDropSet.hpp>
#include <Editor/Panels/AssetBrowser/AssetBrowserThumbnail.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <string_view>
#include <system_error>
#include <vector>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor {
namespace {

std::string ResolveMoveSourcePath(const std::string& payloadPath, const EditorContext& ctx)
{
    const std::string normalized = util::path_util::NormalizePathSeparators(payloadPath);
    if (normalized.empty()) {
        return {};
    }

    // 外部マウントの ASSET_PATH は絶対パスのまま渡されるため、projectRoot を二重付与しない。
    if (util::path_util::FromUtf8(normalized).is_absolute()) {
        return normalized;
    }
    return ToProjectAssetDiskPath(ctx.projectRoot, normalized);
}

bool MoveProjectAssetToDirectory(const std::string& srcProjectPath,
                                 const std::string& dstDir,
                                 EditorContext& ctx,
                                 std::string& outSrcAbs,
                                 std::string& outDstAbs)
{
    if (srcProjectPath.empty() || dstDir.empty()) {
        return false;
    }

    const std::string srcAbs = ResolveMoveSourcePath(srcProjectPath, ctx);
    const std::string dstAbs = util::path_util::NormalizePathSeparators(
        dstDir + "/" + util::path_util::GetFilename(srcAbs));
    if (srcAbs.empty() || !util::dir_util::IsDirectory(dstDir) ||
        util::path_util::SamePathText(srcAbs, dstAbs) ||
        util::file_io::Exists(dstAbs) || util::file_io::Exists(asset::MetaSidecarPath(dstAbs))) {
        return false;
    }
    if (util::dir_util::IsDirectory(srcAbs) &&
        util::path_util::IsChildPathText(dstDir, srcAbs)) {
        return false;
    }

    if (!MoveAssetWithSidecar(srcAbs, dstAbs)) {
        FBZZ_LOG_ERROR("Move failed: %s -> %s", srcAbs.c_str(), dstAbs.c_str());
        return false;
    }

    // 移動も Undo 履歴には積まない。ファイルの場所はディスクの状態で、シーン編集の
    // 履歴とは別の軸にある (同じスタックだと Ctrl+Z がアセットを勝手に動かす)。
    ctx.requests.Post(request::RefreshAssetBrowser{});

    outSrcAbs = srcAbs;
    outDstAbs = dstAbs;
    return true;
}

/// @brief 未知の拡張子は拡張子文字列のハッシュから色を生成し、
/// @note 追加のコード変更なしにどんなファイルでも識別色が付く。
struct ExtGroup {
    asset::AssetKind kind;  ///< この色とラベルを使う種別。
    ImVec4           color; ///< 種別のファミリー色。
    const char*      label; ///< アイコン内に出す短いラベル。
};

/// @brief 種別色は 8 つのファミリー + 無彩色に畳んである。
/// @note 拡張子ごとに色を分けないのは、人が確実に見分けられるカテゴリ色は 6〜8 程度で 26 色は
/// @note 覚えられないため。近い色どうしは «区別できるはず» と目に思わせて実際には解像できず、
/// @note 同じ色にするより悪い (旧テーブルは .prefab と .mat が RGB 距離 0.087、.ttf と .fnt が
/// @note 0.173 で同じフォルダで見分けられなかった)。ファミリー内は同じ色にし、細かい種類は
/// @note アイコン内のラベル (ANIM / MASK …) が示す。色相は円周にほぼ等間隔で、どの 2 色も
/// @note RGB 距離 0.30 以上を確保する。
constexpr ImVec4 kFamLook  { 0.23f, 0.62f, 0.82f, 1.0f }; ///< @brief h=200 マテリアル / テクスチャ
constexpr ImVec4 kFamModel { 0.82f, 0.41f, 0.12f, 1.0f }; ///< @brief h= 25 形状
constexpr ImVec4 kFamAnim  { 0.76f, 0.88f, 0.18f, 1.0f }; ///< @brief h= 70 時間軸を持つもの
constexpr ImVec4 kFamCode  { 0.20f, 0.70f, 0.36f, 1.0f }; ///< @brief h=140 コード / ロジック
constexpr ImVec4 kFamFont  { 0.33f, 0.33f, 0.88f, 1.0f }; ///< @brief h=240 UI / フォント
constexpr ImVec4 kFamScene { 0.63f, 0.24f, 0.80f, 1.0f }; ///< @brief h=282 シーン / プレファブ
constexpr ImVec4 kFamAudio { 0.72f, 0.18f, 0.52f, 1.0f }; ///< @brief h=322 音
constexpr ImVec4 kFamVfx   { 0.98f, 0.37f, 0.47f, 1.0f }; ///< @brief h=350 エフェクト
constexpr ImVec4 kFamData  { 0.58f, 0.58f, 0.58f, 1.0f }; ///< @brief 無彩色 データ / テキスト

constexpr ExtGroup kExtGroups[] = {
    // Look
    { asset::AssetKind::Texture, kFamLook, "TEX" },
    { asset::AssetKind::CompressedTexture, kFamLook, "TEX" },
    { asset::AssetKind::Material, kFamLook, "MAT" },
    // 物理マテリアルも「マテリアル」の一員。ラベルで見分ける。
    { asset::AssetKind::PhysicsMaterial, kFamLook, "PHYSMAT" },
    { asset::AssetKind::TextureDescriptor, kFamLook, "TEXDESC" },
    // .ico は «アプリのアイコン» という役割で、素材テクスチャとは用途が違う。
    { asset::AssetKind::Icon, kFamLook, "ICON" },

    // Model
    { asset::AssetKind::Model, kFamModel, "MESH" },
    { asset::AssetKind::Mesh, kFamModel, "MESH" },
    { asset::AssetKind::Terrain, kFamModel, "TERRAIN" },

    // Animation (時間軸を持つもの)
    { asset::AssetKind::Animation, kFamAnim, "ANIM" },
    { asset::AssetKind::AnimatorController, kFamAnim, "ANIM CTRL" },
    { asset::AssetKind::AvatarMask, kFamAnim, "MASK" },
    { asset::AssetKind::Sequence, kFamAnim, "SEQ" },

    // Code & Logic
    { asset::AssetKind::Shader, kFamCode, "HLSL" },
    { asset::AssetKind::CppSource, kFamCode, "CPP" },
    { asset::AssetKind::Script, kFamCode, "SCRIPT" },
    { asset::AssetKind::BehaviorTree, kFamCode, "AI" },

    // UI & Font
    { asset::AssetKind::Font, kFamFont, "FONT" },
    { asset::AssetKind::BitmapFont, kFamFont, "FNT" },

    // Scene & Prefab
    { asset::AssetKind::Scene, kFamScene, "SCENE" },
    { asset::AssetKind::Prefab, kFamScene, "PREFAB" },

    // Audio
    { asset::AssetKind::Audio, kFamAudio, "SFX" },
    { asset::AssetKind::Synth, kFamAudio, "SYNTH" },

    // VFX
    { asset::AssetKind::Vfx, kFamVfx, "VFX" },
    { asset::AssetKind::VelocityField, kFamVfx, "FGA" },
    { asset::AssetKind::Fluid, kFamVfx, "FLUID" },
    // 曲線と色は «時間軸を持つもの» の一員。エフェクト以外でも使い回すので Anim 側に置く。
    { asset::AssetKind::Curve, kFamAnim, "CURVE" },
    { asset::AssetKind::Gradient, kFamLook, "GRADIENT" },

    // Data & Text
    { asset::AssetKind::DataFile, kFamData, "DATA" },
    { asset::AssetKind::TextFile, kFamData, "TEXT" },
    { asset::AssetKind::GenericAsset, kFamData, "ASSET" },
};

/// @brief 未知拡張子をハッシュで色付けする。
/// @note FNV-1a の下位ビットを色相に変換し、彩度・明度は固定で読みやすい明るさに調整する。
/// @note 同じ拡張子なら常に同じ色になる。
ImVec4 ColorFromExt(const std::string& ext)
{
    uint32_t h = 2166136261u;
    for (unsigned char c : ext) {
        h = (h ^ c) * 16777619u;
    }
    // 0..1
    const float hue = static_cast<float>(h & 0xFFFF) / 65536.0f;
    // HSV → RGB (S=0.55, V=0.72)
    const float s = 0.55f, v = 0.72f;
    const float hi = std::fmodf(hue * 6.0f, 6.0f);
    const int   i  = static_cast<int>(hi);
    const float f  = hi - static_cast<float>(i);
    const float p  = v * (1.0f - s);
    const float q  = v * (1.0f - s * f);
    const float t  = v * (1.0f - s * (1.0f - f));
    switch (i % 6) {
    case 0:
        return {v, t, p, 1.0f};
    case 1:
        return {q, v, p, 1.0f};
    case 2:
        return {p, v, t, 1.0f};
    case 3:
        return {p, q, v, 1.0f};
    case 4:
        return {t, p, v, 1.0f};
    default:
        return {v, p, q, 1.0f};
    }
}

/// @brief 種別に対応する色・ラベルの組を返す。
/// @param[in] kind 引く種別。
/// @return 表にある種別ならその行。表に無い種別 (Unknown を含む) は nullptr。
const ExtGroup* FindGroup(asset::AssetKind kind)
{
    for (const auto& g : kExtGroups) {
        if (g.kind == kind) {
            return &g;
        }
    }
    return nullptr;
}

} // namespace

void AssetBrowserPanel::QueueAssetMove(const std::string& payloadPath, const std::string& targetDir)
{
    if (payloadPath.empty() || targetDir.empty() || m_pendingAssetMove.active) {
        return;
    }

    m_pendingAssetMove.sourcePaths = dragdrop::DraggedAssetPaths(payloadPath);
    m_pendingAssetMove.targetDir   = targetDir;
    m_pendingAssetMove.active      = true;
}

void AssetBrowserPanel::PublishAssetDrag(const Entry& e, EditorContext& ctx)
{
    const std::string payloadPath = ToAssetDragPayloadPath(e.path, ctx);
    ImGui::SetDragDropPayload("ASSET_PATH", payloadPath.c_str(), payloadPath.size() + 1);

    // 見た目で選択されているもの (主選択 + 追加選択) を運ぶ。描画側の selected と同じ規則。
    const bool grabbedSelected =
        (!e.isDir && e.path == ctx.selectedAssetPath) || m_selectedPaths.contains(e.path);
    std::vector<std::string> paths;
    if (grabbedSelected) {
        paths.reserve(m_selectedPaths.size() + 1);
        // フォルダの主選択は選択として描かれないので運ばない。
        if (!ctx.selectedAssetPath.empty() && !util::dir_util::IsDirectory(ctx.selectedAssetPath)) {
            paths.push_back(ToAssetDragPayloadPath(ctx.selectedAssetPath, ctx));
        }
        for (const std::string& path : m_selectedPaths) {
            paths.push_back(ToAssetDragPayloadPath(path, ctx));
        }
    }
    dragdrop::SetAssetDrag(payloadPath, std::move(paths));

    const size_t count = dragdrop::DraggedAssetPaths(payloadPath).size();
    if (count > 1) {
        ImGui::Text("%s (+%d)", e.name.c_str(), static_cast<int>(count - 1));
    } else {
        ImGui::TextUnformatted(e.name.c_str());
    }
}

void AssetBrowserPanel::FinalizePendingAssetMove(EditorContext& ctx)
{
    if (!m_pendingAssetMove.active) {
        return;
    }

    // 先にキューを空にする。失敗時も同じ payload が次フレームに残らないようにする。
    const PendingAssetMove request = std::move(m_pendingAssetMove);
    m_pendingAssetMove = {};

    std::string lastMoved;
    int         movedCount = 0;
    for (const std::string& sourcePath : request.sourcePaths) {
        std::string srcAbs;
        std::string dstAbs;
        // 移動先フォルダ自身は運ばれていても動かさない (自分の中へは入れられない)。
        if (util::path_util::SamePathText(ToAssetDragPayloadPath(request.targetDir, ctx), sourcePath)) {
            continue;
        }
        if (!MoveProjectAssetToDirectory(sourcePath, request.targetDir, ctx, srcAbs, dstAbs)) {
            Toast::Error(LOCT("Move failed: ") + sourcePath);
            continue;
        }
        if (util::path_util::SamePathText(ctx.selectedAssetPath, srcAbs)) {
            ClearAssetSelection(ctx);
        }
        // 追加選択に古いパスを残すと、次の操作が存在しないファイルを指す。
        for (auto it = m_selectedPaths.begin(); it != m_selectedPaths.end();) {
            if (util::path_util::SamePathText(*it, srcAbs)) {
                it = m_selectedPaths.erase(it);
            } else {
                ++it;
            }
        }
        m_thumbnails.Reset(srcAbs);
        InvalidateTreeCache(util::path_util::GetDirectory(srcAbs));
        lastMoved = dstAbs;
        ++movedCount;
    }
    if (movedCount == 0) {
        return;
    }
    InvalidateTreeCache(request.targetDir);

    // ここは全アイテムの描画が終わった後なので、m_entries を安全に再構築できる。
    RefreshDirectory();
    ctx.requests.Cancel<request::RefreshAssetBrowser>();
    if (movedCount == 1) {
        Toast::Success(LOCT("Moved ") + util::path_util::GetFilename(lastMoved));
    } else {
        Toast::Success(LOCT("Moved ") + std::to_string(movedCount) + " items");
    }
}

bool AssetBrowserPanel::TryGetFolderColor(const EditorContext& ctx,
                                          const std::string& folderPath,
                                          ImVec4& outColor)
{
    const auto it = ctx.assetBrowserFolderColors.find(
        AssetBrowserFolderKey(folderPath));
    if (it == ctx.assetBrowserFolderColors.end()) {
        return false;
    }
    outColor = ImGui::ColorConvertU32ToFloat4(it->second);
    return true;
}

ImVec4 AssetBrowserPanel::ResolveEntryColor(const Entry& e, const EditorContext& ctx) const
{
    ImVec4 folderColor;
    if (e.isDir && TryGetFolderColor(ctx, e.path, folderColor)) {
        return folderColor;
    }
    return EntryColor(e);
}

void AssetBrowserPanel::DrawFolderColorMenu(const std::string& folderPath, EditorContext& ctx)
{
    // 彩度を抑えた 8 色。フォルダの識別が目的なので、アセット種別の色と
    // competing しない程度の明度に揃える (タイル一面が原色になると帯が読めない)。
    static constexpr ImVec4 kPresets[] = {
        { 0.86f, 0.30f, 0.30f, 1.0f }, { 0.90f, 0.55f, 0.20f, 1.0f },
        { 0.88f, 0.80f, 0.25f, 1.0f }, { 0.40f, 0.78f, 0.38f, 1.0f },
        { 0.28f, 0.72f, 0.72f, 1.0f }, { 0.32f, 0.56f, 0.90f, 1.0f },
        { 0.62f, 0.42f, 0.88f, 1.0f }, { 0.88f, 0.45f, 0.72f, 1.0f },
    };
    constexpr ImGuiColorEditFlags kSwatchFlags =
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha;

    // 現在色はイテレータではなく値で持つ。このメニューの中で色を確定すると unordered_map
    // へ挿入が起き、保持していたイテレータが無効化される (以降の参照が未定義動作になる)。
    const std::string key = AssetBrowserFolderKey(folderPath);
    const auto found = ctx.assetBrowserFolderColors.find(key);
    const bool     hasColor     = found != ctx.assetBrowserFolderColors.end();
    const uint32_t currentColor = hasColor ? found->second : 0u;

    // 設定済みかどうかはラベル自体で示す。色見本をラベルの左に描かないのは、メニュー項目は
    // 行幅いっぱいに広がるため、SameLine で図形を差し込むと当たり判定と表示がずれるため。
    if (!ImGui::BeginMenu(LOC(hasColor ? "Folder Color ●" : "Folder Color"))) {
        return;
    }

    const auto apply = [&](const ImVec4* picked) {
        OpArgs args;
        args.Set("path", folderPath);
        args.Set("recursive", m_folderColorApplyRecursive);
        if (picked) {
            args.Set("color", FormatAssetBrowserFolderColor(ImGui::ColorConvertFloat4ToU32(*picked)));
        }
        const auto result = RunOperator(ctx, picked ? "asset.folder_color.set" : "asset.folder_color.clear", args);
        if (result.ok && picked) {
            ImGui::CloseCurrentPopup();
        }
    };

    const float swatch = ImGui::GetFrameHeight();

    // 現在の色。設定済みのフォルダで「今どれが効いているのか」を最初に見せる。
    if (hasColor) {
        ImGui::TextDisabled("%s", LOCT("Current Color"));
        ImGui::ColorButton("##current", ImGui::ColorConvertU32ToFloat4(currentColor),
                           kSwatchFlags,
                           { swatch * 4.0f + ImGui::GetStyle().ItemSpacing.x * 3.0f, swatch });
        ImGui::Separator();
    }

    ImGui::Checkbox(LOC("Apply to Subfolders"), &m_folderColorApplyRecursive);
    ImGui::Separator();
    ImGui::TextDisabled("%s", LOCT("Color Presets"));
    for (int i = 0; i < IM_ARRAYSIZE(kPresets); ++i) {
        ImGui::PushID(i);
        if (ImGui::ColorButton("##preset", kPresets[i], kSwatchFlags, { swatch, swatch })) {
            apply(&kPresets[i]);
        }
        ImGui::PopID();
        if (i % 4 != 3) {
            ImGui::SameLine();
        }
    }

    if (!ctx.assetBrowserRecentFolderColors.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("%s", LOCT("Recent Colors"));
        for (std::size_t i = 0; i < ctx.assetBrowserRecentFolderColors.size(); ++i) {
            const ImVec4 color = ImGui::ColorConvertU32ToFloat4(
                ctx.assetBrowserRecentFolderColors[i]);
            ImGui::PushID(static_cast<int>(i) + 1000);
            const bool picked = ImGui::ColorButton("##recent", color, kSwatchFlags, { swatch, swatch });
            ImGui::PopID();
            if (picked) {
                apply(&color);
                break;
            }
            if (i % 4 != 3 && i + 1 < ctx.assetBrowserRecentFolderColors.size()) {
                ImGui::SameLine();
            }
        }
    }

    ImGui::Separator();
    if (ImGui::BeginMenu(LOC("Custom Color..."))) {
        if (ImGui::IsWindowAppearing() || m_folderColorPickerPath != key) {
            m_folderColorPickerPath  = key;
            m_folderColorPickerValue = hasColor
                ? ImGui::ColorConvertU32ToFloat4(currentColor)
                : ImVec4{ 0.80f, 0.60f, 0.10f, 1.0f };
        }
        ImGui::ColorPicker3("##custom", &m_folderColorPickerValue.x,
                            ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_DisplayHex);
        if (ImGui::Button(LOC("Apply"), { -FLT_MIN, 0.0f })) {
            apply(&m_folderColorPickerValue);
        }
        ImGui::EndMenu();
    }

    ImGui::Separator();
    if (ImGui::MenuItem(LOC("Reset to Default"), nullptr, false,
                        hasColor || m_folderColorApplyRecursive)) {
        apply(nullptr);
    }

    ImGui::EndMenu();
}

ImVec4 AssetBrowserPanel::EntryColor(const Entry& e)
{
    if (e.isDir) {
        return { 0.80f, 0.60f, 0.10f, 1.0f };
    }
    if (const ExtGroup* g = FindGroup(asset::ClassifyAssetExtension(e.ext))) {
        return g->color;
    }
    if (e.ext.empty()) {
        return { 0.38f, 0.38f, 0.38f, 1.0f };
    }
    // 未知拡張子: ハッシュで自動着色
    return ColorFromExt(e.ext);
}

const char* AssetBrowserPanel::EntryLabel(const Entry& e)
{
    if (e.isDir) {
        return "DIR";
    }
    if (const ExtGroup* g = FindGroup(asset::ClassifyAssetExtension(e.ext))) {
        return g->label;
    }
    // 未知拡張子: 拡張子文字列をそのままラベルに使う (最大 6 文字、先頭の . を除く)。
    // 静的バッファに詰めることでどんな拡張子でもラベル表示でき、ImGui はフレーム内で
    // 文字列を参照するため static thread_local を使う。
    static thread_local char buf[8];
    // skip '.'
    const char* src = e.ext.size() > 1 ? e.ext.c_str() + 1 : e.ext.c_str();
    const std::string upper = util::StringUtils::ToUpper(src);
    const std::size_t len = std::min<std::size_t>(upper.size(), 6);
    std::memcpy(buf, upper.data(), len);
    buf[len] = '\0';
    return len > 0 ? buf : "FILE";
}

/// @name フォルダツリー (左ペイン)

bool AssetBrowserPanel::DrawFolderNode(const char* id, const char* name, ImGuiTreeNodeFlags flags)
{
    const float labelX = ImGui::GetCursorScreenPos().x + ImGui::GetTreeNodeToLabelSpacing();
    const bool open = ImGui::TreeNodeEx(id, flags, "%s", "");
    if (!ImGui::IsItemVisible()) {
        return open;
    }
    const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const float size = ImGui::GetFontSize();
    const float middle = (min.y + max.y) * 0.5f;
    const auto glyph = ui::FolderGlyph(name);
    auto& draw = *ImGui::GetWindowDrawList();
    ui::DrawContentGlyph(glyph == ui::ContentGlyph::NONE ? ui::ContentGlyph::FOLDER : glyph,
                         {labelX + size * 0.5f, middle}, size, ImGui::GetColorU32(ImGuiCol_Text));
    const float left = labelX + size + ImGui::GetStyle().ItemInnerSpacing.x;
    if (left < max.x)
        ImGui::RenderTextEllipsis(&draw, {left, middle - size * 0.5f}, max, max.x,
                                  name, name + std::strlen(name), nullptr);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && left + ImGui::CalcTextSize(name).x > max.x) {
        ImGui::SetTooltip("%s", name);
    }
    return open;
}

void AssetBrowserPanel::DrawFolderTree(const std::string& dirPath, EditorContext& ctx)
{
    const std::string normDir = util::path_util::NormalizePathSeparators(dirPath);
    auto it = m_treeCache.find(normDir);
    if (it == m_treeCache.end()) {
        // フォルダとファイルの両方を積む。ファイルを描くかどうかは m_treeShowFiles が決めるが、
        // キャッシュには常に入れておく。トグルのたびに捨てると開き直すたびに再走査が走るが、
        // 走査するのは «展開済みのフォルダ» だけなので持っておく方が安い。
        std::vector<Entry> newEntries;
        for (const auto& p : util::dir_util::ListAll(normDir)) {
            Entry e;
            e.path  = util::path_util::NormalizePathSeparators(p);
            e.name  = util::path_util::GetFilename(p);
            e.isDir = util::dir_util::IsDirectory(p);
            if (!ShouldDisplayEntry(e.path, e.name, e.isDir)) {
                continue;
            }
            if (!e.isDir) {
                e.ext = util::StringUtils::ToLower(util::path_util::GetExtension(e.path));
            }
            newEntries.push_back(std::move(e));
        }
        // マウント (外部フォルダ) は Assets ツリーには混ぜず、左ペインの "EXTERNAL"
        // セクション (OnRenderContent) で専用に列挙する。ここでは実フォルダのみ扱う。
        // フォルダを先に、その中で名前順。エクスプローラーと同じ並びにする。
        std::stable_sort(newEntries.begin(), newEntries.end(),
                         [](const Entry& a, const Entry& b) {
            if (a.isDir != b.isDir) {
                return a.isDir;
            }
            return a.name < b.name;
        });
        it = m_treeCache.emplace(normDir, std::move(newEntries)).first;
    }
    // 参照ではなくコピーを取る。再帰 DrawFolderTree / RefreshDirectory() が m_treeCache に
    // insert/erase すると unordered_map のリハッシュや対象エントリ削除で参照が無効化 (UB) される。
    const std::vector<Entry> dirs = it->second;

    for (const Entry& dir : dirs) {
        // ファイルはフォルダの後ろにまとまっている (キャッシュ構築時にそう並べた)。
        if (!dir.isDir) {
            if (m_treeShowFiles) {
                DrawTreeFileRow(dir, ctx);
            }
            continue;
        }
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow
                                 | ImGuiTreeNodeFlags_SpanAvailWidth;
        const bool isCurrent = util::path_util::SamePathText(dir.path, m_currentPath);
        if (isCurrent) {
            flags |= ImGuiTreeNodeFlags_Selected;
        }

        // 表示名は Assets 側の仮想名、ID は実パスにすることで同名マウントでも ImGui ID が衝突しない。
        // 現在フォルダはアクセント色の塗りで強調する (既定の薄い選択色より目立たせる)。
        if (isCurrent) {
            ImGui::PushStyleColor(ImGuiCol_Header, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
        }
        // 色を設定したフォルダは行名自体をその色で描き、ツリーを畳んだ状態でも
        // グリッド側のカードと同じ色で対応が取れるようにする。
        ImVec4 folderColor;
        const bool colored = !isCurrent && TryGetFolderColor(ctx, dir.path, folderColor);
        if (colored) {
            ImGui::PushStyleColor(ImGuiCol_Text, folderColor);
        }
        const bool open = DrawFolderNode(dir.path.c_str(), dir.name.c_str(), flags);
        if (colored) {
            ImGui::PopStyleColor();
        }
        if (isCurrent) {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
            ImGui::GetDragDropPayload()) {
            ui::DrawSelectionBackground(ImGui::GetWindowDrawList(),
                                        ImGui::GetItemRectMin(),
                                        ImGui::GetItemRectMax(),
                                        {.selected = true, .hovered = true},
                                        3.0f);
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
            m_currentPath = dir.path;
            RefreshDirectory();
        }
        ImGui::PushID(dir.path.c_str());
        DrawEntryContextMenu(dir, ctx, false);
        ImGui::PopID();
        // ヒエラルキーエンティティをフォルダノードにドロップ → そのフォルダへ Prefab 保存
        if (ImGui::BeginDragDropTarget()) {
            if (SaveHierarchyPayloadAsPrefab(
                    ImGui::AcceptDragDropPayload("FBZZ_HIERARCHY_ENTITY"), ctx, dir.path)) {
                RefreshDirectory();
            }
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
                std::string sourcePath;
                if (ReadAssetDragPayload(p, sourcePath)) {
                    QueueAssetMove(sourcePath, dir.path);
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (open) {
            DrawFolderTree(dir.path, ctx);
            ImGui::TreePop();
        }
    }
}

void AssetBrowserPanel::ToggleEntrySelection(EditorContext& ctx, const std::string& path)
{
    if (m_selectedPaths.empty() && !ctx.selectedAssetPath.empty()) {
        m_selectedPaths.insert(ctx.selectedAssetPath);
    }
    if (m_selectedPaths.erase(path) == 0) {
        m_selectedPaths.insert(path);
        SelectAsset(ctx, path);
    } else if (ctx.selectedAssetPath == path) {
        SelectAsset(ctx, m_selectedPaths.empty() ? std::string{} : *std::min_element(m_selectedPaths.begin(), m_selectedPaths.end()));
    }
}

void AssetBrowserPanel::DrawTreeFileRow(const Entry& e, EditorContext& ctx)
{
    // 行ごとに ID を分けるのは、DrawEntryContextMenu は固定文字列 "##entry_ctx" でポップアップを
    // 引くため、囲まないと同じツリー内の全ファイル行が同一 ID になり、1 行の右クリックで
    // 全行が開こうとするため。グリッド側 (DrawEntry) も同じ理由でパスを PushID している。
    ImGui::PushID(e.path.c_str());

    const bool selected = e.path == ctx.selectedAssetPath || m_selectedPaths.contains(e.path);

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_Leaf
                             | ImGuiTreeNodeFlags_NoTreePushOnOpen
                             | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (selected) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }

    // 名前は通常の文字色で描く。種別で色を付けないのは、ツリーで色が意味を持つのは
    // フォルダの色分けだけで、ファイルまで着色すると色が 2 つの意味を持って読めなくなるため。
    ImGui::TreeNodeEx(e.path.c_str(), flags, "%s", e.name.c_str());

    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 rowMin = ImGui::GetItemRectMin();
    DrawOriginalTypeIcon({ rowMin.x + ImGui::GetStyle().FramePadding.x,
                           rowMin.y + ImGui::GetStyle().FramePadding.y }, ImGui::GetFontSize(), e);
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        m_treeRowDragStarted = false;
    }

    // グリッドと同じ payload を出し、ツリーからも参照欄へ直接ドロップできるようにする。
    if (ImGui::BeginDragDropSource()) {
        m_treeRowDragStarted = true;
        PublishAssetDrag(e, ctx);
        ImGui::EndDragDropSource();
    }

    // 選択はここで完結させる。HandleEntryClick を使わないのは、あちらは Shift 範囲選択を
    // グリッドの m_entries に対して解決し、再クリックで遅延リネームに入るため。どちらも
    // «今グリッドに出ているフォルダ» が前提で、ツリーの行には噛み合わない。
    // ドラッグの判定に IsMouseDragging は使えない (離したフレームでは常に false)。
    // 複数選択を運んで別の行の上で離すと、その行の単一選択で選択が潰れていた。
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && !m_treeRowDragStarted) {
        const bool ctrl = ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
        if (ctrl) {
            ToggleEntrySelection(ctx, e.path);
        } else {
            m_selectedPaths.clear();
            SelectAsset(ctx, e.path);
        }
        m_lastClickedPath = e.path;
    }

    // ダブルクリックはグリッドと同じ「開く」。加えて、そのファイルのフォルダへ移動して
    // グリッド側の表示も揃える (木とグリッドが別々の場所を指したままにならない)。
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        const std::string folder = util::path_util::GetDirectory(e.path);
        if (!util::path_util::SamePathText(folder, m_currentPath)) {
            m_pendingNavigate = folder;
            m_scrollToPath    = e.path;
        }
        HandleEntryDoubleClick(e, ctx, true);
    }

    if (hovered) {
        ImGui::SetTooltip("%s", e.path.c_str());
    }
    DrawEntryContextMenu(e, ctx);

    ImGui::PopID();
}

/// @name アイコン描画ユーティリティ

void AssetBrowserPanel::DrawFileIconAt(ImVec2 origin, float sz, const Entry& e, bool hovered,
                                       const ImVec4* colorOverride)
{
    if (DrawOriginalTypeIcon(origin, sz, e, colorOverride)) {
        return;
    }
    const ImVec4 base  = colorOverride ? *colorOverride : EntryColor(e);
    const ImU32 cFill  = ImGui::ColorConvertFloat4ToU32(hovered ? Lighten(base) : base);
    const ImU32 cDark  = ImGui::ColorConvertFloat4ToU32(
        { base.x * 0.50f, base.y * 0.50f, base.z * 0.50f, 1.0f });
    ImDrawList* dl = ImGui::GetWindowDrawList();

    if (e.isDir) {
        const float tabW  = sz * 0.48f;
        const float tabH  = sz * 0.14f;
        const float bodyY = origin.y + tabH;
        const float bodyH = sz * 0.82f;
        const float r     = sz * 0.07f;
        dl->AddRectFilled({ origin.x, origin.y }, { origin.x + tabW, bodyY + r }, cFill, r);
        dl->AddRectFilled({ origin.x, bodyY },    { origin.x + sz,   origin.y + bodyH }, cFill, r);
        dl->AddRect(      { origin.x, bodyY },    { origin.x + sz,   origin.y + bodyH }, cDark, r, 0, 1.0f);
    } else {
        DrawFileIconPolygon(dl, origin, sz, cFill, cDark);
        const char* lbl = EntryLabel(e);
        ImFont* font = ImGui::GetFont();
        const float labelSz = ImGui::GetFontSize() * std::max(1.0f, sz / 64.0f);
        const ImVec2 tsz = font->CalcTextSizeA(labelSz, FLT_MAX, 0.0f, lbl);
        dl->AddText(font, labelSz,
                    { origin.x + (sz - tsz.x) * 0.5f, origin.y + sz * 0.85f * 0.52f - tsz.y * 0.5f },
                    IM_COL32(255, 255, 255, 220), lbl);
    }
}

/// @name アイコン1個 (右ペイン)

void AssetBrowserPanel::DrawAssetPreviewIconAt(ImVec2 origin, float sz, const Entry& e, EditorContext& ctx, bool hovered)
{
    if (e.isDir) {
        ImVec4 folderColor;
        const bool colored = TryGetFolderColor(ctx, e.path, folderColor);
        DrawFileIconAt(origin, sz, e, hovered, colored ? &folderColor : nullptr);
        return;
    }

    // 種別ごとのサムネイル描画は Paint 関数に任せる。描けなかったときだけ拡張子アイコンへ落とす。
    const assetthumbnail::PreviewTarget target{
        e.path, e.name, e.sourceAssetPath, asset::ClassifyAssetExtension(e.ext), e.spriteIndex,
        e.isSubAsset, e.isSpriteSubAsset, e.isInstanceSet };
    const assetthumbnail::PreviewArea area{ origin, sz, hovered };
    const assetthumbnail::PreviewPaintResult result =
        assetthumbnail::PaintAssetPreviewIcon(m_thumbnails, ctx, target, area);
    if (result.drawn) {
        return;
    }
    DrawFileIconAt(origin, sz, e, hovered);
    if (result.showBadge) {
        assetthumbnail::DrawPreviewStateBadge(origin, sz, e.name, result.badge);
    }
}

void AssetBrowserPanel::ResyncAfterWatcherOverflow()
{
    m_treeCache.clear();
    m_assetSubItemsCache.clear();
    m_thumbnails.ClearAll();

    // 取りこぼした Added の分だけ .meta / guid が発行されていない。
    // GuidFromPath は .meta を持つべき拡張子だけを対象に、無ければ発行して索引へ入れる
    // (FBX は Import まで原本の .meta を作らないため除く)。
    for (const std::filesystem::path& p :
         util::dir_util::ListFilesRecursive(util::path_util::FromUtf8(m_rootPath))) {
        const std::string absPath = util::path_util::NormalizePathSeparators(
            util::path_util::ToUtf8(p));
        const std::string ext = util::StringUtils::ToLower(util::path_util::GetExtension(absPath));
        const asset::AssetKind kind = asset::ClassifyAssetExtension(ext);
        if (kind == asset::AssetKind::Meta || kind == asset::AssetKind::Model) {
            continue;
        }
        (void)asset::AssetDatabase::GuidFromPath(absPath);
    }

    AssetSearch::Rebuild();
    if (!util::dir_util::IsDirectory(m_currentPath)) {
        m_currentPath = m_rootPath;
    }
    RefreshDirectory();
    m_importQueue.ScanAndQueueUnimported(m_rootPath);
}

/// @name DrawEntry サブメソッド

void AssetBrowserPanel::DrawEntryBadges(ImDrawList* dl, ImVec2 origin, float sz, const Entry& e)
{
    // 選択・ホバー表現は DrawEntry 側 (SelectionVisuals) が担当する。ここは状態バッジのみ。
    // 生成物が存在しないモデル原本だけに未変換警告を表示する。
    if (!e.isDir && asset::ClassifyAssetExtension(e.ext) == asset::AssetKind::Model && !importrecord::IsAlreadyImported(e.path)) {
        const float r  = sz * 0.15f;
        const float cx = origin.x + sz - r;
        const float cy = origin.y + r;
        dl->AddCircleFilled({ cx, cy }, r, IM_COL32(220, 50, 50, 230));
        const ImVec2 bsz = ImGui::CalcTextSize("!");
        dl->AddText({ cx - bsz.x * 0.5f, cy - bsz.y * 0.5f }, IM_COL32(255, 255, 255, 255), "!");
    }
    // 橙ドット: 未保存変更があるアセット
    // (「再インポートが必要」の印は廃止。ウォッチャーが自動で焼き直し、進行は
    // EditorTaskOverlay に出る)
    if (!e.isDir && AssetDirtyRegistry::IsDirty(e.path)) {
        const float r  = sz * 0.10f;
        const float cx = origin.x + r + 2.0f;
        const float cy = origin.y + r + 2.0f;
        dl->AddCircleFilled({ cx, cy }, r, IM_COL32(255, 160, 30, 230));
    }
    // ▶/▼ 展開トグル: FBX と Sprite Texture はサブアセットを持つ。
    // 素の三角形はサムネイルの絵柄に溶けるので、暗いチップに乗せて押せる場所だと分からせる。
    if (!e.isDir && !e.isSubAsset && e.hasSubAssets) {
        const bool  expanded = m_expandedAssets.contains(e.path);
        // 三角サイズ (クリック判定と共通)
        const float ts   = sz * 0.18f;
        const float bx   = origin.x + 2.0f;
        const float by   = origin.y + sz - ts - 2.0f;
        const float pad  = ts * 0.35f;
        dl->AddRectFilled({ bx - pad, by - pad }, { bx + ts + pad, by + ts + pad },
                          IM_COL32(18, 20, 24, 190), 4.0f);
        const ImU32 col = expanded
            ? EditorTheme::ColorU32(ThemeColor::Accent, 1.0f)
            : IM_COL32(226, 232, 240, 235);
        if (expanded) {
            // ▼ (pointing down)
            dl->AddTriangleFilled(
                { bx,        by },
                { bx + ts,   by },
                { bx + ts * 0.5f, by + ts },
                col);
        } else {
            // ▶ (pointing right)
            dl->AddTriangleFilled(
                { bx,        by },
                { bx,        by + ts },
                { bx + ts,   by + ts * 0.5f },
                col);
        }
    }
    // サブアセットの帯 (親と子を繋ぐ面) は DrawEntry 側の DrawSubAssetBand が描く。
}

void AssetBrowserPanel::HandleEntryClick(const Entry& e, EditorContext& ctx, bool hov)
{
    // マウス押下フレーム: ドラッグ・ダブルクリックフラグをリセット (選択はまだしない)
    if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        m_entryDragStarted    = false;
        m_doubleClickConsumed = false;
    }

    // 選択確定はマウスリリース時
    if (!hov || !ImGui::IsMouseReleased(ImGuiMouseButton_Left) || e.isDir) {
        return;
    }
    if (m_entryDragStarted) {
        return;
    }
    if (m_doubleClickConsumed) {
        m_doubleClickConsumed = false;
        return;
    }

    const bool ctrl  = ImGui::IsKeyDown(ImGuiKey_LeftCtrl)  || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
    const bool shift = ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift);

    if (ctrl) {
        ToggleEntrySelection(ctx, e.path);
        m_lastClickedPath     = e.path;
        m_pendingRenamePath.clear();
    } else if (shift && !m_lastClickedPath.empty()) {
        m_selectedPaths.clear();
        bool inside = false;
        for (const Entry& entry : VisibleEntries()) {
            if (entry.isDir || !PassesTypeFilter(entry)) {
                continue;
            }
            if (entry.path == m_lastClickedPath || entry.path == e.path) {
                inside = !inside;
                m_selectedPaths.insert(entry.path);
            } else if (inside) {
                m_selectedPaths.insert(entry.path);
            }
        }
        SelectAsset(ctx, e.path);
        m_pendingRenamePath.clear();
    } else {
        // 選択済み & 単体選択状態での再クリック → 遅延リネーム
        // 合成パス (::mesh:: 仮想サブアセット) はリネーム不可
        const bool canRename = !e.isMount && !e.isPackageAsset && !e.isSubAsset;
        if (canRename && ctx.selectedAssetPath == e.path && m_selectedPaths.empty()) {
            m_pendingRenamePath  = e.path;
            m_pendingRenameTimer = static_cast<float>(ImGui::GetTime());
            // 待っている間にどれだけ動いたかを測る原点。ここから離れたら «開く / 掴む» とみなす。
            m_pendingRenameMouse = ImGui::GetIO().MousePos;
        } else {
            m_selectedPaths.clear();
            SelectAsset(ctx, e.path);
            m_lastClickedPath     = e.path;
            m_pendingRenamePath.clear();
            // FBX コンテンツ更新をクリック時に実施 (ホバーから移行)
            if (asset::IsMeshLikeKind(asset::ClassifyAssetExtension(e.ext))) {
                m_selectedFbxPath = e.path;
                m_selectedModel   = nullptr;
                if (ctx.resources) {
                    m_selectedModel = asset::AssetManager::LoadAndGet<asset::Model>(e.path);
                }
            } else {
                m_selectedFbxPath.clear();
                m_selectedModel = nullptr;
            }
        }
    }
}

void AssetBrowserPanel::HandleEntryDoubleClick(const Entry& e, EditorContext& ctx, bool hov)
{
    if (!hov || !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        return;
    }
    // ダブルクリックは遅延リネームをキャンセル
    m_pendingRenamePath.clear();
    // 2回目リリースで HandleEntryClick をスキップ
    m_doubleClickConsumed = true;

    // ダブルクリック後に entries が更新される可能性があるため値をコピーする。
    const bool        isDir = e.isDir;
    const std::string path  = e.path;
    const std::string ext   = e.ext;
    const asset::AssetKind kind = asset::ClassifyAssetExtension(ext);

    if (isDir) {
        m_pendingNavigate = path;
        return;
    }

    if (e.isSpriteSubAsset && ctx.openSpriteEditor) {
        ctx.openSpriteEditor(asset::MetaSidecarPath(e.sourceAssetPath));
    } else if (kind == asset::AssetKind::Scene && ctx.activeScene) {
        if (ctx.requestOpenScene) {
            ctx.requestOpenScene(path);
        } else if (SceneIO::Load(*ctx.activeScene, path)) {
            ClearEntitySelection(ctx);
            if (ctx.undoStack) {
                ctx.undoStack->Clear();
            }
            if (ctx.markSceneDirty) {
                ctx.markSceneDirty();
            }
            FBZZ_LOG_INFO("Opened scene: %s", path.c_str());
        } else {
            FBZZ_LOG_ERROR("Failed to open scene: %s", path.c_str());
        }
    } else if (kind == asset::AssetKind::Prefab && ctx.activeScene &&
               (ImGui::GetIO().KeyAlt || ctx.InPrefabEditMode())) {
        // Alt+ダブルクリック: シーンへ置くのではなく、プレファブ本体を編集面で開く。既定は
        // «配置» のままで、編集は破壊的になりうるため明示的な修飾キーと右クリックメニューから
        // だけ入れる。ただし編集面に居る間は Alt 無しでも開く — «別のプレハブへ移る» が主な
        // 用件でそこへの導線が他に無いため (置く方は引き続き Hierarchy / Scene View へのドロップ)。
        ctx.requests.Post(request::OpenPrefabEdit{ NormalizeAssetPath(path) });
    } else if (kind == asset::AssetKind::Prefab && ctx.activeScene) {
        const bool canRecordUndo =
            ctx.undoStack != nullptr && ctx.undoStack->IsRecordingEnabled();
        const std::string before = canRecordUndo
            ? SceneIO::Serialize(*ctx.activeScene)
            : std::string{};
        std::vector<scene::EntityID> roots;
        if (PrefabSerializer::Instantiate(*ctx.activeScene, path, roots)) {
            SelectEntities(ctx, roots);
            const std::string after = canRecordUndo
                ? SceneIO::Serialize(*ctx.activeScene)
                : std::string{};
            if (canRecordUndo && before != after) {
                scene::Scene* scene = ctx.activeScene;
                EditorContext* context = &ctx;
                const auto markDirty = ctx.markSceneDirty;
                auto restore = [scene, context, markDirty](const std::string& snapshot) {
                    if (SceneIO::Deserialize(*scene, snapshot)) {
                        ClearEntitySelection(*context);
                        if (markDirty) {
                            markDirty();
                        }
                    }
                };
                ctx.undoStack->Push(std::make_unique<LambdaCommand>(
                    "Instantiate Prefab",
                    [restore, after]() { restore(after); },
                    [restore, before]() { restore(before); }));
            }
            if (ctx.markSceneDirty) {
                ctx.markSceneDirty();
            }
        }
    } else if (kind == asset::AssetKind::AnimatorController || kind == asset::AssetKind::Vfx
               || kind == asset::AssetKind::BehaviorTree || kind == asset::AssetKind::Synth
               || kind == asset::AssetKind::Sequence) {
        // ドキュメント面へ渡す振り分けは asset.open operator が持つ。分岐を写すと、
        // 対応拡張子を足したときに一部の経路だけ取りこぼす。
        OpArgs args;
        args.Set("path", path);
        RunOperator(ctx, "asset.open", args);
    }
}

/// @brief 選択中パスのスナップショットをクリップボードに積む。OS クリップボードではなく
/// @brief panel ローカルなのは、プロセス跨ぎの貼り付けが対象外で、Copy Path と役割が違うため。
void AssetBrowserPanel::CopySelectionToClipboard()
{
    m_clipboardPaths.clear();
    if (!m_selectedPaths.empty()) {
        m_clipboardPaths.assign(m_selectedPaths.begin(), m_selectedPaths.end());
    } else if (!m_lastClickedPath.empty() && util::file_io::Exists(m_lastClickedPath)) {
        m_clipboardPaths.push_back(m_lastClickedPath);
    }
}

bool AssetBrowserPanel::CanPasteClipboardPath(const std::string& path, const std::string& destination) const
{
    return !m_packageAssetPaths.contains(path) && util::file_io::Exists(path)
        && (!util::dir_util::IsDirectory(path) || !util::path_util::IsChildPathText(destination, path));
}

/// @brief 指定したフォルダへクリップボードの内容を複製する。
/// @brief 生成した実体は Undo 対象外 (取り消したいときは Delete でごみ箱へ送る)。
/// @brief Library/Baked からのコピペは .meta を複製しない仕様のおかげで Extract と同じ結果になる。
/// @brief これを取り出しの正式な動線として認め、そう説明する。
void AssetBrowserPanel::PasteClipboardAssets(EditorContext& ctx, const std::string& destination)
{
    if (m_clipboardPaths.empty() || !util::dir_util::IsDirectory(destination)) {
        return;
    }

    std::vector<std::string> pastedPaths;
    int extractedCount = 0;
    for (const auto& srcPath : m_clipboardPaths) {
        if (!CanPasteClipboardPath(srcPath, destination)) {
            continue;
        }
        const bool isDir = util::dir_util::IsDirectory(srcPath);
        const std::string dstPath = UniqueDestPath(srcPath, destination, isDir);
        if (dstPath.empty()) {
            continue;
        }
        if (!CopyAssetPath(srcPath, dstPath, isDir)) {
            FBZZ_LOG_ERROR("Paste failed: %s -> %s", srcPath.c_str(), dstPath.c_str());
            continue;
        }
        if (IsBakedLibraryPath(srcPath)) {
            ++extractedCount;
        }
        pastedPaths.push_back(dstPath);
    }

    if (pastedPaths.empty()) {
        return;
    }
    OpenMenuFolder(destination);

    // 貼り付けた項目をそのまま選択状態にする。
    m_selectedPaths.clear();
    if (pastedPaths.size() == 1) {
        SelectAsset(ctx, pastedPaths.front());
        m_lastClickedPath     = pastedPaths.front();
    } else if (pastedPaths.size() > 1) {
        m_selectedPaths.insert(pastedPaths.begin(), pastedPaths.end());
        SelectAsset(ctx, pastedPaths.front());
    }

    // 取り出しが起きたことは必ず伝える。黙って独立アセットが増えると、
    // 「なぜ再インポートしても更新されないのか」が後から分からなくなる。
    if (extractedCount > 0) {
        Toast::Success(std::to_string(extractedCount) +
                       " generated asset(s) extracted to Assets");
    }
}

void AssetBrowserPanel::HandleClipboardShortcuts(EditorContext& ctx)
{
    if (!ctx.PanelScopeFocused(HotkeyScope::AssetBrowser)) {
        return;
    }
    // リネーム中や検索ボックス入力中の Ctrl+C/V はテキスト編集として扱う (横取りしない)。
    if (ImGui::GetIO().WantTextInput) {
        return;
    }

    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) {
        CopySelectionToClipboard();
    } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
        PasteClipboardAssets(ctx, m_currentPath);
    }
}

bool AssetBrowserPanel::IsBakedLibraryPath(const std::string& absPath)
{
    // 取り出し対象かどうかは拡張子ではなく「どこに居るか」で決まる。
    // Library/Baked = 再インポートで作り直される生成物、Assets = 人の著作物。
    const std::string normalized = util::StringUtils::ToLower(
        util::path_util::NormalizePathSeparators(absPath));
    return normalized.find("/library/baked/") != std::string::npos;
}

bool AssetBrowserPanel::IsExtractableSubAsset(const Entry& e)
{
    if (e.isDir || !e.isSubAsset) {
        return false;
    }
    // 仮想サブアセット (Sprite の "path::id" / "::mesh::N") は実ファイルではない。
    if (e.isSpriteSubAsset) {
        return false;
    }
    if (e.path.find("::mesh::") != std::string::npos) {
        return false;
    }
    if (!util::file_io::Exists(e.path)) {
        return false;
    }

    // Assets に居る .mat / textures は既に独立した実体なので、複製したいなら
    // 通常の Duplicate を使えばよく、Extract という別概念を増やす必要が無い。
    return IsBakedLibraryPath(e.path);
}

std::string AssetBrowserPanel::ExtractSubAsset(const Entry& e, EditorContext& ctx) const
{
    if (!IsExtractableSubAsset(e)) {
        return {};
    }

    // 取り出し先はモデル原本 の隣。取り出したクリップは、どのモデルから来たのかが
    // 分からなくなると使い道が消えるため、原本と同じ場所に置いて対応を保つ。
    std::string destDir = m_currentPath;
    if (!e.sourceAssetPath.empty()) {
        destDir = util::path_util::GetDirectory(e.sourceAssetPath);
    }
    if (destDir.empty()) {
        destDir = asset::ProjectAssetsDirText(ctx.projectRoot);
    }
    // GetDirectory は末尾に '/' を付けて返す。連結で "//" にならないよう落とす。
    while (!destDir.empty() && (destDir.back() == '/' || destDir.back() == '\\')) {
        destDir.pop_back();
    }
    if (!util::dir_util::EnsureDirectory(destDir)) {
        return {};
    }

    const std::string fileName = util::path_util::GetFilename(e.path);
    std::string destPath = destDir + "/" + fileName;
    // 既存を黙って上書きしない。2 回目の Extract は別名で残す。
    if (util::file_io::Exists(destPath)) {
        const std::size_t dot = fileName.rfind('.');
        const std::string stem = dot == std::string::npos ? fileName : fileName.substr(0, dot);
        const std::string ext  = dot == std::string::npos ? std::string{} : fileName.substr(dot);
        for (int suffix = 1; suffix < 10000; ++suffix) {
            destPath = destDir + "/" + stem + " " + std::to_string(suffix) + ext;
            if (!util::file_io::Exists(destPath)) {
                break;
            }
        }
    }

    if (!CopyAssetPath(e.path, destPath, false)) {
        return {};
    }

    // .meta は複製しない。GUID をコピーすると 2 つの実体が同じ GUID を名乗り、
    // 参照解決が不定になる。作らずに置けばスキャンが新しい GUID を採番する。
    return destPath;
}

void AssetBrowserPanel::OpenMenuFolder(const std::string& path)
{
    m_currentPath = path;
    m_searchBuf[0] = '\0';
    m_searchResultsQuery.clear();
    m_searchResultsTypeFilter = -1;
    RefreshDirectory();
}

void AssetBrowserPanel::RenameMenuAsset(EditorContext& ctx, const std::string& path)
{
    const auto parent = AssetDirectory(path);
    InvalidateTreeCache(parent);
    OpenMenuFolder(parent);
    BeginRenameForPath(path, &ctx);
}

bool AssetBrowserPanel::CanModifyAssetPath(const std::string& path) const
{
    return !util::path_util::SamePathText(path, m_rootPath) && !IsMountedRoot(path)
        && !m_packageAssetPaths.contains(path) && !IsBakedLibraryPath(path)
        && util::file_io::Exists(path);
}

void AssetBrowserPanel::DrawFolderDestinationMenu(EditorContext& ctx, const std::string& directory)
{
    const bool available = util::dir_util::IsDirectory(directory);
    if (ImGui::BeginMenu(LOC("Create Here"), available)) {
        DrawCreateMenu(ctx, directory);
        ImGui::EndMenu();
    }
    const bool canPaste = available && std::any_of(m_clipboardPaths.begin(), m_clipboardPaths.end(),
                                           [&](const std::string& path) { return CanPasteClipboardPath(path, directory); });
    const char* shortcut = util::path_util::SamePathText(directory, m_currentPath) ? "Ctrl+V" : nullptr;
    if (ImGui::MenuItem(LOC("Paste Here"), shortcut, false, canPaste)) {
        m_pendingMenuAction = [this, &ctx, directory] { PasteClipboardAssets(ctx, directory); };
    }
}

void AssetBrowserPanel::DrawAssetLocationMenu(EditorContext& ctx, const std::string& path)
{
    if (ImGui::MenuItem(LOC("Reveal in Explorer"), nullptr, false, util::file_io::Exists(path))) {
        RevealAssetBrowserInExplorer(ctx.projectRoot, path);
    }
    if (ImGui::BeginMenu(LOC("Copy Path"))) {
        if (ImGui::MenuItem(LOC("Absolute Path"))) {
            ImGui::SetClipboardText(path.c_str());
        }
        if (ImGui::MenuItem(LOC("Copy Project Path"))) {
            const auto projectPath = ToProjectAssetPath(path, ctx);
            ImGui::SetClipboardText(projectPath.c_str());
        }
        ImGui::EndMenu();
    }
}

void AssetBrowserPanel::DrawAssetTrashItem(EditorContext& ctx, std::vector<std::string> paths, bool enabled)
{
    if (!ImGui::MenuItem(LOC("Move to Trash"), nullptr, false, enabled)) {
        return;
    }
    const std::string target = paths.size() == 1 ? util::path_util::GetFilename(paths.front()) :
        std::to_string(paths.size()) + " " + LOCT("selected items");
    ModalDialog::OpenConfirm(LOCT("Move to Trash"), target + "\n" +
        LOCT("Move these items and their contents to .fbzz/Trash?"),
        [this, &ctx, paths = std::move(paths)] {
            TrashAssets(paths, ctx);
            for (const auto& path : paths) {
                const auto parent = AssetDirectory(path);
                if (util::path_util::IsChildPathText(m_currentPath, path) && !util::file_io::Exists(path)) {
                    m_currentPath = parent;
                }
                m_thumbnails.Reset(path);
                InvalidateTreeCache(parent);
            }
            RefreshDirectory();
        });
}

void AssetBrowserPanel::DrawAssetEditItems(const Entry& e, EditorContext& ctx, bool canModify)
{
    if (!e.isPackageAsset && !e.isMount && util::file_io::Exists(e.path)) {
        const bool generated = IsBakedLibraryPath(e.path);
        if (ImGui::MenuItem(LOC(generated ? "Copy Generated Asset" : "Copy"))) {
            m_clipboardPaths = { e.path };
        }
        if (generated && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Pasting makes an independent copy in the destination folder."));
        }
    }
    if (!canModify) {
        return;
    }
    if (ImGui::MenuItem(LOC("Rename"))) {
        m_pendingMenuAction = [this, &ctx, path = e.path] { RenameMenuAsset(ctx, path); };
    }
    if (ImGui::MenuItem(LOC("Duplicate"))) {
        m_pendingMenuAction = [this, &ctx, path = e.path, isDir = e.isDir] {
            const auto duplicate = UniqueDuplicatePath(path, isDir);
            if (!duplicate.empty() && CopyAssetPath(path, duplicate, isDir)) {
                RenameMenuAsset(ctx, duplicate);
            } else {
                Toast::Error(std::string(LOCT("Could not duplicate")) + " " + util::path_util::GetFilename(path));
            }
        };
    }
}

void AssetBrowserPanel::DrawFolderContextItems(const Entry& folder, EditorContext& ctx)
{
    const bool available = util::dir_util::IsDirectory(folder.path);
    if (ImGui::MenuItem(LOC("Open Folder"), nullptr, false, available)) {
        m_pendingMenuAction = [this, path = folder.path] { OpenMenuFolder(path); };
    }
    if (!folder.isPackageAsset) {
        DrawFolderDestinationMenu(ctx, folder.path);
    }
    ImGui::Separator();

    const bool canModify = !folder.isPackageAsset && !folder.isMount && CanModifyAssetPath(folder.path);
    if (canModify) {
        DrawAssetEditItems(folder, ctx, true);
    }
    if (available && canModify) {
        DrawFolderColorMenu(folder.path, ctx);
    }
    const auto& bookmarks = ctx.assetBrowserBookmarks;
    const bool favorite = std::any_of(bookmarks.begin(), bookmarks.end(), [&](const auto& path) {
        return util::path_util::SamePathText(path, folder.path);
    });
    if (ImGui::MenuItem(LOC(favorite ? "Remove from Favorites" : "Add to Favorites"), nullptr, false,
                         favorite || available)) {
        m_pendingMenuAction = [&ctx, path = folder.path, favorite] {
            auto& current = ctx.assetBrowserBookmarks;
            if (favorite) {
                std::erase_if(current, [&](const auto& entry) { return util::path_util::SamePathText(entry, path); });
            } else {
                current.push_back(path);
            }
        };
    }
    ImGui::Separator();
    DrawAssetLocationMenu(ctx, folder.path);
    if (canModify) {
        ImGui::Separator();
        DrawAssetTrashItem(ctx, { folder.path });
    }
}

void AssetBrowserPanel::DrawEntryContextMenu(const Entry& e, EditorContext& ctx, bool allowBatch)
{
    if (!ImGui::BeginPopupContextItem("##entry_ctx")) {
        return;
    }

    const bool multi = allowBatch && m_selectedPaths.size() > 1 && m_selectedPaths.contains(e.path);
    if (multi) {
        std::vector<std::string> paths(m_selectedPaths.begin(), m_selectedPaths.end());
        ImGui::TextDisabled("%zu %s", paths.size(), LOCT("selected items"));
        ImGui::Separator();
        const bool canCopy = std::all_of(paths.begin(), paths.end(), [&](const std::string& path) {
            return !m_packageAssetPaths.contains(path) && !IsMountedRoot(path)
                && util::file_io::Exists(path);
        });
        const bool canModify = std::all_of(paths.begin(), paths.end(), [&](const std::string& path) {
            return CanModifyAssetPath(path);
        });
        if (ImGui::MenuItem(LOC("Copy"), "Ctrl+C", false, canCopy)) {
            m_clipboardPaths = paths;
        }
        if (ImGui::MenuItem(LOC("Duplicate"), nullptr, false, canModify)) {
            m_pendingMenuAction = [this, paths] {
                for (const auto& source : paths) {
                    const bool isDir = util::dir_util::IsDirectory(source);
                    const auto duplicate = UniqueDuplicatePath(source, isDir);
                    if (!duplicate.empty() && CopyAssetPath(source, duplicate, isDir)) {
                        InvalidateTreeCache(AssetDirectory(source));
                    } else {
                        Toast::Error(std::string(LOCT("Could not duplicate")) + " " + util::path_util::GetFilename(source));
                    }
                }
                RefreshDirectory();
            };
        }
        ImGui::Separator();
        DrawAssetTrashItem(ctx, std::move(paths), canModify);
        ImGui::EndPopup();
        return;
    }

    const auto title = e.isDir ? NormalizeAssetPath(e.path) : e.name;
    widgets::LabelEllipsis(title.c_str(), ImGui::GetFontSize() * 20.0f);
    if (!e.isDir && IsGlobalSearchActive()) {
        const auto folder = NormalizeAssetPath(AssetDirectory(e.path));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        widgets::LabelEllipsis(folder.c_str(), ImGui::GetFontSize() * 20.0f);
        ImGui::PopStyleColor();
    }
    ImGui::Separator();
    if (e.isDir) {
        DrawFolderContextItems(e, ctx);
        ImGui::EndPopup();
        return;
    }

    // Sprite サブアセットは実ファイルではないため、複製・削除・リネームを出さず、
    // 元画像を編集する操作と安定参照のコピーだけを提供する。
    if (e.isSpriteSubAsset) {
        if (ctx.openSpriteEditor && ImGui::MenuItem(LOC("Open in Sprite Editor"))) {
            ctx.openSpriteEditor(asset::MetaSidecarPath(e.sourceAssetPath));
        }
        if (ImGui::MenuItem(LOC("Copy Sprite Reference"))) {
            const std::string projectReference = ToProjectAssetPath(e.path, ctx);
            ImGui::SetClipboardText(projectReference.c_str());
        }
        if (ImGui::MenuItem(LOC("Reveal Source in Explorer"))) {
            RevealAssetBrowserInExplorer(ctx.projectRoot, e.sourceAssetPath);
        }
        ImGui::EndPopup();
        return;
    }

    // Library/Baked に隔離された生成物 (.anim 等) を Assets へ取り出す
    // 隔離した .anim は再インポートのたびに上書きされるので、手で調整したいときは
    // 上書きされない実体が要る。新しい GUID を振ればモデル原本 から切り離される。
    // 元の参照は書き換えない。全部を新しい方へ向けると「複製したつもりが元も変わった」
    // ことになるので、差し替えるかどうかは人が決める。
    if (IsExtractableSubAsset(e)) {
        if (ImGui::MenuItem(LOC("Extract to Assets"))) {
            const std::string extracted = ExtractSubAsset(e, ctx);
            if (extracted.empty()) {
                Toast::Error(LOCT("Extract failed: ") + e.name);
            } else {
                Toast::Success(LOCT("Extracted ") + util::path_util::GetFilename(extracted));
                // 取り出した実体を選択状態にする。Ctrl+V は貼った項目を選択するため、
                // 同じ «出して続けて編集する» 結果になる操作で選択の扱いが違うと迷う。
                m_pendingMenuAction = [this, &ctx, extracted] {
                    OpenMenuFolder(AssetDirectory(extracted));
                    m_lastClickedPath = extracted;
                    SelectAsset(ctx, extracted);
                };
            }
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "%s", LOCT("Copy this generated asset into Assets/ as an independent file.\n"
                "It stops being overwritten by reimport. Existing references keep\n"
                "pointing at the generated one until you reassign them.\n"
                "\n"
                "Ctrl+C then Ctrl+V does the same thing, but pastes into the\n"
                "folder you are currently viewing."));
        }
        ImGui::Separator();
    }

    // プレファブ本体の編集面へ入る動線。既定のダブルクリックは «シーンへ配置» なので、
    // アセットそのものを直したいときの入口が無かった。シーンに 1 個も置いていない
    // プレファブも編集できる。
    const asset::AssetKind entryKind = asset::ClassifyAssetExtension(e.ext);
    if (assetpreview::IsOpenableDocumentKind(entryKind)) {
        OpArgs args;
        args.Set("path", e.path);
        const char* label = entryKind == asset::AssetKind::Prefab ? "Open Prefab"
            : entryKind == asset::AssetKind::Scene ? "Open Scene" : "Open Asset";
        if (ImGui::MenuItem(LOC(label), nullptr, false, CanInvokeOperator(ctx, "asset.open", args))) {
            m_pendingMenuAction = [&ctx, args = std::move(args)] { RunOperator(ctx, "asset.open", args); };
        }
        ImGui::Separator();
    }

    if (!e.isPackageAsset && !IsBakedLibraryPath(e.path) && asset::ClassifyAssetExtension(e.ext) == asset::AssetKind::Model) {
        // 原本と設定の変更はウォッチャーが自動で焼き直すので、ここは
        // 「変更が無いのに作り直したい」ときの手動経路。
        // ラベルは「再インポート待ちか」ではなく「既に入っているか」で出し分ける
        // (待ちの印はキュー投入から完了までの一瞬しか立たない)。
        const bool imported = importrecord::IsAlreadyImported(e.path);
        if (ImGui::MenuItem(LOC(imported ? "Re-import" : "Import"), nullptr, false,
                            !m_importQueue.IsReimportInFlight(e.path))) {
            // 自動経路と同じ「処理中」の印で二重投入を防ぐ。保存済み設定を読み直してから積む
            // (既定の options で押し流すと、選択メッシュ・クリップ範囲・Loop Time が黙って初期値へ戻る)。
            (void)m_importQueue.RequestReimportWithSavedSettings(e.path);
        }
        if (ImGui::MenuItem(LOC("Import with Settings..."))) {
            m_importSettings.path      = e.path;
            m_importSettings.options   = {};
            m_importSettings.open      = true;
            m_importSettings.visible   = true;
            m_importSettings.needsInit = true;
        }
        ImGui::Separator();
    }
    if (!e.isPackageAsset && !IsBakedLibraryPath(e.path) && asset::IsImportableImageKind(asset::ClassifyAssetExtension(e.ext))) {
        const std::string metaPath = asset::MetaSidecarPath(e.path);
        const bool hasPendingImportSettings = AssetDirtyRegistry::IsDirty(metaPath);
        if (ctx.openSpriteEditor) {
            if (hasPendingImportSettings) {
                ImGui::BeginDisabled();
            }
            if (ImGui::MenuItem(LOC("Open in Sprite Editor"))) {
                asset::TextureAsset textureAsset;
                asset::TexDescSerializer serializer;
                (void)serializer.Load(metaPath, textureAsset);
                if (!IsSpriteTexture(textureAsset.settings.type)) {
                    textureAsset.settings =
                        asset::DefaultSettingsForType(asset::TextureType::Sprite);
                }
                textureAsset.sourcePath = e.path;
                if (textureAsset.settings.sprites.empty()) {
                    asset::SpriteRect sprite;
                    sprite.id = util::GenerateUUID();
                    sprite.name = util::path_util::ToUtf8(
                        util::path_util::FromUtf8(e.path).stem());
                    textureAsset.settings.sprites.push_back(std::move(sprite));
                }
                if (serializer.Save(textureAsset, metaPath)) {
                    ctx.requests.Post(request::RefreshAssetBrowser{});
                    ctx.openSpriteEditor(metaPath);
                }
            }
            if (hasPendingImportSettings) {
                ImGui::EndDisabled();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)
                && hasPendingImportSettings) {
                ImGui::SetTooltip("%s", LOCT("Apply or Revert the Inspector Import Settings first"));
            }
        }
        if (ImGui::MenuItem(LOC("Import Settings..."))) {
            m_textureImportSettings.path        = e.path;
            m_textureImportSettings.open        = true;
            m_textureImportSettings.visible     = true;
            m_textureImportSettings.needsInit   = true;
            m_textureImportSettings.fromWatcher = false;
        }
        ImGui::Separator();
    }
    const bool canModify = !e.isMount && !e.isPackageAsset && CanModifyAssetPath(e.path);
    if (canModify || (!e.isPackageAsset && util::file_io::Exists(e.path))) {
        DrawAssetEditItems(e, ctx, canModify);
        ImGui::Separator();
    }

    if (ImGui::MenuItem(LOC("Find References..."))) {
        StartFindReferences(ctx, e.path);
        m_findRefs.open = true;
    }
    const auto folder = AssetDirectory(e.path);
    if ((IsGlobalSearchActive() || !util::path_util::SamePathText(folder, m_currentPath))
        && ImGui::MenuItem(LOC("Go to Containing Folder"), nullptr, false, util::dir_util::IsDirectory(folder))) {
        m_pendingMenuAction = [this, folder] { OpenMenuFolder(folder); };
    }
    DrawAssetLocationMenu(ctx, e.path);
    if (canModify) {
        ImGui::Separator();
        DrawAssetTrashItem(ctx, { e.path });
    }
    ImGui::EndPopup();
}

void AssetBrowserPanel::DrawEntryRenameLabel(const Entry& e, EditorContext& ctx)
{
    if (m_renamingPath == e.path) {
        // 入力欄は拡張子ぶんの幅を空けて置き、拡張子はその右へ編集不可の文字として描く。
        // 単に編集させないだけだと «最終的にどんなファイル名になるのか» が見えないため、
        // 並べて出すことで固定されていることと結果の両方が一目で分かる。
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float extWidth = m_renameExtension.empty()
            ? 0.0f
            : ImGui::CalcTextSize(m_renameExtension.c_str()).x + spacing;
        // グリッドのセル幅は可変なので、名前が 1 文字も打てない幅にならないよう下限を設ける。
        const float inputWidth = (std::max)(m_iconSize - extWidth, 40.0f);

        ImGui::SetNextItemWidth(inputWidth);
        // バッファが拡張子を含まなくなったので、ImGui 既定の «フォーカス時に全選択» が
        // そのまま望みの挙動 (名前部分だけ選択) になる。手動の範囲指定は不要。
        if (m_renameNeedFocus) {
            ImGui::SetKeyboardFocusHere();
            m_renameNeedFocus = false;
        }
        constexpr ImGuiInputTextFlags renameFlags = ImGuiInputTextFlags_EnterReturnsTrue;
        const bool enterPressed = ImGui::InputText("##rename", m_renameBuffer,
                                                   sizeof(m_renameBuffer), renameFlags);
        // 直後に拡張子ラベルを描くと IsItemDeactivated() の対象がそちらへ移り、
        // «他所をクリックしてリネームを中断する» 経路が死ぬため、ここで確定させる。
        const bool inputDeactivated = ImGui::IsItemDeactivated();

        if (!m_renameExtension.empty()) {
            ImGui::SameLine(0.0f, spacing);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", m_renameExtension.c_str());
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", LOCT("The extension is fixed: it identifies the asset type"));
            }
        }

        if (enterPressed) {
            if (m_renameBuffer[0] != '\0') {
                const std::string dir     = util::path_util::GetDirectory(e.path);
                const std::string newPath = dir + m_renameBuffer + m_renameExtension;
                if (newPath != e.path) {
                    auto doRename = [this, oldPath = e.path, newPath, context = &ctx]() {
                        // .meta サイドカーも一緒に動かし、GUID 索引を追随させる。
                        if (!MoveAssetWithSidecar(oldPath, newPath)) {
                            FBZZ_LOG_ERROR("Rename failed: %s -> %s", oldPath.c_str(), newPath.c_str());
                        } else {
                            // リネームも Undo 履歴には積まない (移動・生成・削除と同じ扱い)。
                            // ファイル名はディスクの状態であり、シーン編集の履歴に混ぜると
                            // Scene View の Ctrl+Z がアセットを勝手に改名することになる。
                            context->requests.Post(request::RefreshAssetBrowser{});
                            if (m_selectedFbxPath == oldPath) {
                                m_selectedFbxPath = newPath;
                            }
                            m_thumbnails.Reset(oldPath);
                            RefreshDirectory();
                        }
                    };
                    if (util::file_io::Exists(newPath)) {
                        ModalDialog::OpenConfirm(LOCT("Rename"),
                            "\"" + util::path_util::GetFilename(newPath) + "\" already exists. Overwrite?",
                            std::move(doRename));
                    } else {
                        doRename();
                    }
                }
            }
            m_renamingPath.clear();
            m_renameExtension.clear();
        } else if (inputDeactivated) {
            m_renamingPath.clear();
            m_renameExtension.clear();
        }
    } else {
        const float height = ImGui::GetFrameHeight();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const auto size = ImGui::CalcTextSize(e.name.c_str());
        const float x = origin.x + std::max(0.0f, (m_iconSize - size.x) * 0.5f);
        ImGui::Dummy({m_iconSize, height});
        const ImVec2 max = ImGui::GetItemRectMax();
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), {x, origin.y + (height - size.y) * 0.5f},
                                  max, max.x, e.name.data(), e.name.data() + e.name.size(), &size);

    }
}

void AssetBrowserPanel::DrawEntry(const Entry& e, EditorContext& ctx, const SubAssetBand& band)
{
    ImGui::PushID(e.path.c_str());

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float  sz     = m_iconSize;

    const float labelTop = origin.y + sz + ImGui::GetStyle().ItemSpacing.y;
    const float cardHeight = sz + ImGui::GetStyle().ItemSpacing.y + ImGui::GetFrameHeight();
    // 編集中だけ名前欄を入力ウィジェットへ譲る。通常は名前と絵でクリック・ドラッグ先を共有する。
    const bool editing = m_renamingPath == e.path;
    ImGui::InvisibleButton("##icon", {sz, editing ? sz : cardHeight});
    const bool hov = ImGui::IsItemHovered();
    const bool showInfo = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_NoSharedDelay);
    const bool iconHoveredForMenu = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);

    // 遅延リネーム: «選択済みをもう一度クリック» から一定時間で名前欄へ入る (Explorer 方式)。
    // この待ち時間は «開く» (ダブルクリック) と同じ操作の上に乗っており、2 度目の押下が
    // 判定枠 (既定 0.30 秒) から遅れると開いたつもりが名前欄に入る (実際に発生した)。
    // カーソルが外れた・場所が動いた・ボタンが押された、のいずれかで名前欄へは入らない。
    if (!m_pendingRenamePath.empty() && m_pendingRenamePath == e.path) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const float  dx    = mouse.x - m_pendingRenameMouse.x;
        const float  dy    = mouse.y - m_pendingRenameMouse.y;
        constexpr float kSlopPx = 4.0f;
        const bool moved = (dx * dx + dy * dy) > (kSlopPx * kSlopPx);

        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) ||
            ImGui::IsMouseDown(ImGuiMouseButton_Left) || !hov || moved) {
            m_pendingRenamePath.clear();
        } else if (!e.isMount &&
                   static_cast<float>(ImGui::GetTime()) - m_pendingRenameTimer > 0.5f) {
            BeginRenameForPath(m_pendingRenamePath, &ctx);
            m_pendingRenamePath.clear();
        }
    }

    const bool primarySelected = !e.isDir && e.path == ctx.selectedAssetPath;
    const bool selected = primarySelected || m_selectedPaths.contains(e.path);
    // 複数選択中は「主選択 = Inspector に出ている 1 件」だけを濃く描き分ける。
    // 単一選択のときは主選択かどうかを区別する意味がないので常に濃い表現にする。
    const bool multiSelection = m_selectedPaths.size() > 1;
    const bool emphasized     = primarySelected || !multiSelection;
    // フォーカスを失っている間は彩度を落とす。
    const bool panelFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 tileMin = origin;
    const ImVec2 tileMax = {origin.x + sz, origin.y + cardHeight};

    // サブアセット (FBX 内メッシュ / 画像内スプライト) と展開元の親を 1 本の帯で繋ぐ。
    // 帯は隣接タイルとセル間の中点で接合するため、左右へ bleed だけ伸ばす。
    if (band.active) {
        ui::DrawSubAssetBand(
            dl,
            { tileMin.x - (band.joinLeft  ? band.bleed : 0.0f), tileMin.y },
            { tileMax.x + (band.joinRight ? band.bleed : 0.0f), tileMax.y },
            {.isParent = band.isParent, .openLeft = band.OpenLeft(), .openRight = band.OpenRight()}, 5.0f);
    }

    // Unreal Content Browser 方式のカード
    // 下地 → (色を付けたフォルダだけ) 色の面 → 選択ハイライト → サムネイル → 色の帯。
    // 拡張子ごとの色を敷かないのは、色の意味を 1 系統に保つため — フォルダの色分けは
    // «自分で割り当てた分類» を表すが、種別でも色が付くと読み直しが要る。種別はサムネイルと
    // アイコン内のラベル (MAT / MESH …) が示すので、面の色は使わない。
    ImVec4 folderColor;
    const bool tinted  = e.isDir && TryGetFolderColor(ctx, e.path, folderColor);
    const float footerY = origin.y + sz;

    // ホバーは «点く» のではなく «灯る»。タイルは一覧を舐めるように見るものなので、
    // 一瞬で切り替わると視線の通り道が全部チカチカする。
    const float hoverT = widgets::Animate(ImGui::GetID("##tileHover"), hov ? 1.0f : 0.0f, 16.0f);

    // サブアセットは親の帯に載っているので、カード下地は描かない。描くと帯とカードの
    // 二重の面になり、親子のまとまりを示す帯が読めなくなる。
    if (!band.active) {
        ui::DrawAssetTileCard(dl, tileMin, tileMax, hoverT, 5.0f);
    }
    if (tinted) {
        ui::DrawAssetTileTypeWash(dl, tileMin, tileMax, footerY, folderColor, 5.0f);
    }

    ui::DrawTileSelection(dl, tileMin, tileMax,
        {.selected = selected, .hovered = hov, .primary = emphasized, .focused = panelFocused}, 5.0f);

    // Ping: 参照欄クリックで飛んできた対象を短時間だけ光らせる。選択ハイライトだけだと、
    // 大量のタイルが並ぶ一覧の中で «今どれに飛ばされたのか» を目で拾えないため、
    // Unity の Project ウィンドウと同じく数百 ms のフラッシュで視線を誘導する。
    if (!m_pingPath.empty() && m_pingPath == e.path) {
        constexpr float PING_DURATION = 1.2f;
        const float elapsed = static_cast<float>(ImGui::GetTime()) - m_pingStartTime;
        if (elapsed < 0.0f || elapsed > PING_DURATION) {
            m_pingPath.clear();
        } else {
            // 2 回明滅させてから消える。線形フェードだと「点いて消えた」だけで気づきにくい。
            const float phase = std::fabs(std::cos(elapsed * 6.2831853f));
            const float alpha = phase * (1.0f - elapsed / PING_DURATION);
            const ImVec4 accent = EditorTheme::Color(ThemeColor::Accent);
            dl->AddRect(tileMin, tileMax,
                        ImGui::GetColorU32({ accent.x, accent.y, accent.z, alpha }),
                        5.0f, 0, 2.5f);
        }
    }

    DrawAssetPreviewIconAt(origin, sz, e, ctx, hov);
    DrawEntryBadges(dl, origin, sz, e);

    // 名前欄: 選択中は面で塗って白文字にし、サムネイルの絵柄に左右されず読めるようにする。
    if (selected && m_renamingPath != e.path) {
        ui::DrawTileLabelPlate(dl,
                               { tileMin.x + 2.0f, origin.y + sz + 4.0f },
                               { tileMax.x - 2.0f, tileMax.y - 1.0f },
                               {.primary = emphasized, .focused = panelFocused}, 4.0f);
    }

    // 色を付けたフォルダの帯。選択の塗りと名前欄の下地の上に載せ、常に見えるようにする。
    if (tinted) {
        ui::DrawAssetTileTypeStrip(dl, tileMin, tileMax, footerY, folderColor, 4.0f);
    }

    // ドラッグソース。フォルダも移動対象にし、左ペインのフォルダツリーへ直接整理できるようにする。
    if (!e.isMount && !e.isPackageAsset && ImGui::BeginDragDropSource()) {
        // ドラッグ中はリリース時の選択変更を抑制
        m_entryDragStarted = true;
        PublishAssetDrag(e, ctx);
        ImGui::EndDragDropSource();
    }
    // ドロップターゲット (ディレクトリのみ)
    if (e.isDir && ImGui::BeginDragDropTarget()) {
        // SaveHierarchyPayloadAsPrefab が request::RefreshAssetBrowser を積むため、ここで
        // RefreshDirectory() は呼ばない。DrawEntry の参照列を描画中に無効化してしまう。
        SaveHierarchyPayloadAsPrefab(
            ImGui::AcceptDragDropPayload("FBZZ_HIERARCHY_ENTITY"), ctx, e.path);
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
            std::string sourcePath;
            if (ReadAssetDragPayload(p, sourcePath)) {
                QueueAssetMove(sourcePath, e.path);
            }
        }
        ImGui::EndDragDropTarget();
    }

    if (showInfo && !editing && ImGui::BeginTooltip()) {
        const float wrap = std::min(30.0f * ImGui::GetFontSize(),
                                    ImGui::GetWindowViewport()->WorkSize.x - 4.0f * ImGui::GetStyle().WindowPadding.x);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(1.0f, wrap));
        ImGui::TextUnformatted(e.path.c_str());
        if (e.isMount) {
            ImGui::TextDisabled("%s", LOCT("External source folder mounted under Assets"));
        } else if (asset::ClassifyAssetExtension(e.ext) == asset::AssetKind::BitmapFont) {
            ImGui::TextDisabled("%s", LOCT("Drop this font atlas onto the Font Path of a UI Text component."));
        } else if (asset::ClassifyAssetExtension(e.ext) == asset::AssetKind::Font) {
            ImGui::TextDisabled("%s", LOCT("Drop this font onto the Font Path of a UI Text component. Glyphs are rasterized on demand."));
        }
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }

    // FBX / Sprite Texture の ▶/▼ 三角クリックで展開トグル。
    if (hov && !e.isSubAsset && e.hasSubAssets &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        // 当たり判定はチップ (角丸の下地) の大きさに合わせる。見た目より狭いと
        // 「押したのに開かない」が起きるため、DrawEntryBadges と同じ pad を使う。
        const float ts  = sz * 0.18f;
        const float pad = ts * 0.35f;
        const float bx  = origin.x + 2.0f - pad;
        const float by  = origin.y + sz - ts - 2.0f - pad;
        const float ext = ts + pad * 2.0f;
        const ImVec2 mp = ImGui::GetIO().MousePos;
        if (mp.x >= bx && mp.x <= bx + ext && mp.y >= by && mp.y <= by + ext) {
            if (m_expandedAssets.contains(e.path)) {
                m_expandedAssets.erase(e.path);
            } else {
                m_expandedAssets.insert(e.path);
            }
            m_assetExpandDirty = true;
            ImGui::PopID();
            return;
        }
    }
    HandleEntryClick(e, ctx, hov);
    HandleEntryDoubleClick(e, ctx, hov);
    if (hov && !e.isMount && !editing && ImGui::IsKeyPressed(ImGuiKey_F2)) {
        BeginRenameForPath(e.path, &ctx);
    }
    ImGui::SetCursorScreenPos({origin.x, labelTop});
    {
        const bool renaming = m_renamingPath == e.path;
        const bool tintLabel = selected && !renaming;
        if (tintLabel) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::TileSelectedTextColor());
        }
        DrawEntryRenameLabel(e, ctx);
        if (tintLabel) {
            ImGui::PopStyleColor();
        }
        if (!renaming) {
            if (iconHoveredForMenu && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
                ImGui::OpenPopup("##entry_ctx");
            }
            DrawEntryContextMenu(e, ctx);
        }
    }

    ImGui::PopID();
}

/// @name FBX 内容プレビュー (サブアセットアイコン)

} // namespace fbzz::editor
