/// @file    ImGuiWidgets_AssetState.cpp
/// @brief   アセット選択系ウィジェットが共有するサムネイル・スプライト・テクスチャプレビューのキャッシュと描画部品。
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

/// @brief コンテキストが破棄されるとき、結び付けたウィジェット状態を解放する。
void DestroyWidgetsState(ImGuiContext* /*context*/, ImGuiContextHook* hook)
{
    std::unique_ptr<WidgetsState>(static_cast<WidgetsState*>(hook->UserData)).reset();
}

/// @brief 割り当て済み Sprite のサムネイルを ResourceManager ごとに 1 つ持つ持ち主。
/// @note texId は ResourceManager の GPU 資源に結び付くため、Reset で ReleaseResources が全件を捨てる。
///       使う側は世代を見ず、捨てられた参照は次の問い合わせで解決し直される。
struct AssignedSpriteThumbOwner final : renderer::IGpuResourceOwner {
    std::unordered_map<std::string, AssignedSpriteThumb> cache; ///< Sprite 参照 → 解決済みサムネイル。

    void CreateResources(renderer::ResourceManager& /*resources*/) override {}

    void ReleaseResources(renderer::ResourceManager& /*resources*/) override
    {
        cache.clear();
    }
};

struct TexturePreviewCacheEntry {
    TexturePreview preview; ///< 解決したプレビュー。
    bool           resolved     = false; ///< 解決処理を済ませたか。
};

/// @brief 画像・Sprite 参照のプレビューを ResourceManager ごとに 1 つ持つ持ち主。
/// @note texId は ResourceManager の GPU 資源に結び付くため、Reset で ReleaseResources が全件を捨てる。
struct TexturePreviewCacheOwner final : renderer::IGpuResourceOwner {
    std::unordered_map<std::string, TexturePreviewCacheEntry> cache; ///< 参照 → 解決済みプレビュー。

    void CreateResources(renderer::ResourceManager& /*resources*/) override {}

    void ReleaseResources(renderer::ResourceManager& /*resources*/) override
    {
        cache.clear();
    }
};

} // namespace

namespace internal {

/// @brief 文字列の先頭を省略記号に置き換え、末尾側を残して幅に収める。
/// @param[in] value 元の文字列 (UTF-8)。
/// @param[in] width 収める幅 [px]。省略記号の幅にも足りなければ空文字列。
/// @return 幅に収めた文字列。
/// @note UTF-8 の文字境界で先頭を省略し、接尾辞を残す。
std::string ElideLeadingToWidth(std::string_view value, float width)
{
    constexpr std::string_view ellipsis = "…";
    if (width < ImGui::CalcTextSize(ellipsis.data()).x) {
        return {};
    }
    const char* end = value.data() + value.size();
    if (ImGui::CalcTextSize(value.data(), end).x <= width) {
        return std::string(value);
    }
    const float suffixWidth = width - ImGui::CalcTextSize(ellipsis.data()).x;
    while (!value.empty()) {
        value.remove_prefix(1);
        while (!value.empty() && (static_cast<unsigned char>(value.front()) & 0xc0) == 0x80) {
            value.remove_prefix(1);
        }
        if (ImGui::CalcTextSize(value.data(), end).x <= suffixWidth) {
            break;
        }
    }
    return std::string(ellipsis) + std::string(value);
}

/// @brief 現在の ImGui コンテキストのウィジェット状態を返す。無ければ作ってコンテキストの終了フックへ結び付ける。
/// @pre ImGui のコンテキストが作られ、現在のコンテキストに設定されていること。
/// @note ImGui 自身のコンテキストフック (ImGuiContextHook) の UserData に持たせる。DestroyContext が Shutdown フックを呼ぶので、状態の寿命は ImGui コンテキストと一致する。
/// @see https://github.com/ocornut/imgui/blob/master/imgui_internal.h  ImGuiContextHook / ImGui::AddContextHook
[[nodiscard]] WidgetsState& State()
{
    ImGuiContext* context = ImGui::GetCurrentContext();
    IM_ASSERT(context != nullptr && "widgets::State requires a current ImGui context");
    for (const ImGuiContextHook& hook : context->Hooks) {
        if (hook.Type == ImGuiContextHookType_Shutdown && hook.Callback == &DestroyWidgetsState) {
            return *static_cast<WidgetsState*>(hook.UserData);
        }
    }
    auto created = std::make_unique<WidgetsState>();
    ImGuiContextHook hook;
    hook.Type = ImGuiContextHookType_Shutdown;
    hook.Callback = &DestroyWidgetsState;
    hook.UserData = created.get();
    ImGui::AddContextHook(context, &hook);
    return *created.release();
}

void CompleteAssetPick(const std::string& reference)
{
    auto& ws = State();
    if (ws.picker.fieldId != 0) {
        ws.picker.fieldValue = reference;
        ws.picker.fieldPicked = true;
    } else if (ws.picker.target != nullptr) {
        *ws.picker.target = reference;
        ws.picker.justPickedTarget = ws.picker.target;
    }
}

const std::string* AssetPickerValue()
{
    auto& ws = State();
    return ws.picker.fieldId != 0 ? &ws.picker.fieldValue : ws.picker.target;
}

/// @brief アセットのサムネイルを解決する。
/// @param[in] absPath アセットの絶対パス。
/// @param[in] rel プロジェクト相対パス。
/// @param[in] ext 拡張子。
/// @param[in] res サムネイルのロードに使うリソースマネージャー。
/// @param[in] imgui ImGui のテクスチャ登録に使うレンダラー。
/// @return キャッシュ済みのサムネイル。
/// @note 画像 / マテリアルのサムネイルを解決してキャッシュする (GPU ロードは ResourceManager がキャッシュ)。
const PickerThumb& ResolveThumb(const std::string& absPath, const std::string& rel,
                                const std::string& ext,
                                renderer::ResourceManager* res,
                                renderer::IImGuiRenderer* imgui)
{
    auto& ws = State();
    if (auto it = ws.thumbCache.find(absPath); it != ws.thumbCache.end()) {
        return it->second;
    }

    PickerThumb t;
    if (res && imgui) {
        const asset::AssetKind kind = asset::ClassifyAssetExtension(ext);
        if (asset::IsImageSourceKind(kind)) {
            const auto h = res->Textures().Load(absPath);
            if (h.IsValid()) {
                t.texId = imgui->GetImTextureID(h, *res);
                if (const renderer::ITexture* texture = res->Get(h)) {
                    t.width = texture->GetSourceWidth();
                    t.height = texture->GetSourceHeight();
                }
            }
        } else if (kind == asset::AssetKind::Material) {
            const auto mh = asset::AssetManager::Load<asset::MaterialAsset>(rel);
            if (const auto snapshot = asset::ReadMaterialAuthoring(mh)) {
                const auto* m = &snapshot->Data();
                // アルベドテクスチャがあればそれを、無ければアルベド色をスウォッチにする。
                if (auto tx = m->textures.find("albedo");
                    tx != m->textures.end() && !tx->second.empty()) {
                    const auto h = res->Textures().Load(
                        asset::AssetManager::ResolveAssetPath(tx->second));
                    if (h.IsValid()) {
                        t.texId = imgui->GetImTextureID(h, *res);
                    }
                }
                if (!t.texId) {
                    if (auto pa = m->params.find("albedo");
                        pa != m->params.end() && pa->second.size() >= 3) {
                        t.color = { pa->second[0], pa->second[1], pa->second[2], 1.0f };
                    }
                }
            }
        }
    }
    return ws.thumbCache.emplace(absPath, t).first->second;
}

/// @brief Sprite 型 Texture のサブアセット矩形を解決する。
/// @param[in] absPath Texture の絶対パス。
/// @return Sprite の矩形の一覧。
/// @note Sprite型Textureのサブアセット矩形を.metaから取得する。
/// @note ピッカーを開いている間はキャッシュし、候補行ごとのTOML再解析を避ける。
const std::vector<asset::SpriteRect>& ResolveSprites(const std::string& absPath)
{
    auto& ws = State();
    std::error_code ec;
    const auto writeTime = std::filesystem::last_write_time(
        util::path_util::FromUtf8(asset::MetaSidecarPath(absPath)), ec);

    auto found = ws.spriteCache.find(absPath);
    if (found != ws.spriteCache.end() && found->second.writeTime == writeTime) {
        return found->second.sprites;
    }

    CachedSpriteList entry;
    entry.writeTime = writeTime;
    asset::TextureImportSettings settings;
    if (!ec && asset::GetCachedTextureImportSettings(absPath, settings)
        && IsSpriteTexture(settings.type)) {
        entry.sprites = settings.sprites;
        if (entry.sprites.empty()) {
            // sprites を持たない Single Texture の «全面 1 枚»。ID は無く、
            // 参照は画像名で書く (ResolveSpriteReference の暗黙 Single と対)。
            asset::SpriteRect sprite;
            sprite.name = util::path_util::ToUtf8(
                util::path_util::FromUtf8(absPath).stem());
            entry.sprites.push_back(std::move(sprite));
        }
    }
    return (ws.spriteCache[absPath] = std::move(entry)).sprites;
}

/// @brief 割り当て済みの Sprite 参照を解決する。
/// @param[in] reference Inspector に割り当て済みの Sprite 参照。
/// @return 元 Texture と UV 矩形。
/// @note Inspector に割り当て済みの Sprite 参照を、元 Texture と UV 矩形へ解決する。
/// @note 名前だけでは atlas 内のどの絵か確認できないため、閉じたフィールドにも切り抜き画像を表示する。
const AssignedSpriteThumb& ResolveAssignedSpriteThumb(const std::string& reference)
{
    auto& ws = State();
    static const AssignedSpriteThumb EMPTY;
    if (ws.thumbnailResources == nullptr || ws.thumbnailImGui == nullptr) {
        return EMPTY;
    }

    std::string texturePath;
    std::string spriteName;
    if (!asset::ParseSpriteReference(reference, texturePath, spriteName)) {
        return EMPTY;
    }

    const std::string absPath = asset::AssetManager::ResolveAssetPath(texturePath);
    const std::string metaPath = asset::MetaSidecarPath(absPath);
    std::error_code ec;
    const auto metaWriteTime = std::filesystem::last_write_time(
        util::path_util::FromUtf8(metaPath), ec);

    AssignedSpriteThumb& cached =
        ws.thumbnailResources->Lifetime().AcquireOwnedSystem<AssignedSpriteThumbOwner>().cache[reference];
    if (cached.resolved && cached.metaWriteTime == metaWriteTime) {
        return cached;
    }

    cached = {};
    cached.metaWriteTime = metaWriteTime;
    cached.resolved = true;

    const auto handle = ws.thumbnailResources->Textures().Load(absPath);
    const renderer::ITexture* texture = handle.IsValid()
        ? ws.thumbnailResources->Get(handle) : nullptr;
    if (texture == nullptr) {
        cached.brokenReason = LOCT("The original image cannot be loaded");
        return cached;
    }

    // 矩形の取り出しは Viewport と同じ ResolveSpriteReference に任せる: 独自のフォールバックを持つと描画側と食い違い、
    // Inspector には切り抜きが出ているのに画面はアトラス全面、という一番読み解けない食い違いが起きる。
    const float width = static_cast<float>(std::max<uint32_t>(1, texture->GetSourceWidth()));
    const float height = static_cast<float>(std::max<uint32_t>(1, texture->GetSourceHeight()));
    const asset::ResolvedSprite resolved =
        asset::ResolveSpriteReference(reference, width, height);
    if (!resolved.resolved) {
        cached.brokenReason = resolved.status == asset::SpriteResolveStatus::MetaMissing
            ? LOCT("The .meta of the original image cannot be read (was it imported as a Sprite type?)")
            : LOCT("No Sprite with this ID / name exists in the .meta");
        return cached;
    }

    cached.displayName = resolved.displayName.empty() ? spriteName : resolved.displayName;
    cached.texId = ws.thumbnailImGui->GetImTextureID(handle, *ws.thumbnailResources);
    cached.uvMin = {
        std::clamp(resolved.uvMin.x, 0.0f, 1.0f),
        std::clamp(resolved.uvMin.y, 0.0f, 1.0f)
    };
    cached.uvMax = {
        std::clamp(resolved.uvMax.x, 0.0f, 1.0f),
        std::clamp(resolved.uvMax.y, 0.0f, 1.0f)
    };
    return cached;
}

/// @brief 画像パス / Sprite 参照をサムネイル描画に必要な情報へ解決する。
/// @return 空欄・非画像・描画器未設定なら既定値 (texId は null)。
/// @note パス解決と GPU ハンドル取得は毎フレームやるには重いので覚える。
/// @note デバイスリセットで過去のテクスチャ ID は無効になるため世代で捨てる。
TexturePreview ResolveTexturePreview(const std::string& reference)
{
    auto& ws = State();
    if (reference.empty() || ws.thumbnailResources == nullptr || ws.thumbnailImGui == nullptr) {
        return {};
    }

    std::string texturePath;
    std::string spriteName;
    if (asset::ParseSpriteReference(reference, texturePath, spriteName)) {
        // コマの矩形と «切れている理由» は AssetPathField と同じ解決に任せる。
        // 別々に持つと、欄の表示とサムネイルが違うコマを指しうる。
        const AssignedSpriteThumb& thumb = ResolveAssignedSpriteThumb(reference);
        TexturePreview preview;
        preview.texId  = thumb.texId;
        preview.uvMin  = thumb.uvMin;
        preview.uvMax  = thumb.uvMax;
        preview.broken = !thumb.brokenReason.empty();
        return preview;
    }

    const std::string ext =
        util::StringUtils::ToLower(util::path_util::GetExtension(texturePath));
    if (!asset::IsImageSourceKind(asset::ClassifyAssetExtension(ext))) {
        return {};
    }

    TexturePreviewCacheEntry& entry =
        ws.thumbnailResources->Lifetime().AcquireOwnedSystem<TexturePreviewCacheOwner>().cache[reference];
    if (entry.resolved) {
        return entry.preview;
    }

    entry = {};
    entry.resolved     = true;
    const auto handle = ws.thumbnailResources->Textures().Load(
        asset::AssetManager::ResolveAssetPath(texturePath));
    const renderer::ITexture* texture = handle.IsValid()
        ? ws.thumbnailResources->Get(handle) : nullptr;
    if (texture == nullptr) {
        entry.preview.broken = true;
        return entry.preview;
    }
    entry.preview.texId  = ws.thumbnailImGui->GetImTextureID(handle, *ws.thumbnailResources);
    entry.preview.width  = texture->GetSourceWidth();
    entry.preview.height = texture->GetSourceHeight();
    return entry.preview;
}

/// @brief 透明部分を «黒い絵» と区別するための市松模様を敷く。
void DrawCheckerboard(ImDrawList* dl, ImVec2 min, ImVec2 max, int cells)
{
    const float cellW = (max.x - min.x) / static_cast<float>(cells);
    const float cellH = (max.y - min.y) / static_cast<float>(cells);
    for (int y = 0; y < cells; ++y) {
        for (int x = 0; x < cells; ++x) {
            const ImVec2 cellMin = {
                min.x + cellW * static_cast<float>(x),
                min.y + cellH * static_cast<float>(y)
            };
            const ImVec2 cellMax = {
                std::min(cellMin.x + cellW, max.x),
                std::min(cellMin.y + cellH, max.y)
            };
            dl->AddRectFilled(cellMin, cellMax, ((x + y) & 1) == 0
                ? IM_COL32(70, 70, 70, 255) : IM_COL32(42, 42, 42, 255));
        }
    }
}

/// @brief 拡張子に対応するバッジの色を返す。
/// @param[in] ext 拡張子。
/// @return バッジの色。
/// @note 拡張子 → バッジ色
ImVec4 ExtBadgeColor(const std::string& ext)
{
    // purple
    const asset::AssetKind kind = asset::ClassifyAssetExtension(ext);
    if (kind == asset::AssetKind::Material) {
        return { 0.75f, 0.4f,  0.9f,  1.0f };
    }
    // cyan
    if (kind == asset::AssetKind::GenericAsset || kind == asset::AssetKind::BakedModel) {
        return { 0.3f,  0.85f, 0.9f,  1.0f };
    }
    // blue
    if (kind == asset::AssetKind::Scene) {
        return { 0.45f, 0.65f, 1.0f,  1.0f };
    }
    // yellow
    if (kind == asset::AssetKind::Shader) {
        return { 1.0f,  0.9f,  0.3f,  1.0f };
    }
    // orange
    if (kind == asset::AssetKind::AnimatorController || kind == asset::AssetKind::Animation) {
        return { 1.0f,  0.6f,  0.2f,  1.0f };
    }
    // pink
    if (kind == asset::AssetKind::Skeleton) {
        return { 1.0f,  0.7f,  0.7f,  1.0f };
    }
    // green
    if (asset::IsImageSourceKind(kind)) {
        return { 0.4f,  0.9f,  0.5f,  1.0f };
    }
    // gray
    return { 0.6f, 0.6f, 0.6f, 1.0f };
}

} // namespace internal

void RequestAssetReveal(std::string assetPath, bool selectInInspector)
{
    auto& ws = State();
    if (assetPath.empty()) {
        return;
    }
    // ダブルクリックは「1 回目のクリック (Ping) → 2 回目 (選択)」の順で届く。
    // 同じアセットへの要求なら選択指定を落とさないよう OR で畳む。
    if (ws.revealRequestPending && ws.revealRequest.path == assetPath) {
        selectInInspector = selectInInspector || ws.revealRequest.selectInInspector;
    }
    ws.revealRequest.path              = std::move(assetPath);
    ws.revealRequest.selectInInspector = selectInInspector;
    ws.revealRequestPending            = true;
}

bool ConsumeAssetRevealRequest(AssetRevealRequest& out)
{
    auto& ws = State();
    if (!ws.revealRequestPending) {
        return false;
    }
    out                    = std::move(ws.revealRequest);
    ws.revealRequest        = {};
    ws.revealRequestPending = false;
    return true;
}

} // namespace fbzz::editor::widgets
