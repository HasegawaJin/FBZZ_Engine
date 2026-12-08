/// @file    ImGuiWidgets_AssetField.cpp
/// @brief   アセットパス入力欄・ドロップ受け口・テクスチャサムネイルのウィジェット。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ImGuiWidgetsInternal.hpp"

#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::editor::widgets {

using namespace internal;

namespace {

bool IsSpritePayload(const ImGuiPayload& payload)
{
    if (payload.Data == nullptr || payload.DataSize <= 1) {
        return false;
    }
    std::string texturePath;
    std::string spriteName;
    return asset::ParseSpriteReference(
        std::string(static_cast<const char*>(payload.Data),
                    static_cast<std::size_t>(payload.DataSize) - 1),
        texturePath, spriteName);
}

} // namespace

namespace internal {

/// @brief 拡張子フィルタ文字列を拡張子ごとに分解する。
/// @param[in] exts フィルタ文字列。null または空なら空の配列。
/// @return 拡張子の配列。
/// @note 拡張子フィルタの分解は AssetSearch と共通にする。
/// @note 薄いラッパーを残す: 呼び出し側が 3 箇所あり、シグネチャ (const char*) も既存のまま維持したいため、実体を共通化しつつ呼び出しは変えない。
std::vector<std::string> SplitFilterExts(const char* exts)
{
    if (!exts || !exts[0]) {
        return {};
    }
    return AssetSearch::ParseExtensionFilter(exts);
}

/// @brief 拡張子フィルタが Sprite サブアセット参照を受けるか判定する。
/// @param[in] allowed 許可する拡張子の配列。
/// @return 受けるなら true。
/// @note この欄は Sprite サブアセット参照を受けるか (kSpriteAssetFilter の規約)。
/// @note フィルター無し (= 何でも受ける欄) も受け皿に含める。
bool AllowsSprites(const std::vector<std::string>& allowed)
{
    return allowed.empty()
        || std::find(allowed.begin(), allowed.end(), ".sprite") != allowed.end();
}

} // namespace internal

bool FilterAcceptsSprites(const char* filterExts)
{
    return AllowsSprites(SplitFilterExts(filterExts));
}

bool AcceptAssetPathDrop(std::string& outPath, const char* filterExts)
{
    bool dropped = false;
    if (ImGui::BeginDragDropTarget()) {
        const std::vector<std::string> allowed = SplitFilterExts(filterExts);
        const bool spritesAllowed = AllowsSprites(allowed);

        // 受けられない Sprite は «押しても何も起きない» にせず、掴んでいる間に理由を出す。離した瞬間に消えると狙いが外れたのか型が違うのか区別できないが、ドロップ前に見えていれば元の画像を掴み直せる。
        if (const ImGuiPayload* peek = ImGui::GetDragDropPayload();
            !spritesAllowed && peek != nullptr && peek->IsDataType("ASSET_PATH")
            && IsSpritePayload(*peek)) {
            ImGui::SetTooltip(LOCT("This field cannot read a Sprite crop.\n"
                              "Drop the source image (even if you do, the crop has no effect and the whole atlas is shown)"));
        } else if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
            const std::string candidate = NormalizeAssetPath(
                std::string(static_cast<const char*>(p->Data),
                            static_cast<size_t>(p->DataSize) - 1));
            std::string texturePath;
            std::string spriteName;
            (void)asset::ParseSpriteReference(candidate, texturePath, spriteName);
            const std::string extension = util::StringUtils::ToLower(
                util::path_util::GetExtension(texturePath));
            if (allowed.empty()
                || std::find(allowed.begin(), allowed.end(), extension) != allowed.end()) {
                outPath = candidate;
                dropped = true;
            }
        }
        ImGui::EndDragDropTarget();
    }
    return dropped;
}

bool AssetPathField(const char* label, std::string& path,
                    const char* filterExts,
                    const std::string& projectRoot,
                    AssetPickerHost host)
{
    auto& ws = State();
    ImGui::PushID(label);
    bool changed = false;
    const ImGuiID fieldId = ImGui::GetID("##assetPickerOwner");

    // 編集用コピーはフレーム末に破棄されるため、ピッカーは参照を保持せず次の描画へ値を返す。
    if (ws.picker.fieldId == fieldId) {
        if (ws.picker.fieldPicked && ImGui::GetFrameCount() - ws.picker.fieldSeenFrame <= 1) {
            path = ws.picker.fieldValue;
            changed = true;
            ws.picker.fieldPicked = false;
            ws.picker.fieldId = 0;
        }
        if (ImGui::GetFrameCount() - ws.picker.fieldSeenFrame <= 1) {
            ws.picker.fieldSeenFrame = ImGui::GetFrameCount();
        }
    }

    // ピッカーがこのターゲットを選択した直後 → 同フレームで changed を通知
    if (ws.picker.justPickedTarget == &path) {
        changed = true;
        ws.picker.justPickedTarget = nullptr;
    }

    constexpr float kBtnW = 26.0f;
    const ImGuiStyle& style = ImGui::GetStyle();

    // InputText 幅を CalcItemWidth() ベースにすることで、
    // ラベルが ImGui 標準のラベル列（右側 ~35% 幅）に収まるようにする。
    // GetContentRegionAvail() を使うとラベルがウィンドウ外に押し出される。
    const float totalWidth = ImGui::CalcItemWidth();
    const bool pickerInline = totalWidth >= kBtnW + style.ItemSpacing.x + ImGui::GetFontSize() * 3.0f;
    const float inputW = pickerInline ? totalWidth - kBtnW - style.ItemSpacing.x : totalWidth;
    // ピッカー位置決め用
    const float fieldLeft = ImGui::GetCursorScreenPos().x;

    // 非フォーカス時は [拡張子バッジ] + ファイル名だけを表示する。
    // 長い相対パスをそのまま InputText に出すと欄の幅で切れて読めない。
    // クリックした瞬間だけフルパス編集用の InputText に切り替える。
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID editingId    = ImGui::GetID("##editing");
    const ImGuiID focusReqId   = ImGui::GetID("##focusReq");
    const bool editing = path.empty() || storage->GetBool(editingId, false);

    if (editing) {
        ImGui::SetNextItemWidth(inputW);
        if (storage->GetBool(focusReqId, false)) {
            ImGui::SetKeyboardFocusHere();
            storage->SetBool(focusReqId, false);
        }
        char buf[512];
        std::snprintf(buf, sizeof(buf), "%s", path.c_str());
        if (ImGui::InputText("##path", buf, sizeof(buf))) {
            path    = NormalizeAssetPath(buf);
            changed = true;
        }
        if (ImGui::IsItemDeactivated()) {
            storage->SetBool(editingId, false);
        }
        if (AcceptAssetPathDrop(path, filterExts)) {
            changed = true;
        }
    } else {
        std::string texturePath;
        std::string spriteName;
        const bool isSprite = asset::ParseSpriteReference(path, texturePath, spriteName);
        const std::string ext =
            util::StringUtils::ToLower(util::path_util::GetExtension(texturePath));
        const AssignedSpriteThumb& spriteThumb = ResolveAssignedSpriteThumb(path);
        const std::string stem = isSprite
            ? (spriteThumb.displayName.empty() ? spriteName : spriteThumb.displayName)
            : util::path_util::ToUtf8(
                util::path_util::FromUtf8(texturePath).stem());
        // 参照が切れているなら、それ自体を表示にする: 解決に失敗した Sprite はアトラス全面で描かれ画面だけでは «そういう絵» と区別が付かないため、割り当てた本人に見える場所で言う。
        const bool spriteBroken = isSprite && !spriteThumb.brokenReason.empty();
        std::string badge = isSprite ? (spriteBroken ? "MISSING" : "SPRITE")
                                     : (ext.size() > 1 ? ext.substr(1) : ext);
        for (char& c : badge) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        const ImVec4 badgeCol = spriteBroken
            ? ImVec4{ 0.95f, 0.35f, 0.35f, 1.0f } : ExtBadgeColor(ext);

        const ImVec2 boxMin  = ImGui::GetCursorScreenPos();
        const ImVec2 boxSize = {
            inputW,
            isSprite ? std::max(34.0f, ImGui::GetFrameHeight()) : ImGui::GetFrameHeight()
        };
        ImGui::InvisibleButton("##display", boxSize);
        const bool hovered = ImGui::IsItemHovered();
        const bool clicked = ImGui::IsItemClicked();
        // ホバー判定と押下判定はツールチップを描く前に確定させる: BeginTooltip 内のテキストで ImGui の「直前のアイテム」が上書きされるため、IsItemClicked 系を後ろで呼ぶと本体ではなく別物を見てしまう。
        const bool doubleClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        const bool rightClicked  = hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 boxMax = { boxMin.x + boxSize.x, boxMin.y + boxSize.y };
        dl->AddRectFilled(boxMin, boxMax,
            ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg),
            style.FrameRounding);
        dl->AddRect(boxMin, boxMax,
            spriteBroken ? IM_COL32(242, 89, 89, 255) : ImGui::GetColorU32(ImGuiCol_Border),
            style.FrameRounding);

        float tx = boxMin.x + style.FramePadding.x;
        const float ty = boxMin.y + (boxSize.y - ImGui::GetTextLineHeight()) * 0.5f;
        if (isSprite && spriteThumb.texId) {
            const float previewSize = boxSize.y - 4.0f;
            const ImVec2 previewMin = { boxMin.x + 2.0f, boxMin.y + 2.0f };
            const ImVec2 previewMax = { previewMin.x + previewSize, previewMin.y + previewSize };
            DrawCheckerboard(dl, previewMin, previewMax, 4);
            dl->AddImageRounded(ToImTextureID(spriteThumb.texId), previewMin, previewMax,
                                spriteThumb.uvMin, spriteThumb.uvMax,
                                IM_COL32_WHITE, 2.0f);
            dl->AddRect(previewMin, previewMax, IM_COL32(0, 0, 0, 100), 2.0f);
            tx = previewMax.x + style.ItemInnerSpacing.x;
        }
        if (!badge.empty()) {
            char badgeLabel[16];
            std::snprintf(badgeLabel, sizeof(badgeLabel), "[%s]", badge.c_str());
            dl->AddText({ tx, ty }, ImGui::GetColorU32(badgeCol), badgeLabel);
            tx += ImGui::CalcTextSize(badgeLabel).x + style.ItemInnerSpacing.x;
        }
        // 右端に収まらない場合は先頭を "…" で省略し、常にファイル名の末尾が見えるようにする。
        const float availTextW = boxMax.x - style.FramePadding.x - tx;
        const std::string shown = ElideLeadingToWidth(stem.empty() ? path : stem, availTextW);
        dl->AddText({ tx, ty }, ImGui::GetColorU32(ImGuiCol_Text), shown.c_str());

        if (hovered) {
            ImGui::BeginTooltip();
            if (isSprite && spriteThumb.texId) {
                ImGui::Image(ToImTextureID(spriteThumb.texId), { 160.0f, 160.0f },
                             spriteThumb.uvMin, spriteThumb.uvMax);
                ImGui::Separator();
            }
            ImGui::TextUnformatted(path.c_str());
            if (spriteBroken) {
                ImGui::Separator();
                ImGui::TextColored({ 0.95f, 0.35f, 0.35f, 1.0f }, "%s",
                                   spriteThumb.brokenReason.c_str());
                ImGui::TextDisabled(LOCT("If run as is, the whole atlas is drawn. Re-cutting in Sprite Editor may change the ID"));
            }
            ImGui::Separator();
            ImGui::TextDisabled(LOCT("Click: show in Asset Browser  /  Double-Click: select and go to Inspector"));
            ImGui::TextDisabled(LOCT("Right-Click: edit path, copy, clear"));
            ImGui::EndTooltip();
        }

        // シングルクリックは Ping、ダブルクリックは
        // Inspector の表示対象そのものを参照先アセットへ移す。
        // ダブルクリック時は clicked / doubleClicked が同時に立つが、
        // RequestAssetReveal が同一パスの要求を畳むので選択指定は落ちない。
        if (clicked) {
            RequestAssetReveal(path, false);
        }
        if (doubleClicked) {
            RequestAssetReveal(path, true);
        }

        // ドロップ受理はメニュー描画より前に置く: BeginDragDropTarget は「直前のアイテム」を受け皿にするため、間に別ウィンドウのアイテム (ポップアップの MenuItem 等) を挟むと本体の矩形を見失う。
        if (AcceptAssetPathDrop(path, filterExts)) {
            changed = true;
        }

        // パスを文字列として直接いじりたいケース (手打ち・貼り付け・参照外し) は
        // クリックから右クリックメニューへ移す。頻度の低い操作に主クリックを使わせない。
        if (rightClicked) {
            ImGui::OpenPopup("##assetFieldMenu");
        }
        if (ImGui::BeginPopup("##assetFieldMenu")) {
            if (ImGui::MenuItem("Show in Asset Browser")) {
                RequestAssetReveal(path, true);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Edit Path...")) {
                storage->SetBool(editingId, true);
                storage->SetBool(focusReqId, true);
            }
            if (ImGui::MenuItem("Copy Path")) {
                ImGui::SetClipboardText(path.c_str());
            }
            if (ImGui::MenuItem("Clear")) {
                path.clear();
                changed = true;
            }
            ImGui::EndPopup();
        }
    }

    if (pickerInline) {
        ImGui::SameLine(0.0f, style.ItemSpacing.x);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        { 3.0f, style.FramePadding.y });
    const bool browse = ImGui::Button("...", { kBtnW, 0.0f });
    ImGui::PopStyleVar();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Browse Assets...");
    }
    if (browse) {
        ws.picker.open        = true;
        ws.picker.host        = host;
        ws.picker.target      = nullptr;
        ws.picker.justPickedTarget = nullptr;
        ws.picker.fieldId = fieldId;
        ws.picker.fieldValue = path;
        ws.picker.fieldPicked = false;
        ws.picker.fieldSeenFrame = ImGui::GetFrameCount();
        ws.picker.projectRoot = projectRoot;
        ws.picker.filterExts  = SplitFilterExts(filterExts);
        ws.picker.search[0]   = '\0';
        ws.picker.anchorPos   = { fieldLeft, ImGui::GetItemRectMax().y + 2.0f };
        // 索引は AssetSearch が保持する。ルートが同じなら再走査は起きない。
        AssetSearch::SetProjectRoot(projectRoot);
    }

    // ラベルを ImGui 標準ラベル列 (右側) に配置。ウィンドウ幅でクリップされる。
    // "##" 始まりは共通 Reflector が左カラムへラベルを描画済みであることを示す。
    if (!(label[0] == '#' && label[1] == '#')) {
        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        ImGui::TextUnformatted(label);
    }

    ImGui::PopID();
    return changed;
}

float TextureThumbnailSize()
{
    // 行の高さから作る。px 直値だと UI スケールが文字だけを拡大したときに
    // サムネイルだけ取り残されて、欄との高さが合わなくなる。
    return std::floor(ImGui::GetFrameHeight() * 2.0f);
}

bool TextureThumbnail(std::string& path, float size, const char* filterExts)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    if (size <= 0.0f) {
        size = TextureThumbnailSize();
    }

    const ImVec2 boxMin = ImGui::GetCursorScreenPos();
    const ImVec2 boxMax = { boxMin.x + size, boxMin.y + size };
    ImGui::InvisibleButton("##texPreview", { size, size });
    // ホバー・押下はツールチップを描く前に確定させる (BeginTooltip 内で «直前のアイテム» が変わる)。
    const bool hovered       = ImGui::IsItemHovered();
    const bool clicked       = ImGui::IsItemClicked();
    const bool doubleClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

    const TexturePreview preview = ResolveTexturePreview(path);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    DrawCheckerboard(dl, boxMin, boxMax, 4);
    if (preview.texId != nullptr) {
        // 縦横比を保って内接させる。引き伸ばすと «この絵で合っているか» の判断に使えない。
        float drawW = size;
        float drawH = size;
        if (preview.width > 0 && preview.height > 0) {
            const float aspect = static_cast<float>(preview.width)
                               / static_cast<float>(preview.height);
            if (aspect >= 1.0f) {
                drawH = size / aspect;
            } else {
                drawW = size * aspect;
            }
        }
        const ImVec2 imageMin = { boxMin.x + (size - drawW) * 0.5f,
                                  boxMin.y + (size - drawH) * 0.5f };
        dl->AddImage(ToImTextureID(preview.texId), imageMin,
                     { imageMin.x + drawW, imageMin.y + drawH },
                     preview.uvMin, preview.uvMax);
    } else {
        // 「未割り当て」と「割り当てたのに読めない」を描き分ける: どちらも «絵が出ない» で同じに見えると、パスの打ち間違いに気付けない。
        const char*  mark     = path.empty() ? "-" : "!";
        const ImVec2 markSize = ImGui::CalcTextSize(mark);
        dl->AddText({ (boxMin.x + boxMax.x - markSize.x) * 0.5f,
                      (boxMin.y + boxMax.y - markSize.y) * 0.5f },
                    path.empty() ? ImGui::GetColorU32(ImGuiCol_TextDisabled)
                                 : IM_COL32(242, 89, 89, 255),
                    mark);
    }
    dl->AddRect(boxMin, boxMax,
                preview.broken ? IM_COL32(242, 89, 89, 255)
                               : ImGui::GetColorU32(hovered ? ImGuiCol_ButtonHovered
                                                            : ImGuiCol_Border),
                style.FrameRounding);

    bool changed = false;
    if (filterExts != nullptr && AcceptAssetPathDrop(path, filterExts)) {
        changed = true;
    }

    // ドラッグ中は AcceptAssetPathDrop 側が «受けられない理由» を出すので重ねない。
    if (hovered && !ImGui::IsDragDropActive()) {
        ImGui::BeginTooltip();
        if (preview.texId != nullptr) {
            constexpr float kLargeSize = 192.0f;
            float largeW = kLargeSize;
            float largeH = kLargeSize;
            if (preview.width > 0 && preview.height > 0) {
                const float aspect = static_cast<float>(preview.width)
                                   / static_cast<float>(preview.height);
                if (aspect >= 1.0f) {
                    largeH = kLargeSize / aspect;
                } else {
                    largeW = kLargeSize * aspect;
                }
            }
            ImGui::Image(ToImTextureID(preview.texId), { largeW, largeH },
                         preview.uvMin, preview.uvMax);
            if (preview.width > 0) {
                ImGui::TextDisabled("%u x %u", preview.width, preview.height);
            }
        } else if (path.empty()) {
            ImGui::TextDisabled(LOCT("Unassigned - drop an image here"));
        } else {
            ImGui::TextColored({ 0.95f, 0.35f, 0.35f, 1.0f }, LOCT("Cannot load"));
        }
        if (!path.empty()) {
            ImGui::TextUnformatted(path.c_str());
            ImGui::TextDisabled(LOCT("Click: show in Asset Browser  /  Double-Click: select and go to Inspector"));
        }
        ImGui::EndTooltip();
    }

    if (!path.empty()) {
        if (clicked) {
            RequestAssetReveal(path, false);
        }
        if (doubleClicked) {
            RequestAssetReveal(path, true);
        }
    }
    return changed;
}

bool TextureSlotField(const char* label, std::string& path,
                      const char* filterExts,
                      const std::string& projectRoot,
                      float thumbSize)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    if (thumbSize <= 0.0f) {
        thumbSize = TextureThumbnailSize();
    }

    ImGui::PushID(label);
    const float rowTopY = ImGui::GetCursorPosY();
    bool changed = TextureThumbnail(path, thumbSize, filterExts);

    ImGui::SameLine(0.0f, style.ItemSpacing.x);
    // 欄はサムネイルの縦中央へ。上端に揃えると «絵と名前が同じ行» に見えない。
    ImGui::SetCursorPosY(rowTopY + (thumbSize - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::PushItemWidth(std::max(96.0f,
        ImGui::CalcItemWidth() - thumbSize - style.ItemSpacing.x));
    changed |= AssetPathField(label, path, filterExts, projectRoot);
    ImGui::PopItemWidth();

    // 行の高さはサムネイルが決める。欄を中央へ下げた分だけ次の行が食い込むため置き直す。
    ImGui::SetCursorPosY(rowTopY + thumbSize + style.ItemSpacing.y);
    ImGui::PopID();
    return changed;
}

} // namespace fbzz::editor::widgets
