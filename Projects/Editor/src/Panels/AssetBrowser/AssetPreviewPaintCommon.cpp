/// @file    AssetPreviewPaintCommon.cpp
/// @brief   サムネイル描画の共通部品 (枠・画像・Sprite・色見本・RT・状態バッジ)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <algorithm>
#include <Editor/UI/Localization.hpp>

namespace fbzz::editor::assetthumbnail {

void DrawThumbnailFrame(ImVec2 origin, float sz, bool hovered)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 bg = hovered ? IM_COL32(42, 45, 52, 255) : IM_COL32(30, 32, 38, 255);
    dl->AddRectFilled(origin, { origin.x + sz, origin.y + sz }, bg, 4.0f);
    // 上明→下暗の縦グラデーションで背景に奥行きを持たせ、プレビューの立体感を補強する。
    // AddRectFilledMultiColor は角丸非対応のため、角丸 (4px) の欠けが届かない
    // 2px 内側へ矩形で重ね、ベースの角丸輪郭を保つ。
    const ImU32 gradTop    = hovered ? IM_COL32(56, 60, 70, 255) : IM_COL32(44, 47, 56, 255);
    const ImU32 gradBottom = hovered ? IM_COL32(30, 32, 38, 255) : IM_COL32(19, 20, 24, 255);
    dl->AddRectFilledMultiColor({ origin.x + 2.0f, origin.y + 2.0f },
                                { origin.x + sz - 2.0f, origin.y + sz - 2.0f },
                                gradTop, gradTop, gradBottom, gradBottom);
    dl->AddRect(origin, { origin.x + sz, origin.y + sz }, IM_COL32(95, 100, 112, 230), 4.0f, 0, 1.0f);
}

void DrawTextureThumbnail(void* rawID, uint32_t width, uint32_t height, ImVec2 origin, float sz, bool hovered)
{
    DrawThumbnailFrame(origin, sz, hovered);
    const float frameH = sz;
    const float w = static_cast<float>(std::max<uint32_t>(1, width));
    const float h = static_cast<float>(std::max<uint32_t>(1, height));
    const float scale = std::min((sz - 8.0f) / w, (frameH - 8.0f) / h);
    const ImVec2 imageSize = { std::max(1.0f, w * scale), std::max(1.0f, h * scale) };
    const ImVec2 imageMin = {
        origin.x + (sz - imageSize.x) * 0.5f,
        origin.y + (frameH - imageSize.y) * 0.5f
    };
    ImGui::GetWindowDrawList()->AddImage(
        widgets::ToImTextureID(rawID),
        imageMin,
        { imageMin.x + imageSize.x, imageMin.y + imageSize.y });
}

/// @brief Sprite Texture の元素材は atlas 全体、仮想サブアセットは個別 SpriteRect を切り抜いて表示する。
/// @note 元画像と個々の Sprite の見た目を同時に比較できる Unity 風の展開表示にする。
void DrawSpriteThumbnail(void* rawID, uint32_t width, uint32_t height,
                                const asset::SpriteRect* sprite,
                                const char* badge,
                                ImVec2 origin, float sz, bool hovered)
{
    DrawThumbnailFrame(origin, sz, hovered);
    const float textureWidth = static_cast<float>(std::max<uint32_t>(1, width));
    const float textureHeight = static_cast<float>(std::max<uint32_t>(1, height));
    ImVec2 uvMin = { 0.0f, 0.0f };
    ImVec2 uvMax = { 1.0f, 1.0f };
    float spriteWidth = textureWidth;
    float spriteHeight = textureHeight;

    if (sprite) {
        spriteWidth = sprite->width > 0 ? static_cast<float>(sprite->width) : textureWidth;
        spriteHeight = sprite->height > 0 ? static_cast<float>(sprite->height) : textureHeight;
        uvMin = {
            std::clamp(static_cast<float>(sprite->x) / textureWidth, 0.0f, 1.0f),
            std::clamp(static_cast<float>(sprite->y) / textureHeight, 0.0f, 1.0f)
        };
        uvMax = {
            std::clamp((static_cast<float>(sprite->x) + spriteWidth) / textureWidth, 0.0f, 1.0f),
            std::clamp((static_cast<float>(sprite->y) + spriteHeight) / textureHeight, 0.0f, 1.0f)
        };
    }

    const float scale = std::min((sz - 8.0f) / std::max(1.0f, spriteWidth),
                                 (sz - 8.0f) / std::max(1.0f, spriteHeight));
    const ImVec2 imageSize = {
        std::max(1.0f, spriteWidth * scale),
        std::max(1.0f, spriteHeight * scale)
    };
    const ImVec2 imageMin = {
        origin.x + (sz - imageSize.x) * 0.5f,
        origin.y + (sz - imageSize.y) * 0.5f
    };
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddImage(widgets::ToImTextureID(rawID), imageMin,
                       { imageMin.x + imageSize.x, imageMin.y + imageSize.y },
                       uvMin, uvMax);

    if (!badge || badge[0] == '\0') {
        return;
    }
    const ImVec2 textSize = ImGui::CalcTextSize(badge);
    const ImVec2 badgeMin = { origin.x + 4.0f, origin.y + 4.0f };
    const ImVec2 badgeMax = { badgeMin.x + textSize.x + 8.0f, badgeMin.y + textSize.y + 4.0f };
    drawList->AddRectFilled(badgeMin, badgeMax, IM_COL32(20, 26, 22, 220), 3.0f);
    drawList->AddText({ badgeMin.x + 4.0f, badgeMin.y + 2.0f },
                       IM_COL32(105, 235, 135, 255), badge);
}

/// @brief メッシュ 1 つを正方形 RT へ焼く。
/// @note 実際の描画は MaterialPreviewCore が持つ。ここは AssetBrowser の «このメッシュをこの色で»
/// @note という呼び出し形をそのまま受けるだけの薄い口で、サムネイルと Inspector / Preview パネルが
/// @note 同じ照明・同じカメラで焼かれる。
bool RenderMeshThumbnail(
    renderer::IRenderer& renderer,
    renderer::ResourceManager& resources,
    const renderer::Mesh& mesh,
    renderer::ResourceHandle<renderer::RenderTargetTag> rt,
    renderer::ResourceHandle<renderer::TextureTag> albedoTexture,
    ImVec4 albedoColor,
    const matpreview::GpuData* materialGpu,
    matpreview::Flavor flavor,
    const asset::MaterialAssetAuthoring* materialAsset,
    bool clearRT,
    math::Vector3 overrideCenter,
    float overrideRadius)
{
    matpreview::RenderDesc desc;
    desc.target          = rt;
    desc.mesh            = &mesh;
    desc.flavor          = flavor;
    desc.material = materialAsset ? std::make_shared<const asset::MaterialAssetAuthoring>(*materialAsset) : nullptr;
    desc.gpu             = materialGpu;
    desc.fallbackTexture = albedoTexture;
    desc.fallbackColor   = { albedoColor.x, albedoColor.y, albedoColor.z, albedoColor.w };
    desc.clear           = clearRT;
    desc.overrideCenter  = overrideCenter;
    desc.overrideRadius  = overrideRadius;
    return matpreview::Render(renderer, resources, desc);
}

void DrawThumbnailLabel(ImDrawList* dl, ImVec2 origin, float sz, const char* badge)
{
    const ImVec2 tsz     = ImGui::CalcTextSize(badge);
    const ImVec2 bMin    = { origin.x + sz - tsz.x - 12.0f, origin.y + sz - tsz.y - 7.0f };
    const ImVec2 bMax    = { origin.x + sz - 4.0f,           origin.y + sz - 3.0f         };
    dl->AddRectFilled(bMin, bMax, IM_COL32(20, 22, 26, 205), 3.0f);
    dl->AddText({ bMin.x + 4.0f, bMin.y + 2.0f }, IM_COL32(235, 240, 245, 230), badge);
}

/// @brief 球に焼けない .mat の種別バッジと色見本。判定も色選びも MaterialPreviewCore と共有する。
const char* MaterialThumbnailBadge(const asset::MaterialAssetAuthoring& asset)
{
    return matpreview::UnsupportedBadge(asset);
}

namespace {

ImVec4 SelectSwatchColor(const asset::MaterialAssetAuthoring& asset)
{
    const math::Vector4 color = matpreview::SwatchColor(asset);
    return { color.x, color.y, color.z, color.w };
}

} // namespace

/// @brief 3D に焼けない .mat の最後の受け皿。色と種別だけでも出して、拡張子アイコンに落とさない。
void DrawMaterialSwatchThumbnail(const asset::MaterialAssetAuthoring& asset, const char* badge,
                                        ImVec2 origin, float sz, bool hovered)
{
    DrawThumbnailFrame(origin, sz, hovered);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const ImVec4 color = SelectSwatchColor(asset);
    const ImU32  top    = ImGui::ColorConvertFloat4ToU32(color);
    const ImU32  bottom = ImGui::ColorConvertFloat4ToU32(
        { color.x * 0.35f, color.y * 0.35f, color.z * 0.35f, 1.0f });

    const float inset = sz * 0.18f;
    const ImVec2 chipMin = { origin.x + inset,      origin.y + inset };
    const ImVec2 chipMax = { origin.x + sz - inset, origin.y + sz - inset };
    dl->AddRectFilledMultiColor(chipMin, chipMax, top, top, bottom, bottom);
    dl->AddRect(chipMin, chipMax, IM_COL32(20, 22, 26, 180), 0.0f, 0, 1.0f);
    DrawThumbnailLabel(dl, origin, sz, badge);
}

void DrawRenderTargetThumbnail(
    renderer::ResourceHandle<renderer::RenderTargetTag> rt,
    ImVec2 origin,
    float sz,
    EditorContext& ctx,
    bool hovered,
    const char* badge)
{
    DrawThumbnailFrame(origin, sz, hovered);
    if (!ctx.imguiRenderer || !ctx.resources || !rt.IsValid()) {
        return;
    }

    void* rawID = ctx.imguiRenderer->GetImTextureID(rt, *ctx.resources, 0);
    if (!rawID) {
        return;
    }

    const float frameH = sz;
    const float margin = std::max(4.0f, sz * 0.06f);
    ImGui::GetWindowDrawList()->AddImage(
        widgets::ToImTextureID(rawID),
        { origin.x + margin, origin.y + margin },
        { origin.x + sz - margin, origin.y + frameH - margin });

    const ImVec2 textSize = ImGui::CalcTextSize(badge);
    const ImVec2 badgeMin = { origin.x + sz - textSize.x - 12.0f, origin.y + frameH - textSize.y - 7.0f };
    const ImVec2 badgeMax = { origin.x + sz - 4.0f, origin.y + frameH - 3.0f };
    ImGui::GetWindowDrawList()->AddRectFilled(badgeMin, badgeMax, IM_COL32(20, 22, 26, 205), 3.0f);
    ImGui::GetWindowDrawList()->AddText({ badgeMin.x + 4.0f, badgeMin.y + 2.0f },
                                        IM_COL32(235, 240, 245, 230), badge);
}

bool RebuildMaterialThumbnailGpuData(MaterialPreview& preview, EditorContext& ctx)
{
    if (!ctx.resources) {
        return false;
    }
    return matpreview::BuildGpuData(preview.gpu, preview.asset, *ctx.resources, ctx.projectRoot);
}

void DrawPreviewStateBadge(ImVec2 origin, float size, const std::string& name, State state)
{
    if (state == State::READY) {
        return;
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float radius = std::clamp(size * 0.13f, 3.0f, 9.0f);
    const ImVec2 center{ origin.x + size - radius - 1, origin.y + size - radius - 1 };
    draw->AddCircleFilled(center, radius + 1, IM_COL32(20, 23, 28, 240));
    const ImU32 color = state == State::FAILED ? IM_COL32(255, 174, 154, 255)
        : state == State::PENDING ? IM_COL32(182, 223, 235, 255) : IM_COL32(200, 205, 215, 255);
    draw->AddCircle(center, radius, color, 16, 1.5f);
    if (state == State::PENDING) {
        draw->AddLine(center, { center.x, center.y - radius * 0.55f }, color, 1.5f);
        draw->AddLine(center, { center.x + radius * 0.5f, center.y }, color, 1.5f);
    } else if (state == State::FAILED) {
        draw->AddLine({ center.x, center.y - radius * 0.5f }, { center.x, center.y + radius * 0.1f }, color, 1.5f);
        draw->AddCircleFilled({ center.x, center.y + radius * 0.5f }, 1, color);
    } else {
        draw->AddLine({ center.x - radius * 0.45f, center.y + radius * 0.45f },
                      { center.x + radius * 0.45f, center.y - radius * 0.45f }, color, 1.5f);
    }
    if (ImGui::IsMouseHoveringRect(origin, { origin.x + size, origin.y + size })) {
        const char* message = state == State::PENDING ? LOCT("Preview loading")
            : state == State::FAILED ? LOCT("Preview failed; changes or Refresh allow retry")
            : LOCT("Preview unavailable for this content or size; asset-type icon shown");
        ImGui::SetTooltip("%s\n%s", name.c_str(), message);
    }
}

} // namespace fbzz::editor::assetthumbnail
