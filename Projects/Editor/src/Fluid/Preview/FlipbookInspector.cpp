/// @file    FlipbookInspector.cpp
/// @brief   .mat の [particle] フリップブック節 — アトラスのプレビュー・コマ範囲の編集・アトラス生成
/// @author  Hasegawa Jin
/// @date    2026-09-11

#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Fluid/Preview/FlipbookInspector.hpp>

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Flipbook/Atlas/FlipbookAtlasBaker.hpp>
#include <Engine/Asset/Flipbook/Atlas/FlipbookMotionVectors.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/VFX/Particles/ParticleMaterialSettings.hpp>
#include <Engine/Asset/VFX/Textures/ProceduralVFXTextures.hpp>
#include <Engine/Asset/Texture/TextureAnalysis.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/ResourceOwnerBinding.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <imgui.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor {
namespace {

using asset::ParticleFlipbookSettings;
using scene::ParticleFlipbookMode;

constexpr ImVec4 kWarningColor{ 1.0f, 0.72f, 0.30f, 1.0f };
constexpr ImVec4 kErrorColor{ 1.0f, 0.40f, 0.30f, 1.0f };
constexpr ImU32  kGridLineColor   = IM_COL32(255, 255, 255, 70);
constexpr ImU32  kInactiveCell    = IM_COL32(0, 0, 0, 150);
constexpr ImU32  kHoverCell       = IM_COL32(255, 255, 255, 40);
constexpr ImU32  kRangeFirstColor = IM_COL32(90, 220, 120, 255);
constexpr ImU32  kRangeLastColor  = IM_COL32(240, 150, 60, 255);
constexpr ImU32  kCurrentColor    = IM_COL32(255, 230, 80, 255);

/// @name テクスチャ参照

/// @brief Procedural VFX の出力先フォルダーを返す。
/// @param[in] projectRoot プロジェクトのルートパス。
/// @return Project ごとの Generated 配下のフォルダー。
/// @note Project ごとの Generated 配下へ出し、Engine 同梱 Assets を誤って変更しない。
std::string ProceduralVFXOutputDirectory(const std::string& projectRoot)
{
    if (projectRoot.empty()) {
        return "Assets/Textures/Generated/VFX";
    }
    return projectRoot + "/Assets/Textures/Generated/VFX";
}

/// @brief テクスチャ参照を画像ローダーが開ける実パスへ変換する。
/// @param[in] projectRoot プロジェクトのルートパス。
/// @param[in] reference テクスチャ参照 (パスまたは guid:)。
/// @return 画像ローダーが開ける実パス。
/// @note テクスチャ参照を画像ローダーが開ける実パスへ変換する。
/// @note [textures] は guid: 参照でも保存されるため、projectRoot を継ぎ足すだけでは開けない。
std::string ResolveTextureDiskPath(const std::string& projectRoot, const std::string& reference)
{
    if (reference.empty()) {
        return {};
    }
    if (std::string resolved = asset::AssetManager::ResolveAssetPath(reference); !resolved.empty()) {
        return resolved;
    }
    return ToProjectAssetDiskPath(projectRoot, reference);
}

const std::string& TextureSlot(const asset::MaterialAssetAuthoring& material, const char* slot)
{
    static const std::string kEmpty;
    const auto it = material.textures.find(slot);
    return it != material.textures.end() ? it->second : kEmpty;
}

std::string FileNameOf(const std::string& path)
{
    return util::path_util::ToUtf8(util::path_util::FromUtf8(path).filename());
}

struct AtlasPreview {
    std::string   reference; ///< アトラス画像の参照。
    void*         textureId    = nullptr; ///< ImGui のテクスチャ ID。
    int           width        = 0; ///< アトラスの幅 [画素]。
    int           height       = 0; ///< アトラスの高さ [画素]。
};

/// @brief 覚えた Atlas 画像の持ち主。覚えた内容は ResourceManager のキャッシュを借りた ID なので、リセットでは忘れて読み直す。
/// @note 覚える対象 (AtlasPreview) より後に宣言し、先に破棄して登録を外す。
class AtlasPreviewOwner final : private renderer::IGpuResourceOwner {
public:
    /// @brief 覚えた内容の置き場を結び付けて作る。
    /// @param[in,out] preview 覚えた内容の置き場。この持ち主より長く生きる。
    explicit AtlasPreviewOwner(AtlasPreview& preview) : m_preview(preview) {}

    ~AtlasPreviewOwner() { m_binding.Unbind(); }

    /// @brief この Manager の持ち主として登録する。別の Manager から移ったときは覚えた内容を捨てる。
    /// @param[in] resources 登録先の Manager。
    void Bind(renderer::ResourceManager& resources)
    {
        if (m_binding.IsBoundTo(resources.GetInstanceId())) {
            return;
        }
        m_preview = {};
        m_binding.Bind(resources, *this);
    }

private:
    void CreateResources(renderer::ResourceManager&) override
    {
        // 画像は ResolveAtlasPreview が使う時に引く。
    }

    void ReleaseResources(renderer::ResourceManager&) override
    {
        m_preview = {};
    }

    AtlasPreview& m_preview; ///< 覚えた内容の置き場。
    renderer::ResourceOwnerBinding m_binding; ///< 登録先の Manager との結び付き。
};

/// @brief Atlas の覚えた内容を捨てる。
/// @param[in,out] preview 捨てる対象。
/// @note 生成ツールは同じパスへ上書きすることがある。寸法が変わるので覚えた値を捨てる。
void InvalidateAtlasPreview(AtlasPreview& preview)
{
    preview = {};
}

const AtlasPreview& ResolveAtlasPreview(AtlasPreview& cache, AtlasPreviewOwner& owner,
                                        const std::string& reference,
                                        renderer::ResourceManager* resources,
                                        renderer::IImGuiRenderer* imguiRenderer)
{
    static const AtlasPreview kNone;
    if (reference.empty() || resources == nullptr || imguiRenderer == nullptr) {
        return kNone;
    }
    // デバイスリセット後は過去のテクスチャ ID が全て無効になる。持ち主の ReleaseResources が覚えた内容を捨てる。
    owner.Bind(*resources);
    if (cache.reference == reference) {
        return cache;
    }

    cache           = {};
    cache.reference = reference;
    const auto handle = resources->Textures().Load(asset::AssetManager::ResolveAssetPath(reference));
    if (!handle.IsValid()) {
        return cache;
    }
    cache.textureId = imguiRenderer->GetImTextureID(handle, *resources);
    if (const renderer::ITexture* texture = resources->Get(handle)) {
        cache.width  = static_cast<int>(texture->GetSourceWidth());
        cache.height = static_cast<int>(texture->GetSourceHeight());
    }
    return cache;
}

/// @name 描画の小道具

struct FrameUv {
    ImVec2 min; ///< コマの UV 範囲の左上。
    ImVec2 max; ///< コマの UV 範囲の右下。
};

/// @brief コマ番号を、アトラス内の UV 矩形へ変換する。
/// @param[in] frame コマ番号。
/// @param[in] columns アトラスの列数。
/// @param[in] rows アトラスの行数。
/// @return コマの UV 矩形。
/// @note 左上から行優先。ParticlePass の SpriteRectForFrame と同じ並び。
FrameUv FrameUvRect(int frame, int columns, int rows)
{
    const int x = frame % columns;
    const int y = frame / columns;
    const float invColumns = 1.0f / static_cast<float>(columns);
    const float invRows    = 1.0f / static_cast<float>(rows);
    return { { static_cast<float>(x) * invColumns, static_cast<float>(y) * invRows },
             { static_cast<float>(x + 1) * invColumns, static_cast<float>(y + 1) * invRows } };
}

void DrawChecker(ImDrawList* drawList, const ImVec2& min, const ImVec2& max, float cell)
{
    const int countX = static_cast<int>(std::ceil((max.x - min.x) / cell));
    const int countY = static_cast<int>(std::ceil((max.y - min.y) / cell));
    for (int y = 0; y < countY; ++y) {
        for (int x = 0; x < countX; ++x) {
            const ImVec2 a{ min.x + cell * static_cast<float>(x), min.y + cell * static_cast<float>(y) };
            const ImVec2 b{ (std::min)(a.x + cell, max.x), (std::min)(a.y + cell, max.y) };
            drawList->AddRectFilled(a, b, ((x + y) & 1) == 0
                ? IM_COL32(70, 70, 70, 255) : IM_COL32(42, 42, 42, 255));
        }
    }
}

void DrawStatus(const std::string& status, bool isError)
{
    if (status.empty()) {
        return;
    }
    if (isError) {
        ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
    }
    widgets::TextWrapped("%s", loc::RuntimeText(status.c_str()));
    if (isError) {
        ImGui::PopStyleColor();
    }
}

void DisabledWrapped(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    widgets::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

/// @brief 警告の 1 行を描く。
/// @param[in] text 警告の文面。
/// @param[in] fixLabel 直すボタンの表示名。null ならボタンを出さない。
/// @note 警告 1 行と、あれば直すボタン。
/// @return 直すボタンが押されたら true
bool WarningRow(const char* text, const char* fixLabel = nullptr)
{
    ImGui::PushStyleColor(ImGuiCol_Text, kWarningColor);
    widgets::TextWrapped("! %s", text);
    ImGui::PopStyleColor();
    if (fixLabel == nullptr) {
        return false;
    }
    ImGui::Indent();
    const bool fixed = ImGui::SmallButton(fixLabel);
    ImGui::Unindent();
    return fixed;
}

/// @brief 再生されるコマの幅を返す。
/// @param[in] flipbook Flipbook の設定。
/// @param[in] range 再生範囲の解決結果。
/// @return 再生されるコマの幅 (最後のコマの番号 - 最初のコマの番号)。Random Row では列数 - 1。
/// @note Random Row では行の全列が再生対象になり、Start / End は使われない。
int PlayedSpan(const ParticleFlipbookSettings& flipbook, const asset::FlipbookFrameRange& range)
{
    if (flipbook.spriteRandomRow && range.rows > 1) {
        return range.columns - 1;
    }
    return range.last - range.first;
}

bool IsTimedMode(ParticleFlipbookMode mode)
{
    return mode == ParticleFlipbookMode::FramesPerSecond || mode == ParticleFlipbookMode::PingPong;
}

/// @name UI 状態 (Inspector は 1 つしか開かないため、ファイル内 static で足りる)

struct PreviewState {
    bool  playing  = true; ///< プレビューを再生中か。
    float time     = 0.0f; ///< 再生時刻 [s]。
    float lifetime = 1.0f; ///< 再生 1 周期の長さ [s]。時刻をこの長さで割って周期内の位置を決める。
    bool  lockSeed = false; ///< 乱数シードを周期ごとに変えず固定するか。
    float seed     = 0.37f; ///< 乱数シード。
};

struct GridDetectState {
    std::vector<asset::FlipbookGridCandidate> candidates; ///< 検出したグリッドの候補。
    std::string status; ///< 検出結果のメッセージ。
    bool        statusIsError = false; ///< メッセージがエラーか。
};

struct SequenceBakeState {
    std::string              firstFrame; ///< 最初のコマのファイルパス。
    std::string              scannedFor; ///< 連番を走査した最初のコマのパス。
    std::vector<std::string> frames; ///< 連番のコマのファイルパス。
    std::string              scanError; ///< 走査で起きたエラーメッセージ。
    int                      columns   = 0; ///< アトラスの列数。0 で自動。
    bool                     overwrite = false; ///< 既存ファイルを上書きするか。
    std::string              status; ///< 焼きの結果のメッセージ。
    bool                     statusIsError = false; ///< メッセージがエラーか。
};

struct ProceduralState {
    int         preset       = 0; ///< 手続き生成のプリセット番号。
    int         frameSize    = 128; ///< 1 コマの一辺の画素数。
    int         columns      = 8; ///< アトラスの列数。
    int         rows         = 2; ///< アトラスの行数。
    int         seed         = 1; ///< 乱数シード。
    float       noiseScale   = 4.0f; ///< ノイズの空間スケール。
    float       warpStrength = 0.65f; ///< ノイズを歪ませる強さ。
    bool        generateMotionVectors = false; ///< モーションベクターも生成するか。
    std::string status; ///< 生成結果のメッセージ。
    bool        statusIsError = false; ///< メッセージがエラーか。
};

} // namespace

/// @brief Flipbook Inspector が持つ UI 状態の束。EditorApp が所有し EditorContext::flipbookInspector へ渡す。
struct FlipbookInspectorState {
    PreviewState      preview; ///< 再生プレビューの時間とシード。
    GridDetectState   gridDetect; ///< コマ割り自動検出の結果。
    SequenceBakeState sequenceBake; ///< 連番画像の Atlas 化の入力と結果。
    ProceduralState   procedural; ///< 手続き生成の入力と結果。
    std::string       motionVectorStatus; ///< Motion Vector 生成の結果文。
    bool              motionVectorStatusIsError = false; ///< motionVectorStatus が失敗か。
    /// @note Inspector が同時に開く .mat は 1 つなので、直近の 1 枚だけ覚えれば足りる。
    /// @note パス解決とハンドル引きを毎フレームやり直すと Inspector を開いているだけでファイル探索が走り続けるため、読めなかったことも覚え失敗の再試行を繰り返さない。
    AtlasPreview      atlasPreview;
    AtlasPreviewOwner atlasPreviewOwner{atlasPreview}; ///< atlasPreview の持ち主。atlasPreview より後ろに置き、先に破棄して登録を外す。
};

std::shared_ptr<FlipbookInspectorState> CreateFlipbookInspectorState()
{
    return std::make_shared<FlipbookInspectorState>();
}

namespace {

/// @name 概要

void DrawSummary(const ParticleFlipbookSettings& flipbook, const asset::FlipbookFrameRange& range,
                 const AtlasPreview& atlas)
{
    const int count  = range.columns * range.rows;
    const int played = PlayedSpan(flipbook, range) + 1;
    const float fps  = (std::max)(flipbook.flipbookFramesPerSecond, 0.0f);

    std::string text;
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "%d x %d = %d frames", range.columns, range.rows, count);
    text = buffer;
    if (flipbook.spriteRandomRow && range.rows > 1) {
        std::snprintf(buffer, sizeof(buffer), "  |  %d frames per row, row picked per particle", range.columns);
    } else {
        std::snprintf(buffer, sizeof(buffer), "  |  plays %d-%d (%d)", range.first, range.last, played);
    }
    text += buffer;
    if (atlas.width > 0 && atlas.height > 0) {
        std::snprintf(buffer, sizeof(buffer), "  |  %d x %d px/frame",
                      atlas.width / range.columns, atlas.height / range.rows);
        text += buffer;
    }
    if (flipbook.flipbookMode == ParticleFlipbookMode::FramesPerSecond && fps > 0.0f) {
        std::snprintf(buffer, sizeof(buffer), "  |  loop %.2fs", static_cast<float>(played) / fps);
        text += buffer;
    } else if (flipbook.flipbookMode == ParticleFlipbookMode::PingPong && fps > 0.0f) {
        std::snprintf(buffer, sizeof(buffer), "  |  loop %.2fs",
                      static_cast<float>((std::max)((played - 1) * 2, 1)) / fps);
        text += buffer;
    }
    DisabledWrapped(text.c_str());
}

/// @name アトラス

ImVec2 FitAtlasSize(const AtlasPreview& atlas, int columns, int rows)
{
    const float maxSide = (std::min)(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 22.0f);
    const float aspect = atlas.width > 0 && atlas.height > 0
        ? static_cast<float>(atlas.height) / static_cast<float>(atlas.width)
        : static_cast<float>(rows) / static_cast<float>(columns);
    float width  = maxSide;
    float height = maxSide * aspect;
    if (height > maxSide) {
        height = maxSide;
        width  = maxSide / aspect;
    }
    return { (std::max)(width, 16.0f), (std::max)(height, 16.0f) };
}

/// @brief アトラスのコマを格子で描き、再生範囲を指定させる。
/// @param[in,out] flipbook 範囲を書き戻す Flipbook の設定。
/// @param[in] atlas 描くアトラス。
/// @param[in] live いま再生中のコマ。
/// @note クリックで Start、右クリック / Shift+クリックで End を指定する。
/// @return 範囲を変えたら true
bool DrawAtlasGrid(ParticleFlipbookSettings& flipbook, const AtlasPreview& atlas,
                   const asset::FlipbookFrameSample& live)
{
    bool changed = false;
    const asset::FlipbookFrameRange range = asset::ResolveFlipbookRange(flipbook);
    const int columns    = range.columns;
    const int rows       = range.rows;
    const int frameCount = columns * rows;
    const bool rowDriven = flipbook.spriteRandomRow && rows > 1;

    const ImVec2 size   = FitAtlasSize(atlas, columns, rows);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 end{ origin.x + size.x, origin.y + size.y };
    ImGui::InvisibleButton("##atlas", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    DrawChecker(drawList, origin, end, 10.0f);
    if (atlas.textureId != nullptr) {
        drawList->AddImage(widgets::ToImTextureID(atlas.textureId), origin, end);
    }

    const float cellWidth  = size.x / static_cast<float>(columns);
    const float cellHeight = size.y / static_cast<float>(rows);
    const auto cellMin = [&](int frame) {
        return ImVec2{ origin.x + static_cast<float>(frame % columns) * cellWidth,
                       origin.y + static_cast<float>(frame / columns) * cellHeight };
    };
    const auto cellMax = [&](int frame) {
        const ImVec2 a = cellMin(frame);
        return ImVec2{ a.x + cellWidth, a.y + cellHeight };
    };

    // 再生されないコマを沈める。何が再生されるかを «範囲の数字» ではなく絵で読ませる。
    if (!rowDriven) {
        for (int frame = 0; frame < frameCount; ++frame) {
            if (frame >= range.first && frame <= range.last) {
                continue;
            }
            drawList->AddRectFilled(cellMin(frame), cellMax(frame), kInactiveCell);
        }
    }
    for (int column = 1; column < columns; ++column) {
        const float x = origin.x + cellWidth * static_cast<float>(column);
        drawList->AddLine({ x, origin.y }, { x, end.y }, kGridLineColor);
    }
    for (int row = 1; row < rows; ++row) {
        const float y = origin.y + cellHeight * static_cast<float>(row);
        drawList->AddLine({ origin.x, y }, { end.x, y }, kGridLineColor);
    }
    drawList->AddRect(origin, end, IM_COL32(0, 0, 0, 160));

    if (cellWidth >= ImGui::GetFontSize() * 1.6f && cellHeight >= ImGui::GetFontSize()) {
        char label[8];
        for (int frame = 0; frame < frameCount; ++frame) {
            std::snprintf(label, sizeof(label), "%d", frame);
            const ImVec2 a = cellMin(frame);
            drawList->AddText({ a.x + 3.0f, a.y + 1.0f }, IM_COL32(255, 255, 255, 170), label);
        }
    }

    if (!rowDriven && frameCount > 1) {
        drawList->AddRect(cellMin(range.first), cellMax(range.first), kRangeFirstColor, 0.0f, 0, 2.0f);
        drawList->AddRect(cellMin(range.last), cellMax(range.last), kRangeLastColor, 0.0f, 0, 2.0f);
    }
    if (live.blend > 0.0f && live.nextFrame != live.frame) {
        const ImU32 fade = IM_COL32(255, 230, 80, static_cast<int>(255.0f * live.blend));
        drawList->AddRect(cellMin(live.nextFrame), cellMax(live.nextFrame), fade, 0.0f, 0, 1.5f);
    }
    drawList->AddRect(cellMin(live.frame), cellMax(live.frame), kCurrentColor, 0.0f, 0, 2.5f);

    if (!hovered) {
        return false;
    }

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const int column = std::clamp(static_cast<int>((mouse.x - origin.x) / cellWidth), 0, columns - 1);
    const int row    = std::clamp(static_cast<int>((mouse.y - origin.y) / cellHeight), 0, rows - 1);
    const int frame  = row * columns + column;
    drawList->AddRectFilled(cellMin(frame), cellMax(frame), kHoverCell);

    ImGui::BeginTooltip();
    if (atlas.textureId != nullptr) {
        const FrameUv uv = FrameUvRect(frame, columns, rows);
        const float zoom = ImGui::GetFontSize() * 7.0f;
        const float cellAspect = cellHeight / cellWidth;
        ImGui::Image(widgets::ToImTextureID(atlas.textureId),
                     { zoom, zoom * cellAspect }, uv.min, uv.max);
    }
    ImGui::Text(LOCT("Frame %d  (column %d, row %d)"), frame, column, row);
    if (!rowDriven) {
        widgets::NoteText(LOCT("Click: Start  /  Right-Click or Shift+Click: End"));
    }
    ImGui::EndTooltip();

    if (rowDriven) {
        return false;
    }
    const bool leftClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool setEnd = ImGui::IsMouseClicked(ImGuiMouseButton_Right)
        || (leftClicked && ImGui::GetIO().KeyShift);
    if (setEnd) {
        if (frame < range.first) {
            flipbook.spriteStartFrame = frame;
            flipbook.spriteEndFrame   = range.first;
        } else {
            // 最終コマは «最後まで» (0) で保存する。後から行を足してもそのまま最後まで流れる。
            flipbook.spriteEndFrame = frame == frameCount - 1 ? 0 : (std::max)(frame, 1);
        }
        changed = true;
    } else if (leftClicked) {
        flipbook.spriteStartFrame = frame;
        if (flipbook.spriteEndFrame > 0 && flipbook.spriteEndFrame < frame) {
            flipbook.spriteEndFrame = (std::max)(frame, 1);
        }
        changed = true;
    }
    return changed;
}

/// @name ライブプレビュー

/// @brief プレビューの時刻でいまのコマを引く。
/// @param[in] flipbook Flipbook の設定。
/// @param[in] state プレビューの時刻・寿命・乱数の状態。
/// @return いまのコマの引き当て結果。
/// @note 1 粒子が寿命ごとに生まれ直すとみなして、いまのコマを引く。
asset::FlipbookFrameSample SamplePreview(const ParticleFlipbookSettings& flipbook, const PreviewState& state)
{
    const float lifetime   = (std::max)(state.lifetime, 0.05f);
    const float cycleIndex = std::floor(state.time / lifetime);
    const float age        = state.time - cycleIndex * lifetime;
    float seed = state.seed;
    if (!state.lockSeed) {
        // Random Row / Random Start の «ばらけ方» は 1 粒子を見続けても分からない。
        // 周回ごとに別の粒子として乱数を引き直す (黄金比で散らすと偏りが出にくい)。
        const float shifted = state.seed + cycleIndex * 0.6180339f;
        seed = shifted - std::floor(shifted);
    }
    return asset::EvaluateFlipbookFrame(flipbook, age / lifetime, age, seed);
}

void DrawFramePreview(const AtlasPreview& atlas, const asset::FlipbookFrameRange& range,
                      const asset::FlipbookFrameSample& sample, float side)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy({ side, side });
    const ImVec2 end{ origin.x + side, origin.y + side };
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    DrawChecker(drawList, origin, end, side / 8.0f);

    if (atlas.textureId != nullptr) {
        // コマの縦横比を保って枠へ収める。正方形へ引き伸ばすと細長いコマの動きが読めない。
        const float cellWidth  = atlas.width > 0 ? static_cast<float>(atlas.width) / static_cast<float>(range.columns) : 1.0f;
        const float cellHeight = atlas.height > 0 ? static_cast<float>(atlas.height) / static_cast<float>(range.rows) : 1.0f;
        const float scale = side / (std::max)(cellWidth, cellHeight);
        const ImVec2 size{ cellWidth * scale, cellHeight * scale };
        const ImVec2 a{ origin.x + (side - size.x) * 0.5f, origin.y + (side - size.y) * 0.5f };
        const ImVec2 b{ a.x + size.x, a.y + size.y };
        const ImTextureID id = widgets::ToImTextureID(atlas.textureId);
        // Frame Blending は 2 コマを不透明度で重ねた近似で見せる (シェーダーは線形補間)。
        const FrameUv current = FrameUvRect(sample.frame, range.columns, range.rows);
        const int currentAlpha = static_cast<int>(255.0f * (1.0f - sample.blend) + 0.5f);
        drawList->AddImage(id, a, b, current.min, current.max, IM_COL32(255, 255, 255, currentAlpha));
        if (sample.blend > 0.0f) {
            const FrameUv next = FrameUvRect(sample.nextFrame, range.columns, range.rows);
            const int nextAlpha = static_cast<int>(255.0f * sample.blend + 0.5f);
            drawList->AddImage(id, a, b, next.min, next.max, IM_COL32(255, 255, 255, nextAlpha));
        }
    } else {
        char label[16];
        std::snprintf(label, sizeof(label), "#%d", sample.frame);
        const ImVec2 textSize = ImGui::CalcTextSize(label);
        drawList->AddText({ origin.x + (side - textSize.x) * 0.5f, origin.y + (side - textSize.y) * 0.5f },
                          IM_COL32_WHITE, label);
    }
    drawList->AddRect(origin, end, ImGui::GetColorU32(ImGuiCol_Border));
}

void DrawPreviewControls(PreviewState& preview, const asset::FlipbookFrameSample& live)
{
    ImGui::BeginGroup();
    if (ImGui::SmallButton(preview.playing ? LOC("Pause") : LOC("Play"))) {
        preview.playing = !preview.playing;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Restart"))) {
        preview.time = 0.0f;
    }

    const float width    = ImGui::GetFontSize() * 9.0f;
    const float lifetime = (std::max)(preview.lifetime, 0.05f);
    const float cycleStart = std::floor(preview.time / lifetime) * lifetime;
    float age = preview.time - cycleStart;
    ImGui::SetNextItemWidth(width);
    if (ImGui::SliderFloat("##scrub", &age, 0.0f, lifetime, LOCT("Age %.2fs"))) {
        preview.playing = false;
        preview.time    = cycleStart + age;
    }
    ImGui::SetNextItemWidth(width);
    property::DragFloat("Lifetime##preview", &preview.lifetime, 0.01f, 0.05f, 30.0f, "%.2fs");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Preview-only lifetime. The actual lifetime is decided by the ParticleEmitter's Lifetime.\n"
                               "In Lifetime mode, the playback range plays through once over this length."));
    property::Checkbox("Lock Seed", &preview.lockSeed);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("When off, each loop redraws the random numbers as a different particle.\n"
                               "Leave it off to check how Random Row / Random Start / Random vary."));
    if (preview.lockSeed) {
        ImGui::SetNextItemWidth(width);
        property::SliderFloat("Seed##preview", &preview.seed, 0.0f, 1.0f, "%.2f");
    }
    if (live.blend > 0.0f) {
        ImGui::Text(LOCT("Frame %d > %d  (%.0f%%)"), live.frame, live.nextFrame, live.blend * 100.0f);
    } else {
        ImGui::Text(LOCT("Frame %d"), live.frame);
    }
    ImGui::EndGroup();
}

/// @name 検査

/// @brief 設定の問題を警告として並べる。
/// @param[in,out] flipbook 直すボタンが書き換える Flipbook の設定。
/// @param[in] material 参照しているマテリアル。
/// @param[in] atlas アトラスの寸法。
/// @return 直すボタンで設定を変えたら true。
/// @note エラーにならないまま «なんとなく変な絵» になる設定を並べる。直せるものはボタンを出す。
bool DrawFlipbookIssues(ParticleFlipbookSettings& flipbook, const asset::MaterialAssetAuthoring& material,
                        const AtlasPreview& atlas)
{
    bool changed = false;
    const int frameCount = flipbook.FrameCount();
    const int columns    = (std::max)(flipbook.spriteColumns, 1);
    const int rows       = (std::max)(flipbook.spriteRows, 1);
    char text[256];

    ImGui::PushID("issues");
    if (flipbook.spriteStartFrame >= frameCount) {
        std::snprintf(text, sizeof(text),
                      LOCT("Start Frame %d exceeds the frame count %d (plays rounded to the last frame)"),
                      flipbook.spriteStartFrame, frameCount);
        if (WarningRow(text, "Reset Start##start")) {
            flipbook.spriteStartFrame = 0;
            changed = true;
        }
    }
    if (flipbook.spriteEndFrame >= frameCount) {
        std::snprintf(text, sizeof(text),
                      LOCT("End Frame %d exceeds the frame count %d (plays rounded to the last frame)"),
                      flipbook.spriteEndFrame, frameCount);
        if (WarningRow(text, "Play To Last##end")) {
            flipbook.spriteEndFrame = 0;
            changed = true;
        }
    }
    if (flipbook.spriteEndFrame > 0 && flipbook.spriteEndFrame < flipbook.spriteStartFrame
        && flipbook.spriteStartFrame < frameCount) {
        if (WarningRow(LOCT("End Frame is before Start Frame (stops at the single Start frame)"), "Swap##range")) {
            std::swap(flipbook.spriteStartFrame, flipbook.spriteEndFrame);
            flipbook.spriteEndFrame = (std::max)(flipbook.spriteEndFrame, 1);
            changed = true;
        }
    }
    if (flipbook.spriteRandomRow && rows <= 1) {
        if (WarningRow(LOCT("Random Row has no effect with only 1 row"), "Turn Off##randomRow")) {
            flipbook.spriteRandomRow = false;
            changed = true;
        }
    }
    if (IsTimedMode(flipbook.flipbookMode) && flipbook.flipbookFramesPerSecond <= 0.0f) {
        if (WarningRow(LOCT("FPS is 0, so it stops at the first frame"), "Set 24 fps##fps")) {
            flipbook.flipbookFramesPerSecond = 24.0f;
            changed = true;
        }
    }
    if (flipbook.flipbookFrameBlending && flipbook.flipbookMode == ParticleFlipbookMode::RandomFrame) {
        if (WarningRow(LOCT("Frames are fixed in Random, so Frame Blending has no effect (only the CPU fallback remains)"),
                       "Turn Off##blend")) {
            flipbook.flipbookFrameBlending = false;
            changed = true;
        }
    }
    if (frameCount <= 1
        && (flipbook.flipbookFrameBlending || flipbook.spriteRandomStartFrame || flipbook.motionVectorFlipbook)) {
        WarningRow(LOCT("This is a single picture (1 x 1), so flipbook playback settings have no effect"));
    }
    if (atlas.width > 0 && atlas.height > 0
        && (atlas.width % columns != 0 || atlas.height % rows != 0)) {
        std::snprintf(text, sizeof(text),
                      LOCT("Atlas %d x %d px is not divisible by %d x %d. Neighboring frames bleed into frame edges"),
                      atlas.width, atlas.height, columns, rows);
        WarningRow(text);
    }
    if (flipbook.motionVectorFlipbook && TextureSlot(material, "tex5").empty()) {
        WarningRow(LOCT("The Motion Vector atlas (tex5) is not set, so Motion Vector Blending has no effect"));
    }
    ImGui::PopID();
    return changed;
}

/// @name 連番画像からアトラスを焼く

/// @brief 連番の名前を接頭辞と番号に分ける。
/// @param[in] stem 拡張子を除いたファイル名。
/// @param[out] prefix 番号より前の接頭辞。
/// @param[out] digits 末尾の番号の桁。
/// @return 末尾が番号なら true。
/// @note "Explosion_012" -> prefix "Explosion_"。末尾に数字が無ければ連番ではない。
bool SplitSequenceStem(const std::string& stem, std::string& prefix, std::string& digits)
{
    std::size_t cut = stem.size();
    while (cut > 0 && std::isdigit(static_cast<unsigned char>(stem[cut - 1]))) {
        --cut;
    }
    if (cut == stem.size()) {
        return false;
    }
    prefix = stem.substr(0, cut);
    digits = stem.substr(cut);
    return true;
}

/// @brief 連番画像を番号順に集める。
/// @param[in] firstFrameDiskPath 1 枚目の画像の実パス。
/// @param[out] error 失敗の理由。
/// @return 集めた画像の実パス。連番でなければ空。
/// @note 1 枚目と同じフォルダー・同じ接頭辞・同じ拡張子の画像を番号順に集める。
/// @note 番号で並べる: 名前順だと 0 詰めしていない連番 ("fx_9" と "fx_10") が逆転する。
std::vector<std::string> CollectSequenceFrames(const std::string& firstFrameDiskPath, std::string& error)
{
    namespace fs = std::filesystem;
    std::vector<std::string> frames;
    const fs::path first = util::path_util::FromUtf8(firstFrameDiskPath);
    std::string prefix;
    std::string digits;
    if (!SplitSequenceStem(util::path_util::ToUtf8(first.stem()), prefix, digits)) {
        error = LOCT("The file name does not end in a number (e.g. Explosion_000.png)");
        return frames;
    }
    const std::string extension = util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(first.extension()));

    std::vector<std::pair<long long, std::string>> numbered;
    std::error_code ec;
    for (fs::directory_iterator it(first.parent_path(), ec), last; !ec && it != last; it.increment(ec)) {
        std::error_code typeError;
        if (!it->is_regular_file(typeError)) {
            continue;
        }
        const fs::path& path = it->path();
        if (util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(path.extension())) != extension) {
            continue;
        }
        std::string candidatePrefix;
        std::string candidateDigits;
        if (!SplitSequenceStem(util::path_util::ToUtf8(path.stem()), candidatePrefix, candidateDigits)) {
            continue;
        }
        // 桁が多すぎる番号は日付などで、連番ではない。
        if (candidatePrefix != prefix || candidateDigits.size() > 9) {
            continue;
        }
        long long number = 0;
        for (const char c : candidateDigits) {
            number = number * 10 + (c - '0');
        }
        numbered.emplace_back(number, util::path_util::ToUtf8(path));
    }
    if (ec) {
        error = LOCT("Could not read the folder: ") + ec.message();
        return frames;
    }
    std::sort(numbered.begin(), numbered.end());
    frames.reserve(numbered.size());
    for (auto& [number, path] : numbered) {
        frames.push_back(std::move(path));
    }
    if (frames.size() < 2) {
        error = LOCT("Only one numbered frame was found");
    }
    return frames;
}

std::string SequenceAtlasOutputPath(const std::string& firstFrameDiskPath)
{
    if (firstFrameDiskPath.empty()) {
        return {};
    }
    const std::filesystem::path first = util::path_util::FromUtf8(firstFrameDiskPath);
    std::string prefix;
    std::string digits;
    if (!SplitSequenceStem(util::path_util::ToUtf8(first.stem()), prefix, digits)) {
        return {};
    }
    while (!prefix.empty() && (prefix.back() == '_' || prefix.back() == '-' || prefix.back() == ' ' || prefix.back() == '.')) {
        prefix.pop_back();
    }
    if (prefix.empty()) {
        prefix = "Sequence";
    }
    return util::path_util::ToUtf8(first.parent_path() / util::path_util::FromUtf8(prefix + "_Atlas.png"));
}

bool DrawSequenceBaker(FlipbookInspectorState& st, asset::MaterialAssetAuthoring& material, const std::string& projectRoot)
{
    bool changed = false;
    SequenceBakeState& state = st.sequenceBake;
    ParticleFlipbookSettings& flipbook = material.particle.flipbook;

    property::AssetPathField("First Frame", state.firstFrame, widgets::kTextureAssetFilter, projectRoot);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Specify the first image of the sequence (e.g. Explosion_000.png).\n"
                               "Collects images with the same prefix and extension in the same folder in numeric order."));
    if (state.scannedFor != state.firstFrame) {
        state.scannedFor = state.firstFrame;
        state.frames.clear();
        state.scanError.clear();
        if (!state.firstFrame.empty())
            state.frames = CollectSequenceFrames(ResolveTextureDiskPath(projectRoot, state.firstFrame),
                                                 state.scanError);
    }
    if (!state.scanError.empty()) {
        ImGui::TextColored(kWarningColor, "%s", state.scanError.c_str());
    } else if (!state.frames.empty()) {
        ImGui::Text(LOCT("%d frames:  %s  ...  %s"), static_cast<int>(state.frames.size()),
                    FileNameOf(state.frames.front()).c_str(), FileNameOf(state.frames.back()).c_str());
    }

    property::DragInt("Columns##bake", &state.columns, 0.1f, 0, 64, state.columns == 0 ? "Auto" : "%d");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("0 (Auto) picks a layout close to a square. The number of rows is decided from the frame count."));
    }
    property::Checkbox("Overwrite##bake", &state.overwrite);

    const std::string outputPath = state.frames.empty() ? std::string{} : SequenceAtlasOutputPath(state.frames.front());
    if (!outputPath.empty()) {
        ImGui::TextDisabled(LOCT("Output: %s"), FileNameOf(outputPath).c_str());
    }

    ImGui::BeginDisabled(state.frames.size() < 2 || outputPath.empty());
    if (ImGui::Button(LOC("Bake & Assign##sequence"), { -1.0f, 0.0f })) {
        asset::FlipbookAtlasBakeSettings settings;
        settings.framePaths = state.frames;
        settings.outputPath = outputPath;
        settings.columns    = state.columns;
        settings.overwrite  = state.overwrite;
        const asset::FlipbookAtlasBakeResult result = asset::BakeFlipbookAtlas(settings);
        state.status        = result.message;
        state.statusIsError = !result.success;
        if (result.success) {
            material.textures["albedo"] = NormalizeAssetPath(result.outputPath);
            flipbook.spriteColumns    = result.columns;
            flipbook.spriteRows       = result.rows;
            flipbook.spriteStartFrame = 0;
            flipbook.spriteEndFrame   = 0;
            flipbook.spriteRandomRow  = false;
            InvalidateAtlasPreview(st.atlasPreview);
            changed = true;
        }
    }
    ImGui::EndDisabled();
    DrawStatus(state.status, state.statusIsError);
    return changed;
}

/// @name 手続き生成

bool DrawProceduralGenerator(FlipbookInspectorState& st, asset::MaterialAssetAuthoring& material, const std::string& projectRoot)
{
    bool changed = false;
    ProceduralState& procedural = st.procedural;
    auto& particle = material.particle;
    ParticleFlipbookSettings& flipbook = particle.flipbook;

    static constexpr const char* kPresetNames[] = { "Smoke", "Fire", "Explosion", "Distortion" };
    property::Combo("Preset", &procedural.preset, kPresetNames, IM_ARRAYSIZE(kPresetNames));
    property::DragInt("Frame Size", &procedural.frameSize, 8.0f, 32, 512);
    property::DragInt("Frames", &procedural.columns, 1.0f, 2, 32);
    property::DragInt("Variants", &procedural.rows, 1.0f, 1, 16);
    property::DragInt("Seed", &procedural.seed, 1.0f, 0, 1000000);
    property::DragFloat("Noise Scale", &procedural.noiseScale, 0.05f, 0.25f, 32.0f);
    property::DragFloat("Warp Strength", &procedural.warpStrength, 0.01f, 0.0f, 3.0f);
    const bool distortionPreset =
        procedural.preset == static_cast<int>(asset::ProceduralFlipbookPreset::Distortion);
    ImGui::BeginDisabled(distortionPreset);
    property::Checkbox("Generate Motion Vectors", &procedural.generateMotionVectors);
    ImGui::EndDisabled();
    if (distortionPreset) {
        widgets::NoteText(LOCT("Distortion's RG is itself the displacement, so no Motion Vector is generated."));
    }
    widgets::NoteText(LOCT("Assigns the generated PNG to this .mat's albedo and\n"
                             "bakes the blend and flipbook settings matching the preset."));

    if (ImGui::Button(LOC("Generate & Assign"), { -1.0f, 0.0f })) {
        asset::ProceduralFlipbookSettings settings;
        settings.preset       = static_cast<asset::ProceduralFlipbookPreset>(procedural.preset);
        settings.frameSize    = procedural.frameSize;
        settings.columns      = procedural.columns;
        settings.rows         = procedural.rows;
        settings.seed         = static_cast<std::uint32_t>((std::max)(procedural.seed, 0));
        settings.noiseScale   = procedural.noiseScale;
        settings.warpStrength = procedural.warpStrength;
        const auto result = asset::GenerateProceduralFlipbook(
            ProceduralVFXOutputDirectory(projectRoot), settings);
        procedural.status        = result.message;
        procedural.statusIsError = !result.success;
        if (result.success) {
            material.textures["albedo"]     = NormalizeAssetPath(result.albedoPath);
            flipbook.spriteColumns          = settings.columns;
            flipbook.spriteRows             = settings.rows;
            flipbook.spriteStartFrame       = 0;
            flipbook.spriteEndFrame         = settings.columns * settings.rows - 1;
            flipbook.flipbookFrameBlending  = true;
            flipbook.spriteRandomStartFrame = false;
            flipbook.spriteRandomRow        = settings.rows > 1;
            flipbook.motionVectorFlipbook   = false;
            material.textures["tex5"].clear();

            if (distortionPreset) {
                flipbook.flipbookMode            = ParticleFlipbookMode::FramesPerSecond;
                flipbook.flipbookFramesPerSecond = 24.0f;
                material.blendMode = renderer::BlendMode::ALPHA_BLEND;
                particle.distortion = true;
            } else {
                flipbook.flipbookMode = ParticleFlipbookMode::Lifetime;
                particle.distortion   = false;
                if (settings.preset == asset::ProceduralFlipbookPreset::Fire) {
                    material.blendMode = renderer::BlendMode::ADDITIVE;
                } else if (settings.preset == asset::ProceduralFlipbookPreset::Explosion) {
                    material.blendMode = renderer::BlendMode::PREMULTIPLIED;
                } else {
                    material.blendMode = renderer::BlendMode::ALPHA_BLEND;
                }

                if (procedural.generateMotionVectors) {
                    asset::FlipbookMotionVectorSettings mvSettings;
                    mvSettings.columns      = settings.columns;
                    mvSettings.rows         = settings.rows;
                    mvSettings.loop         = false;
                    mvSettings.rowSequences = settings.rows > 1;
                    const auto mvResult = asset::GenerateFlipbookMotionVectors(result.albedoPath, mvSettings);
                    if (mvResult.success) {
                        flipbook.motionVectorFlipbook = true;
                        material.textures["tex5"] = NormalizeAssetPath(mvResult.outputPath);
                        flipbook.motionVectorStrength = mvResult.recommendedStrength;
                        procedural.status += "\n" + mvResult.message;
                    } else {
                        procedural.status += LOCT("\nMV generation failed: ") + mvResult.message;
                        procedural.statusIsError = true;
                    }
                }
            }
            InvalidateAtlasPreview(st.atlasPreview);
            changed = true;
        }
    }
    DrawStatus(procedural.status, procedural.statusIsError);
    return changed;
}

/// @name Motion Vector

bool DrawMotionVectorSection(FlipbookInspectorState& st, asset::MaterialAssetAuthoring& material, const std::string& projectRoot)
{
    bool changed = false;
    ParticleFlipbookSettings& flipbook = material.particle.flipbook;

    changed |= property::Checkbox("Motion Vector Blending", &flipbook.motionVectorFlipbook);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Blends between frames by warping with the velocity field. Flows smoothly even with few frames.\n"
                               "When enabled, GPU simulation cannot be used (falls back to CPU)."));
    if (!flipbook.motionVectorFlipbook) {
        return changed;
    }

    // アトラスは [textures] tex5。ParticlePass が同じスロットから読む。
    changed |= property::AssetPathField("Motion Vector Atlas (tex5)", material.textures["tex5"],
                                       widgets::kTextureAssetFilter, projectRoot);
    changed |= property::DragFloat("Motion Strength", &flipbook.motionVectorStrength, 0.0002f, 0.0f, 1.0f, "%.4f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Maximum displacement of the MV atlas (Atlas UV). Set automatically at generation.\n"
                               "Anything other than the generated value makes frame interpolation overshoot or fall short."));

    // MV アトラスは外部ツールでしか作れず «機能はあるのに使えない» 状態だったため、
    // 現在の albedo から生成してそのまま割り当てられるようにする。
    const std::string atlasPath = ResolveTextureDiskPath(projectRoot, TextureSlot(material, "albedo"));
    ImGui::BeginDisabled(atlasPath.empty());
    if (ImGui::Button(LOC("Generate From Texture"), { -1.0f, 0.0f })) {
        asset::FlipbookMotionVectorSettings mvSettings;
        mvSettings.columns = flipbook.spriteColumns;
        mvSettings.rows    = flipbook.spriteRows;
        mvSettings.loop    = flipbook.flipbookMode == ParticleFlipbookMode::FramesPerSecond
            || flipbook.spriteRandomStartFrame;
        mvSettings.rowSequences = flipbook.spriteRandomRow;
        const auto result = asset::GenerateFlipbookMotionVectors(atlasPath, mvSettings);
        st.motionVectorStatus        = result.message;
        st.motionVectorStatusIsError = !result.success;
        if (result.success) {
            material.textures["tex5"] = NormalizeAssetPath(result.outputPath);
            flipbook.motionVectorStrength = result.recommendedStrength;
            // Frame Blending が無いと spriteBlend が 0 のままで、MV が一切効かない。
            flipbook.flipbookFrameBlending = true;
            changed = true;
        }
    }
    ImGui::EndDisabled();
    if (atlasPath.empty()) {
        widgets::NoteText(LOCT("Can be generated once albedo is set."));
    }
    DrawStatus(st.motionVectorStatus, st.motionVectorStatusIsError);
    return changed;
}

} // namespace

std::vector<std::string> CollectFlipbookSequenceFrames(const std::string& firstFramePath, std::string& error)
{
    return CollectSequenceFrames(firstFramePath, error);
}

void InvalidateFlipbookAtlasPreview(FlipbookInspectorState& st)
{
    InvalidateAtlasPreview(st.atlasPreview);
}

bool DrawFlipbookInspector(FlipbookInspectorState& st, asset::MaterialAssetAuthoring& material, const std::string& projectRoot,
                           renderer::ResourceManager* resources,
                           renderer::IImGuiRenderer* imguiRenderer)
{
    ParticleFlipbookSettings& flipbook = material.particle.flipbook;
    bool changed = false;

    ImGui::PushID("flipbook");
    ImGui::SeparatorText(LOC("Texture Sheet Animation"));

    const std::string& albedo = TextureSlot(material, "albedo");
    const AtlasPreview& atlas = ResolveAtlasPreview(st.atlasPreview, st.atlasPreviewOwner, albedo, resources, imguiRenderer);
    const std::string albedoDiskPath = ResolveTextureDiskPath(projectRoot, albedo);

    // 概要とプレビュー
    DrawSummary(flipbook, asset::ResolveFlipbookRange(flipbook), atlas);

    if (st.preview.playing) {
        st.preview.time += ImGui::GetIO().DeltaTime;
    }
    // 長時間開いたままでも float の精度が落ちないよう巻き戻す。
    if (st.preview.time > 3600.0f) {
        st.preview.time = 0.0f;
    }
    const asset::FlipbookFrameSample live = SamplePreview(flipbook, st.preview);

    if (atlas.textureId != nullptr || flipbook.FrameCount() > 1) {
        changed |= DrawAtlasGrid(flipbook, atlas, live);
        DrawFramePreview(atlas, asset::ResolveFlipbookRange(flipbook), live, ImGui::GetFontSize() * 7.0f);
        ImGui::SameLine();
        DrawPreviewControls(st.preview, live);
    } else {
        widgets::NoteText(LOCT("Set an atlas in albedo to check the frame layout and animation here."));
    }

    // グリッド
    int grid[2] = { flipbook.spriteColumns, flipbook.spriteRows };
    if (property::DragInt2("Columns / Rows", grid, 0.1f, 1, 64)) {
        flipbook.spriteColumns = std::clamp(grid[0], 1, 64);
        flipbook.spriteRows    = std::clamp(grid[1], 1, 64);
        changed = true;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(albedoDiskPath.empty());
    if (ImGui::SmallButton(LOC("Detect"))) {
        const asset::TextureAnalysis analysis = asset::AnalyzeTexture(albedoDiskPath);
        st.gridDetect            = {};
        st.gridDetect.candidates = analysis.flipbookCandidates;
        if (!analysis.success) {
            st.gridDetect.status        = analysis.message;
            st.gridDetect.statusIsError = true;
        } else if (st.gridDetect.candidates.empty()) {
            st.gridDetect.status = LOCT("No frame layout was found (treated as a single picture).");
        } else {
            ImGui::OpenPopup("##gridCandidates");
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(LOCT("Estimates the frame layout from tile-boundary discontinuities in albedo."));
    }
    if (ImGui::BeginPopup("##gridCandidates")) {
        ImGui::TextDisabled("%s", LOCT("Candidates (best first)"));
        for (const asset::FlipbookGridCandidate& candidate : st.gridDetect.candidates) {
            char label[96];
            std::snprintf(label, sizeof(label), "%d x %d    seam %.2f   uniformity %.2f",
                          candidate.columns, candidate.rows, candidate.seamScore, candidate.uniformity);
            if (ImGui::Selectable(label)) {
                flipbook.spriteColumns    = (std::max)(candidate.columns, 1);
                flipbook.spriteRows       = (std::max)(candidate.rows, 1);
                flipbook.spriteStartFrame = 0;
                flipbook.spriteEndFrame   = 0;
                changed = true;
            }
        }
        ImGui::EndPopup();
    }
    DrawStatus(st.gridDetect.status, st.gridDetect.statusIsError);

    // 再生範囲
    const asset::FlipbookFrameRange range = asset::ResolveFlipbookRange(flipbook);
    const int  frameCount = range.columns * range.rows;
    const bool rowDriven  = flipbook.spriteRandomRow && range.rows > 1;
    ImGui::BeginDisabled(rowDriven || frameCount <= 1);
    bool toLast = flipbook.spriteEndFrame <= 0;
    if (property::Checkbox("Play To Last Frame", &toLast)) {
        flipbook.spriteEndFrame = toLast ? 0 : (std::max)(range.last, 1);
        changed = true;
    }
    if (toLast) {
        changed |= property::DragInt("Start Frame", &flipbook.spriteStartFrame, 0.1f, 0, frameCount - 1);
    } else {
        int first = flipbook.spriteStartFrame;
        int last  = flipbook.spriteEndFrame;
        if (ImGui::DragIntRange2(LOC("Frames"), &first, &last, 0.1f, 0, frameCount - 1, LOCT("Start %d"), LOCT("End %d"))) {
            flipbook.spriteStartFrame = first;
            // End = 0 は «最後まで» の意味になるので、範囲を明示している間は 1 以上に保つ。
            flipbook.spriteEndFrame = (std::max)(last, 1);
            changed = true;
        }
    }
    ImGui::EndDisabled();
    if (rowDriven) {
        char note[128];
        std::snprintf(note, sizeof(note),
                      LOCT("Random Row: picks one row per particle and plays that row's %d frames."), range.columns);
        DisabledWrapped(note);
    } else if (frameCount > 1) {
        widgets::NoteText(LOCT("Click the atlas for Start, right-click / Shift+click for End."));
    }

    // 再生のしかた
    static constexpr const char* kModeItems[] = { "Lifetime", "FPS", "Random", "Ping Pong" };
    int mode = static_cast<int>(flipbook.flipbookMode);
    if (property::Combo("Mode", &mode, kModeItems, IM_ARRAYSIZE(kModeItems))) {
        flipbook.flipbookMode = static_cast<ParticleFlipbookMode>(mode);
        changed = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Lifetime : play the range once over the lifetime (smoke, explosions)\n"
                               "FPS      : loop at a constant speed (fire, lightning)\n"
                               "Random   : fix one frame per particle (debris, variations)\n"
                               "Ping Pong: play back and forth (flicker, pulse)"));
    if (IsTimedMode(flipbook.flipbookMode)) {
        changed |= property::DragFloat("FPS", &flipbook.flipbookFramesPerSecond, 0.1f, 0.0f, 240.0f, "%.1f");
    }

    changed |= property::Checkbox("Frame Blending", &flipbook.flipbookFrameBlending);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Linearly interpolates adjacent frames.\n"
                               "When enabled, GPU simulation cannot be used (falls back to CPU)."));
    changed |= property::Checkbox("Random Start Frame", &flipbook.spriteRandomStartFrame);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Offsets the playback phase per particle.\n"
                               "Prevents smoke that spawns at the same time from all playing the same frame and looking like a single slab."));
    ImGui::BeginDisabled(range.rows <= 1 && !flipbook.spriteRandomRow);
    changed |= property::Checkbox("Random Row", &flipbook.spriteRandomRow);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(LOCT("Treats each row of the atlas as a separate variation and picks one row per particle.\n"
                               "Lets you mix smoke and fireballs with different looks in one atlas.\n"
                               "When enabled, the row range takes priority over Start / End Frame (needs 2 or more rows)."));

    changed |= DrawFlipbookIssues(flipbook, material, atlas);

    // Motion Vector
    changed |= DrawMotionVectorSection(st, material, projectRoot);

    // アトラスを作る
    if (ImGui::TreeNode(LOC("Bake Atlas From Image Sequence"))) {
        changed |= DrawSequenceBaker(st, material, projectRoot);
        ImGui::TreePop();
    }
    if (ImGui::TreeNode(LOC("Procedural Flipbook Generator"))) {
        changed |= DrawProceduralGenerator(st, material, projectRoot);
        ImGui::TreePop();
    }

    ImGui::PopID();
    return changed;
}

} // namespace fbzz::editor
