/// @file    AssetBrowserPanel_ImportSettings.cpp
/// @brief   Asset Browser のモデル・テクスチャ Import Settings ウィンドウと、取り込み設定の読み書き。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include "AssetBrowserCommon.hpp"
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Import/Settings/ImportSettingsSchema.hpp>
#include <Editor/Import/Queue/AssetImportQueue.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <toml++/toml.hpp>
#include <sstream>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor {

namespace {

std::string GetPresetsDir(const std::string& rootPath)
{
    return util::path_util::ToUtf8(
        util::path_util::FromUtf8(rootPath) / ".import_presets");
}

std::vector<ImportPreset> LoadPresetsFromDir(const std::string& presetsDir)
{
    std::vector<ImportPreset> result;
    namespace fs = std::filesystem;
    const fs::path dir = util::path_util::FromUtf8(presetsDir);
    if (!util::file_io::Exists(dir)) {
        return result;
    }
    try {
        for (const auto& entry : fs::directory_iterator(dir)) {
            if (!entry.is_regular_file()) {
                continue;
            }
            const std::string ext = util::StringUtils::ToLower(
                util::path_util::ToUtf8(entry.path().extension()));
            if (ext != ".toml") {
                continue;
            }
            std::string text;
            if (!util::file_io::ReadText(util::path_util::ToUtf8(entry.path()), text)) {
                continue;
            }
            std::istringstream ss(text);
            const auto parsed = toml::parse(ss);
            if (!parsed) {
                continue;
            }
            ImportPreset p;
            p.name = entry.path().stem().string();
            const auto& tbl = parsed.table();
            if (auto v = tbl["options"]["source_dcc"].value<int64_t>()) {
                p.options.sourceDcc = static_cast<FbxSourceDcc>(*v);
            }
            if (auto v = tbl["options"]["up_axis"].value<int64_t>()) {
                p.options.upAxis = static_cast<FbxUpAxis>(*v);
            }
            if (auto v = tbl["options"]["normal_map_convention"].value<int64_t>()) {
                p.options.normalMapConvention = static_cast<NormalMapConvention>(*v);
            }
            if (auto v = tbl["options"]["unit_scale_multiplier"].value<float>()) {
                p.options.unitScaleMultiplier = *v;
            }
            if (auto v = tbl["options"]["generate_normals"].value<bool>()) {
                p.options.generateNormals = *v;
            }
            if (auto v = tbl["options"]["generate_tangents"].value<bool>()) {
                p.options.generateTangents = *v;
            }
            if (auto v = tbl["options"]["generate_tex_descriptors"].value<bool>()) {
                p.options.generateTexDescriptors = *v;
            }
            if (auto v = tbl["options"]["default_compression"].value<int64_t>()) {
                p.options.defaultCompression = static_cast<asset::TextureCompression>(*v);
            }
            result.push_back(std::move(p));
        }
    } catch (...) {}
    std::sort(result.begin(), result.end(),
              [](const ImportPreset& a, const ImportPreset& b) { return a.name < b.name; });
    return result;
}

bool SavePreset(const std::string& presetsDir, const std::string& name, const FbxImportOptions& opts)
{
    util::dir_util::EnsureDirectory(presetsDir);
    toml::table optTbl;
    optTbl.insert("source_dcc",                static_cast<int64_t>(opts.sourceDcc));
    optTbl.insert("up_axis",                   static_cast<int64_t>(opts.upAxis));
    optTbl.insert("normal_map_convention",    static_cast<int64_t>(opts.normalMapConvention));
    optTbl.insert("unit_scale_multiplier",    opts.unitScaleMultiplier);
    optTbl.insert("generate_normals",         opts.generateNormals);
    optTbl.insert("generate_tangents",        opts.generateTangents);
    optTbl.insert("generate_tex_descriptors", opts.generateTexDescriptors);
    optTbl.insert("default_compression",      static_cast<int64_t>(opts.defaultCompression));
    toml::table root;
    root.insert("options", std::move(optTbl));
    std::ostringstream ss;
    ss << root;
    const std::string path = util::path_util::ToUtf8(
        util::path_util::FromUtf8(presetsDir) / (name + ".toml"));
    return util::file_io::WriteText(path, ss.str());
}

/// @name テクスチャメタデータ (.tex descriptor)
/// @brief 旧 stem.asset [texture] セクション形式から TexDescSerializer (.meta TOML) に移行。

/// @brief .tex を読み込んで TextureImportSettings に展開する。なければ GuessTextureType でデフォルト生成。
bool LoadTexMeta(const std::string& texAbsPath, asset::TextureImportSettings& settings)
{
    asset::TextureAsset texAsset;
    asset::TexDescSerializer ser;
    if (ser.Load(asset::MetaSidecarPath(texAbsPath), texAsset)) {
        settings = texAsset.settings;
        return true;
    }
    // fallback: 旧 stem.asset [texture] セクション形式
    const std::filesystem::path p = util::path_util::FromUtf8(texAbsPath);
    const std::string oldPath = util::path_util::ToUtf8(
        p.parent_path() / (util::path_util::ToUtf8(p.stem()) + ".asset"));
    std::string text;
    if (util::file_io::ReadText(oldPath, text)) {
        std::istringstream iss(text);
        const auto parsed = toml::parse(iss);
        if (parsed && parsed.table()["texture"]) {
            const auto& tbl = parsed.table();
            settings = asset::DefaultSettingsForType(asset::GuessTextureType(
                util::path_util::GetFilename(texAbsPath)));
            if (auto v = tbl["texture"]["srgb"].value<bool>()) {
                settings.srgb      = *v;
            }
            if (auto v = tbl["texture"]["generate_mipmaps"].value<bool>()) {
                settings.mipmaps   = *v;
            }
            if (auto v = tbl["texture"]["flip_green_channel"].value<bool>()) {
                settings.flipGreen = *v;
            }
            return true;
        }
    }
    // .meta も .asset もない: ファイル名からデフォルトを生成
    settings = asset::DefaultSettingsForType(asset::GuessTextureType(
        util::path_util::GetFilename(texAbsPath)));
    return true;
}

bool SaveTexMeta(const std::string& texAbsPath, const asset::TextureImportSettings& settings)
{
    asset::TextureAsset texAsset;
    texAsset.sourcePath = util::path_util::GetFilename(texAbsPath);
    texAsset.settings   = settings;
    asset::TexDescSerializer ser;
    return ser.Save(texAsset, asset::MetaSidecarPath(texAbsPath));
}

} // namespace

void AssetBrowserPanel::DrawImportSettingsModal(EditorContext& ctx)
{
    AssetImportQueue::ConfirmList& modelConfirm = m_importQueue.ModelConfirmation();
    AssetImportQueue::ConfirmList& textureConfirm = m_importQueue.TextureConfirmation();
    // Inspector からの Reimport リクエスト（優先度高）
    const auto* importRequest = ctx.requests.Peek<request::OpenImportModal>();
    if (importRequest != nullptr
        && !importRequest->path.empty()
        && !m_importSettings.visible
        && !m_textureImportSettings.visible) {
        const std::string requestedPath = importRequest->path;
        // 拡張子の分類で開くウィンドウを決める。以前は「テクスチャでなければモデル」という二分岐だったため、.mat や .wav に Reimport をかけると Model Import Settings が開き、Source DCC などそのアセットに存在しない項目が並んでいた。分類外は単に無視する。
        const ImportCategory reqCategory = CategoryForExtension(util::StringUtils::ToLower(
            util::path_util::GetExtension(requestedPath)));
        if (IsTextureCategory(reqCategory)) {
            m_textureImportSettings.path        = requestedPath;
            m_textureImportSettings.open        = true;
            m_textureImportSettings.visible     = true;
            m_textureImportSettings.needsInit   = true;
            m_textureImportSettings.fromWatcher = false;
        } else if (reqCategory == ImportCategory::Model) {
            m_importSettings.path        = requestedPath;
            m_importSettings.options     = ctx.defaultImportOptions;
            m_importSettings.open        = true;
            m_importSettings.visible     = true;
            m_importSettings.needsInit   = true;
            m_importSettings.fromWatcher = false;
        } else {
            FBZZ_LOG_WARN("AssetBrowser: no import settings for [%s]",
                          requestedPath.c_str());
        }
        ctx.requests.Cancel<request::OpenImportModal>();
    }

    // ウォッチャー確認キューが溜まっていて、Model Import Settings が閉じているなら自動オープン
    if (!modelConfirm.paths.empty()
        && !m_importSettings.open
        && !m_importSettings.visible) {
        const std::string ext = util::StringUtils::ToLower(
            util::path_util::GetExtension(modelConfirm.paths.front()));
        m_importSettings.path        = modelConfirm.paths.front();
        m_importSettings.options     = ctx.defaultImportOptions;
        m_importSettings.open        = true;
        m_importSettings.visible     = true;
        m_importSettings.needsInit   = true;
        m_importSettings.fromWatcher = true;
    }

    // テクスチャ確認キューはモデルインポートと別ウィンドウでまとめて扱う。
    if (!textureConfirm.paths.empty()
        && !m_textureImportSettings.open
        && !m_textureImportSettings.visible) {
        m_textureImportSettings.path        = textureConfirm.paths.front();
        m_textureImportSettings.open        = true;
        m_textureImportSettings.visible     = true;
        m_textureImportSettings.needsInit   = true;
        m_textureImportSettings.fromWatcher = true;
    }

    if (m_textureImportSettings.visible) {
        DrawTextureImportWindow();
    }

    if (!m_importSettings.visible) {
        return;
    }
    DrawModelImportWindow(ctx);
}

void AssetBrowserPanel::DrawTextureImportWindow()
{
    AssetImportQueue::ConfirmList& textureConfirm = m_importQueue.TextureConfirmation();
    if (m_textureImportSettings.open) {
        ImGui::SetNextWindowFocus();
        m_textureImportSettings.open = false;
    }

    const bool isTextureMulti = m_textureImportSettings.fromWatcher
        && textureConfirm.paths.size() > 1;
    const float textureWindowW = isTextureMulti ? 520.0f : 420.0f;
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos({ center.x + 36.0f, center.y + 36.0f },
                            ImGuiCond_Appearing, { 0.5f, 0.5f });
    ImGui::SetNextWindowSize({ textureWindowW, 0.0f }, ImGuiCond_Appearing);

    bool textureWindowOpen = true;
    if (ImGui::Begin("Texture Import Settings", &textureWindowOpen,
                     ImGuiWindowFlags_AlwaysAutoResize)) {
        const bool initTexturePanel =
            ImGui::IsWindowAppearing() || m_textureImportSettings.needsInit;
        m_textureImportSettings.needsInit = false;
        if (initTexturePanel) {
            LoadTexMeta(m_textureImportSettings.path, m_textureImportSettings.settings);
            textureConfirm.includes.assign(
                textureConfirm.paths.size(), true);
        }

        if (isTextureMulti) {
            const int total = static_cast<int>(textureConfirm.paths.size());
            int checkedCount = 0;
            for (bool b : textureConfirm.includes) if (b) ++checkedCount;
            ImGui::TextColored({ 0.95f, 0.75f, 0.25f, 1.0f },
                               "%d texture(s) detected", total);
            ImGui::SameLine();
            ImGui::TextDisabled("(%d selected)", checkedCount);

            const float btnW = 38.0f;
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - btnW * 2.0f - ImGui::GetStyle().ItemSpacing.x);
            if (ImGui::SmallButton("All##tex_chk"))
                std::fill(textureConfirm.includes.begin(),
                          textureConfirm.includes.end(), true);
            ImGui::SameLine();
            if (ImGui::SmallButton("None##tex_chk"))
                std::fill(textureConfirm.includes.begin(),
                          textureConfirm.includes.end(), false);

            const float listH = std::min(
                static_cast<float>(total) * ImGui::GetTextLineHeightWithSpacing() + 8.0f,
                180.0f);
            ImGui::BeginChild("##texture_confirm_list", { 0.0f, listH }, true);
            for (int i = 0; i < total; ++i) {
                if (i >= static_cast<int>(textureConfirm.includes.size())) {
                    textureConfirm.includes.push_back(true);
                }
                bool inc = textureConfirm.includes[i];
                ImGui::PushID(i);
                if (ImGui::Checkbox("##tex_inc", &inc)) {
                    textureConfirm.includes[i] = inc;
                }
                ImGui::SameLine();
                ImGui::TextUnformatted(
                    util::path_util::GetFilename(textureConfirm.paths[i]).c_str());
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", textureConfirm.paths[i].c_str());
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::TextDisabled("Settings below apply to all checked textures.");
        } else {
            const std::string displayPath = m_textureImportSettings.fromWatcher
                ? textureConfirm.paths.front()
                : m_textureImportSettings.path;
            ImGui::TextUnformatted(util::path_util::GetFilename(displayPath).c_str());
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", displayPath.c_str());
            }
        }

        ImGui::Separator();
        auto& s = m_textureImportSettings.settings;

        // 拡張子で分類し、その分類で意味を持つ項目だけを描く。以前は全項目を無条件に並べていたため、.hdr に sRGB、Color テクスチャに Flip Green / Normalize Mipmaps といった無関係な項目が出ていた。
        // 複数選択時は先頭ファイルの分類を代表として使う。混在時はいちばん制約の緩い分類ではなく先頭に合わせ、Apply 時に個別 Sanitize する。
        const std::string categoryPath = m_textureImportSettings.fromWatcher
            && !textureConfirm.paths.empty()
            ? textureConfirm.paths.front()
            : m_textureImportSettings.path;
        const ImportCategory category = CategoryForExtension(
            util::StringUtils::ToLower(util::path_util::GetExtension(categoryPath)));
        if (initTexturePanel) {
            SanitizeTextureSettings(category, s);
        }
        const TextureFieldMask mask = TextureFieldsFor(category, s);

        ImGui::SeparatorText("Type");
        ImGui::SetNextItemWidth(160.0f);
        if (DrawTextureTypeCombo("Type##tex_batch", category, s.type)) {
            // 型が変わると適切な既定値一式も変わるため作り直す。
            s = asset::DefaultSettingsForType(s.type);
            SanitizeTextureSettings(category, s);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset Defaults##tex_batch")) {
            s = asset::DefaultSettingsForType(s.type);
            SanitizeTextureSettings(category, s);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", ImportCategoryLabel(category));

        if (mask.srgb || mask.mipmaps || mask.flipGreen || mask.normalizeMips) {
            ImGui::SeparatorText("Encoding");
            // 表示される項目だけを 2 列へ詰める。項目を条件で消すと、固定で書いた SameLine が空振りして次の項目が思わぬ位置に流れるため、描いた個数で列を決めて回避する。
            int drawnInRow = 0;
            const auto beginField = [&drawnInRow]() {
                if (drawnInRow % 2 == 1) {
                    ImGui::SameLine(140.0f);
                }
                ++drawnInRow;
            };

            if (mask.srgb) {
                beginField();
                ImGui::Checkbox("sRGB##tex_batch", &s.srgb);
            }
            if (mask.mipmaps) {
                beginField();
                ImGui::Checkbox("Mipmaps##tex_batch", &s.mipmaps);
            }
            if (mask.flipGreen) {
                beginField();
                ImGui::Checkbox("Flip Green Channel##tex_batch", &s.flipGreen);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                    ImGui::SetTooltip(
                        LOCT("Flips the Y component of the normal map.\n"
                             "Check this for the OpenGL format that Blender / Maya output by default."));
            }
            if (mask.normalizeMips) {
                beginField();
                ImGui::Checkbox("Normalize Mipmaps##tex_batch", &s.normalizeMipmaps);
            }
        }

        if (mask.compression) {
            ImGui::SeparatorText("Compression");
            ImGui::SetNextItemWidth(200.0f);
            DrawCompressionCombo("Format##tex_batch_comp", category, s.type, s.compression);
            static constexpr const char* kQualNames[] = { "Fast", "Normal", "High" };
            int qualIdx = static_cast<int>(s.compressionQuality);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(80.0f);
            if (ImGui::Combo("##tex_batch_compq", &qualIdx, kQualNames, 3)) {
                s.compressionQuality = static_cast<asset::CompQuality>(qualIdx);
            }
        }

        if (mask.maxSize || mask.sampling) {
            ImGui::SeparatorText("Sampling");
            if (mask.maxSize) {
                int maxSize = static_cast<int>(s.maxSize);
                ImGui::SetNextItemWidth(100.0f);
                if (ImGui::InputInt("Max Size##tex_batch", &maxSize)) {
                    s.maxSize = static_cast<uint32_t>(std::max(1, maxSize));
                }
            }
            if (mask.sampling) {
                static constexpr const char* kWrapNames[] = { "Repeat", "Clamp", "Mirror", "Border" };
                int wrapU = static_cast<int>(s.wrapU);
                int wrapV = static_cast<int>(s.wrapV);
                ImGui::SetNextItemWidth(100.0f);
                if (ImGui::Combo("Wrap U##tex_batch", &wrapU, kWrapNames, 4)) {
                    s.wrapU = static_cast<asset::TextureWrap>(wrapU);
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(100.0f);
                if (ImGui::Combo("Wrap V##tex_batch", &wrapV, kWrapNames, 4)) {
                    s.wrapV = static_cast<asset::TextureWrap>(wrapV);
                }
                int anisoLv = static_cast<int>(s.anisoLevel);
                if (ImGui::SliderInt("Aniso Level##tex_batch", &anisoLv, 1, 16)) {
                    s.anisoLevel = static_cast<uint32_t>(anisoLv);
                }
            }
        }

        if (mask.sprite) {
            // Sprite の矩形編集は Sprite Editor / Inspector の担当。 ここは「Sprite として取り込む」ことだけ確定させる。
            ImGui::SeparatorText("Sprite");
            ImGui::TextDisabled("Sprite rects can be edited in the Sprite Editor after import.");
        }

        ImGui::Separator();
        auto closeTextureWindow = [&]() {
            textureConfirm.paths.clear();
            textureConfirm.includes.clear();
            m_textureImportSettings.visible = false;
            m_textureImportSettings.open = false;
            m_textureImportSettings.fromWatcher = false;
            m_textureImportSettings.needsInit = false;
        };
        // 保存前に、その 1 枚の拡張子に照らして設定を正す。一括適用では .png と .hdr が同じチェックリストに混在しうる。画面上の値をそのまま全ファイルへ書くと、.hdr の .meta に sRGB=true のような「その拡張子ではありえない設定」が残る。
        auto saveSanitized = [](const std::string& path, asset::TextureImportSettings settings) {
            const ImportCategory perFile = CategoryForExtension(
                util::StringUtils::ToLower(util::path_util::GetExtension(path)));
            SanitizeTextureSettings(perFile, settings);
            if (SaveTexMeta(path, settings)) {
                return true;
            }
            FBZZ_LOG_ERROR("AssetBrowser: texture import settings could not be saved [%s]", path.c_str());
            Toast::Error("Texture import settings could not be saved: " + util::path_util::GetFilename(path));
            return false;
        };
        auto applyTextureSettings = [&]() {
            bool saved = true;
            if (m_textureImportSettings.fromWatcher) {
                for (int i = 0; i < static_cast<int>(textureConfirm.paths.size()); ++i) {
                    const bool inc = i < static_cast<int>(textureConfirm.includes.size())
                        && textureConfirm.includes[i];
                    if (inc) {
                        saved = saveSanitized(textureConfirm.paths[i], m_textureImportSettings.settings) && saved;
                    }
                }
            } else {
                saved = saveSanitized(m_textureImportSettings.path, m_textureImportSettings.settings);
            }
            if (saved) {
                closeTextureWindow();
            }
            RefreshDirectory();
        };

        int checkedCount = 1;
        if (m_textureImportSettings.fromWatcher) {
            checkedCount = 0;
            for (bool b : textureConfirm.includes) if (b) ++checkedCount;
        }
        char applyLabel[48];
        std::snprintf(applyLabel, sizeof(applyLabel), "Apply (%d)", checkedCount);
        if (checkedCount == 0) {
            ImGui::BeginDisabled();
        }
        if (ImGui::Button(applyLabel, { 100.0f, 0.0f })) {
            applyTextureSettings();
        }
        if (checkedCount == 0) {
            ImGui::EndDisabled();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", { 90.0f, 0.0f })) {
            closeTextureWindow();
        }
    }
    ImGui::End();

    if (!textureWindowOpen) {
        textureConfirm.paths.clear();
        textureConfirm.includes.clear();
        m_textureImportSettings.visible = false;
        m_textureImportSettings.open = false;
        m_textureImportSettings.fromWatcher = false;
    }
}

void AssetBrowserPanel::DrawModelImportWindow(EditorContext& ctx)
{
    AssetImportQueue::ConfirmList& modelConfirm = m_importQueue.ModelConfirmation();
    auto advanceConfirmQueue = [&]() {
        if (!modelConfirm.paths.empty()
            && modelConfirm.paths.front() == m_importSettings.path) {
            modelConfirm.paths.erase(modelConfirm.paths.begin());
        }

        if (!modelConfirm.paths.empty()) {
            const std::string ext = util::StringUtils::ToLower(
                util::path_util::GetExtension(modelConfirm.paths.front()));
            m_importSettings.path        = modelConfirm.paths.front();
            m_importSettings.options     = ctx.defaultImportOptions;
            m_importSettings.open        = true;
            m_importSettings.visible     = true;
            m_importSettings.needsInit   = true;
            m_importSettings.fromWatcher = true;
        } else {
            m_importSettings.open        = false;
            m_importSettings.visible     = false;
            m_importSettings.needsInit   = false;
            m_importSettings.fromWatcher = false;
        }
    };

    if (m_importSettings.open) {
        ImGui::SetNextWindowFocus();
        m_importSettings.open = false;
    }

    const bool isMulti = m_importSettings.fromWatcher
        && modelConfirm.paths.size() > 1;
    const float modalW = isMulti ? 480.0f : 380.0f;
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, { 0.5f, 0.5f });
    ImGui::SetNextWindowSize({ modalW, 0.0f }, ImGuiCond_Appearing);

    bool windowOpen = true;
    if (!ImGui::Begin("Model Import Settings", &windowOpen, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        if (!windowOpen) {
            advanceConfirmQueue();
        }
        return;
    }
    if (!windowOpen) {
        ImGui::End();
        advanceConfirmQueue();
        return;
    }

    const bool initPanel = ImGui::IsWindowAppearing() || m_importSettings.needsInit;
    m_importSettings.needsInit = false;

    // このウィンドウが扱えるのはモデルソースだけ。Inspector の Reimport は拡張子を問わずここへ流れてくるため、モデルでないアセットに対して Source DCC / Normal Map Convention / Contents といったまったく無関係な項目が並んでいた。開く前に弾いて誤操作の余地をなくす。
    if (CategoryForExtension(util::StringUtils::ToLower(
            util::path_util::GetExtension(m_importSettings.path))) != ImportCategory::Model) {
        ImGui::TextUnformatted(util::path_util::GetFilename(m_importSettings.path).c_str());
        ImGui::Separator();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                           LOCT("This asset has no model import settings."));
        ImGui::TextDisabled(LOCT("Model Import Settings are only for .fbx / .obj / .gltf / .glb."));
        ImGui::Spacing();
        if (ImGui::Button("Close", { 90.0f, 0.0f })) {
            advanceConfirmQueue();
        }
        ImGui::End();
        return;
    }

    // 初期化（ポップアップが開くたびに実行）
    const std::string presetsDir = GetPresetsDir(m_rootPath);
    if (initPanel) {
        m_importPresets      = LoadPresetsFromDir(presetsDir);
        m_importPresetSel    = -1;
        m_importPresetNameBuf[0] = '\0';
        m_scanResult  = {};
        if (!isMulti) {
            FbxImportOptions metaOptions = m_importSettings.options;
            if (FbxMetaSerializer::LoadOptions(m_importSettings.path, metaOptions)) {
                m_importSettings.options = metaOptions;
            }
        }
        if (!isMulti) {
            // Assimp パースはレンダースレッドをブロックすると D3D11 TDR が起きるため非同期で実行
            m_scanPending = true;
            const std::string scanPath = m_importSettings.path;
            m_scanFuture = fbzz::TaskSystem::Submit([scanPath]() {
                return FbxImportTool::Scan(scanPath);
            });
        } else {
            m_scanPending = false;
        }
        // 複数ファイル: チェック状態を初期化（全選択）
        modelConfirm.includes.assign(modelConfirm.paths.size(), true);
    }

    // スキャン完了チェック（ポーリング: 非ブロッキング）
    if (m_scanPending && m_scanFuture.valid() &&
        m_scanFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        m_scanResult  = m_scanFuture.get();
        m_scanPending = false;
        if (m_importSettings.options.selectedMeshNames.empty()) {
            m_importSettings.options.selectedMeshNames = m_scanResult.meshNames;
        }
        if (m_importSettings.options.selectedAnimNames.empty()) {
            m_importSettings.options.selectedAnimNames = m_scanResult.animNames;
        }
    }

    // ヘッダー
    if (isMulti) {
        // 複数ファイルリスト
        const int total = static_cast<int>(modelConfirm.paths.size());
        int checkedCount = 0;
        for (bool b : modelConfirm.includes) if (b) ++checkedCount;

        ImGui::TextColored({ 0.95f, 0.75f, 0.25f, 1.0f },
            "%d file(s) detected", total);
        ImGui::SameLine();
        ImGui::TextDisabled("(%d selected)", checkedCount);

        // All / None ボタンを右端に配置
        const float btnW = 38.0f;
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - btnW * 2.0f - ImGui::GetStyle().ItemSpacing.x);
        if (ImGui::SmallButton("All##chk")) {
            std::fill(modelConfirm.includes.begin(), modelConfirm.includes.end(), true);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("None##chk")) {
            std::fill(modelConfirm.includes.begin(), modelConfirm.includes.end(), false);
        }

        // スクロール可能なファイルリスト
        const float listH = std::min(static_cast<float>(total) * ImGui::GetTextLineHeightWithSpacing() + 8.0f, 160.0f);
        ImGui::BeginChild("##confirm_list", { 0.0f, listH }, true);
        for (int i = 0; i < total; ++i) {
            if (i >= static_cast<int>(modelConfirm.includes.size())) {
                modelConfirm.includes.push_back(true);
            }
            bool inc = modelConfirm.includes[i];
            ImGui::PushID(i);
            if (ImGui::Checkbox("##inc", &inc)) {
                modelConfirm.includes[i] = inc;
            }
            ImGui::SameLine();

            // 拡張子バッジ（色付き）
            const std::string rawExt = util::path_util::GetExtension(modelConfirm.paths[i]);
            std::string badge = rawExt.size() > 1 ? rawExt.substr(1) : rawExt;
            for (char& c : badge) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
            ImGui::TextDisabled("[%s]", badge.c_str());
            ImGui::SameLine();

            const std::string fname = util::path_util::GetFilename(modelConfirm.paths[i]);
            if (!inc) {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextFaint));
            }
            ImGui::TextUnformatted(fname.c_str());
            if (!inc) {
                ImGui::PopStyleColor();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", modelConfirm.paths[i].c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndChild();

        ImGui::Spacing();
        ImGui::TextDisabled("Settings below apply to all checked files.");
    } else {
        // 単一ファイルヘッダー
        ImGui::TextUnformatted(util::path_util::GetFilename(m_importSettings.path).c_str());
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", m_importSettings.path.c_str());
        }
    }

    ImGui::Separator();
    ImGui::Spacing();

    // プリセット
    if (!m_importPresets.empty()) {
        ImGui::TextDisabled("Preset");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160.0f);
        const char* previewName = (m_importPresetSel >= 0 && m_importPresetSel < (int)m_importPresets.size())
            ? m_importPresets[m_importPresetSel].name.c_str() : "(select)";
        if (ImGui::BeginCombo("##preset", previewName)) {
            for (int i = 0; i < (int)m_importPresets.size(); ++i) {
                const bool sel = (m_importPresetSel == i);
                if (ImGui::Selectable(m_importPresets[i].name.c_str(), sel)) {
                    m_importPresetSel = i;
                }
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        const bool canLoad = (m_importPresetSel >= 0 && m_importPresetSel < (int)m_importPresets.size());
        if (!canLoad) {
            ImGui::BeginDisabled();
        }
            if (ImGui::SmallButton("Load")) {
                m_importSettings.options = m_importPresets[m_importPresetSel].options;
            }
        if (!canLoad) {
            ImGui::EndDisabled();
        }
        ImGui::SameLine();
        if (canLoad && ImGui::SmallButton("Delete")) {
            const std::string delPath = util::path_util::ToUtf8(
                util::path_util::FromUtf8(presetsDir)
                / (m_importPresets[m_importPresetSel].name + ".toml"));
            util::dir_util::RemoveAll(util::path_util::FromUtf8(delPath));
            m_importPresets = LoadPresetsFromDir(presetsDir);
            m_importPresetSel = -1;
        }
        ImGui::Spacing();
    }

    // テクスチャ生成オプション
    ImGui::SeparatorText("Source");
    {
        static constexpr const char* kSourceDccNames[] = {
            "Auto Detect", "Maya / FBX SDK", "Blender"
        };
        int sourceDccIdx = static_cast<int>(m_importSettings.options.sourceDcc);
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::Combo("Source DCC", &sourceDccIdx, kSourceDccNames, 3)) {
            m_importSettings.options.sourceDcc = static_cast<FbxSourceDcc>(sourceDccIdx);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip(
                LOCT("Auto Detect: detects Blender from the FBX Creator metadata.\n"
                     "Maya: no Blender root correction.\n"
                     "Blender: forces the root +90°X / scale100 correction."));
        if (!isMulti) {
            if (m_scanPending) {
                ImGui::SameLine();
                ImGui::TextDisabled("Detecting...");
            } else if (m_scanResult.valid) {
                const FbxSourceDcc resolvedDcc =
                    m_importSettings.options.sourceDcc == FbxSourceDcc::Auto
                        ? m_scanResult.detectedSourceDcc
                        : m_importSettings.options.sourceDcc;
                ImGui::SameLine();
                ImGui::TextDisabled("Detected: %s", FBX_SOURCE_DCC_TABLE.ToDisplayCString(m_scanResult.detectedSourceDcc, "Auto"));
                ImGui::TextDisabled(
                    "Preview correction: %s",
                    resolvedDcc == FbxSourceDcc::Blender
                        ? "Blender axis/scale fix"
                        : "Maya / FBX SDK transform");
            }
        }
    }

    {
        static constexpr const char* kAxisNames[] = { "Auto", "Y Up", "Z Up" };
        int axisIdx = static_cast<int>(m_importSettings.options.upAxis);
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::Combo("Source Up Axis", &axisIdx, kAxisNames, 3)) {
            m_importSettings.options.upAxis = static_cast<FbxUpAxis>(axisIdx);
        }
    }
    ImGui::SetNextItemWidth(180.0f);
    ImGui::DragFloat("Unit Scale", &m_importSettings.options.unitScaleMultiplier,
                     0.01f, 0.001f, 100.0f, "%.3fx");
    ImGui::Checkbox("Generate Normals", &m_importSettings.options.generateNormals);
    ImGui::SameLine();
    ImGui::Checkbox("Generate Tangents", &m_importSettings.options.generateTangents);

    ImGui::SeparatorText("Texture Generation");
    ImGui::Checkbox("Auto-generate .meta sidecars",
                    &m_importSettings.options.generateTexDescriptors);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip(
            LOCT("Automatically generates a \"<image>.meta\" sidecar for each texture on import.\n"
                 "Settings such as sRGB / compression / Mipmap can be edited from the .meta in the Editor."));

    {
        static constexpr const char* kConvNames[] = {
            "DirectX (keep G)",
            "OpenGL (flip G)",
        };
        int convIdx = static_cast<int>(m_importSettings.options.normalMapConvention);
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::Combo("Normal Map Convention", &convIdx, kConvNames, 2))
            m_importSettings.options.normalMapConvention =
                static_cast<NormalMapConvention>(convIdx);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip(
                LOCT("DirectX: keep G as is (UE / Unity default)\n"
                     "OpenGL:  flip G (Blender / Maya default)"));
    }

    {
        static constexpr const char* kCompNames[] = {
            "Auto", "BC1", "BC3", "BC4", "BC5", "BC6H", "BC7", "None"
        };
        int compIdx = static_cast<int>(m_importSettings.options.defaultCompression);
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::Combo("Default Compression", &compIdx, kCompNames, 8))
            m_importSettings.options.defaultCompression =
                static_cast<asset::TextureCompression>(compIdx);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip(
                LOCT("Default compression format of the generated .meta.\n"
                     "Auto = chosen automatically from the texture type."));
    }

    // 選択的インポート（単一ファイルのみ）
    if (!isMulti) {
        if (m_scanPending) {
            ImGui::Spacing();
            ImGui::SeparatorText("Contents");
            ImGui::TextDisabled("Scanning...");
        } else if (m_scanResult.valid &&
                   (!m_scanResult.meshNames.empty() || !m_scanResult.animNames.empty())) {
            ImGui::Spacing();
            ImGui::SeparatorText("Contents");

            auto drawSelectList = [](const char* label,
                                     const std::vector<std::string>& all,
                                     std::vector<std::string>& selected)
            {
                if (all.empty()) {
                    return;
                }
                ImGui::TextDisabled("%s", label);
                ImGui::SameLine();
                if (ImGui::SmallButton("All##sel_all")) {
                    selected = all;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("None##sel_none")) {
                    selected.clear();
                }
                ImGui::Spacing();
                for (const auto& name : all) {
                    bool checked = false;
                    for (const auto& s : selected) {
                        if (s == name) {
                            checked = true;
                            break;
                        }
                    }
                    // FBX のメッシュ名・クリップ名は重複しうる。
                    ImGui::PushID(&name);
                    const bool toggled = ImGui::Checkbox(name.c_str(), &checked);
                    ImGui::PopID();
                    if (toggled) {
                        if (checked) {
                            selected.push_back(name);
                        } else {
                            selected.erase(
                                std::remove(selected.begin(), selected.end(), name),
                                selected.end());
                        }
                    }
                }
            };
            drawSelectList("Meshes", m_scanResult.meshNames,
                           m_importSettings.options.selectedMeshNames);
            if (!m_scanResult.animNames.empty()) {
                ImGui::Spacing();
                drawSelectList("Animations", m_scanResult.animNames,
                               m_importSettings.options.selectedAnimNames);
            }
        }
    } else {
        ImGui::Spacing();
        ImGui::TextDisabled("(Contents selection is available in single-file import)");
    }

    ImGui::Spacing();

    // プリセット保存
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputTextWithHint("##preset_name", "Preset name...", m_importPresetNameBuf, sizeof(m_importPresetNameBuf));
    ImGui::SameLine();
    const bool hasName = (m_importPresetNameBuf[0] != '\0');
    if (!hasName) {
        ImGui::BeginDisabled();
    }
    if (ImGui::SmallButton("Save Preset")) {
        if (SavePreset(presetsDir, m_importPresetNameBuf, m_importSettings.options)) {
            m_importPresets = LoadPresetsFromDir(presetsDir);
            m_importPresetNameBuf[0] = '\0';
        }
    }
    if (!hasName) {
        ImGui::EndDisabled();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // ボタン行
    if (isMulti) {
        // ─ 複数ファイルモード ─
        int checkedCount = 0;
        for (bool b : modelConfirm.includes) if (b) ++checkedCount;

        // "Import (N)" ボタン
        char importBtnLabel[40];
        std::snprintf(importBtnLabel, sizeof(importBtnLabel), "Import (%d)", checkedCount);
        if (checkedCount == 0) {
            ImGui::BeginDisabled();
        }
        if (ImGui::Button(importBtnLabel, { 120.0f, 0.0f })) {
            for (int i = 0; i < (int)modelConfirm.paths.size(); ++i) {
                const bool inc = (i < (int)modelConfirm.includes.size()) && modelConfirm.includes[i];
                if (inc) {
                    m_importQueue.Enqueue(modelConfirm.paths[i], m_importSettings.options);
                }
            }
            modelConfirm.paths.clear();
            m_importSettings.fromWatcher = false;
            m_importQueue.RequestStart();
            m_importSettings.visible = false;
        }
        if (checkedCount == 0) {
            ImGui::EndDisabled();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(LOCT("Import the checked files"));
        }

        ImGui::SameLine();
        if (ImGui::Button("Import All", { 95.0f, 0.0f })) {
            for (const auto& p : modelConfirm.paths) {
                m_importQueue.Enqueue(p, m_importSettings.options);
            }
            modelConfirm.paths.clear();
            m_importSettings.fromWatcher = false;
            m_importQueue.RequestStart();
            m_importSettings.visible = false;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Import all %zu"), modelConfirm.paths.size());
        }

        ImGui::SameLine();
        if (ImGui::Button("Cancel", { 75.0f, 0.0f })) {
            modelConfirm.paths.clear();
            m_importSettings.fromWatcher = false;
            m_importSettings.visible = false;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Skip all"));
        }
    } else {
        // ─ 単一ファイルモード ─
        auto enqueueCurrentFile = [&]() {
            m_importQueue.EnqueueOrUpdate(m_importSettings.path, m_importSettings.options);
        };
        if (ImGui::Button("Import", { 90.0f, 0.0f })) {
            enqueueCurrentFile();
            m_importQueue.RequestStart();
            advanceConfirmQueue();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Import and go to the next"));
        }

        ImGui::SameLine();
        if (ImGui::Button("Cancel", { 90.0f, 0.0f })) {
            advanceConfirmQueue();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Skip"));
        }
    }

    ImGui::End();
}

} // namespace fbzz::editor
