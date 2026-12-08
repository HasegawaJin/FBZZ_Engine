/// @file    FluidAssetSupport.cpp
/// @brief   .fluid アセットの編集に使う補助の実装。パスの解決・fields の適用・画像の確認・書き込みと Undo。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 旧 AI バス (FluidHandlers.cpp) の中にあった実装を移したもの。キー名は .fluid (TOML) と同じなので、fluid.get で読んだ形をそのまま fluid.set へ返せる。
#include "FluidAssetSupport.hpp"

#include "../Asset/ProjectFileResolve.hpp"

#include <Editor/Ai/Serialization/JsonReflector.hpp>
#include <Editor/Ai/Serialization/OpDataJson.hpp>
#include <Editor/Asset/Authoring/SpriteSlicer.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Fluid/Authoring/FluidDocument.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <utility>

namespace fbzz::editor {

namespace {

/// @brief JsonWriteReflector が扱わない 2 つ (オブジェクト配列の要素数と enum のラベル指定) を
/// @note ドット区切りのパスで 1 箇所だけ書く。
/// @note パスの数え方は JsonWriteReflector と同じ (入れ子は名前、配列要素は添字) にして、
/// @note 同じキーが両方で同じ場所を指すようにする。
class FluidPathReflector final : public scene::IReflector {
public:
    enum class Mode { ResizeList, EnumLabel };

    FluidPathReflector(Mode mode, std::string target) : m_mode(mode), m_target(std::move(target)) {}

    void SetCount(std::size_t count) { m_count = count; }
    void SetLabel(std::string label) { m_label = std::move(label); }

    /// @brief 目標のパスがレシピに実在したか。
    /// @note Applied と違い、ラベル違いでも true になる。
    [[nodiscard]] bool Found() const { return m_found; }
    [[nodiscard]] bool Applied() const { return m_applied; }
    [[nodiscard]] const std::string& Error() const { return m_error; }

    void Field(const char*, float&) override {}
    void Field(const char*, int&) override {}
    void Field(const char*, bool&) override {}
    void Field(const char*, math::Vector2&) override {}
    void Field(const char*, math::Vector3&) override {}
    void Field(const char*, math::Vector4&) override {}
    void Field(const char*, std::string&) override {}
    void Field(const char*, math::Quaternion&) override {}

    void BeginObject(const char* name) override { m_path.emplace_back(PersistentKey(name)); }
    void EndObject() override { Leave(); }

    std::size_t BeginObjectList(const char* name, std::size_t count) override
    {
        m_path.emplace_back(PersistentKey(name));
        if (m_mode != Mode::ResizeList || Joined() != m_target) {
            return count;
        }
        m_found = true;
        m_applied = true;
        return m_count;
    }
    void BeginObjectElement(std::size_t index) override { m_path.push_back(std::to_string(index)); }
    void EndObjectElement() override { Leave(); }
    std::size_t EndObjectList() override
    {
        Leave();
        return NO_REMOVE;
    }

    void Enum(const char* name, int& v, std::span<const char* const> labels) override
    {
        if (m_mode != Mode::EnumLabel || m_found) {
            return;
        }
        std::string path = Joined();
        if (!path.empty()) {
            path += ".";
        }
        path += PersistentKey(name);
        if (path != m_target) {
            return;
        }
        m_found = true;
        const std::string wanted = util::StringUtils::ToLowerCopy(m_label);
        std::string accepted;
        for (std::size_t i = 0; i < labels.size(); ++i) {
            const std::string label = labels[i] != nullptr ? labels[i] : "";
            if (util::StringUtils::ToLowerCopy(label) == wanted) {
                v = static_cast<int>(i);
                m_applied = true;
                return;
            }
            if (!accepted.empty()) {
                accepted += " | ";
            }
            accepted += label;
        }
        m_error = "'" + m_target + "' は " + accepted + " のいずれか (または添字の数値) を指定してください";
    }

private:
    std::string Joined() const
    {
        std::string joined;
        for (const std::string& segment : m_path) {
            if (!joined.empty()) {
                joined += ".";
            }
            joined += segment;
        }
        return joined;
    }

    void Leave()
    {
        if (!m_path.empty()) {
            m_path.pop_back();
        }
    }

    Mode                     m_mode;    ///< 要素数の変更かラベル指定か。
    std::string              m_target;  ///< 書き先のドット区切りのパス。
    std::size_t              m_count = 0; ///< ResizeList で変える要素数。
    std::string              m_label;   ///< EnumLabel で指定されたラベル。
    std::vector<std::string> m_path;    ///< 今いる反射の位置。
    bool                     m_found = false;   ///< 目標のパスがレシピに実在したか。
    bool                     m_applied = false; ///< 値を書けたか。
    std::string              m_error;   ///< 書けなかった理由。
};

/// @brief 部品リストの上限。
/// @note GPU の定数バッファに載る数と揃えてあり、超えて置くと CPU と GPU で絵が変わる。
std::size_t FluidListLimit(const std::string& path)
{
    if (path == "source") {
        return static_cast<std::size_t>(fluid::kMaxFluidSources);
    }
    if (path == "force") {
        return static_cast<std::size_t>(fluid::kMaxFluidForces);
    }
    if (path == "collider") {
        return static_cast<std::size_t>(fluid::kMaxFluidColliders);
    }
    if (path.ends_with(".motion.key")) {
        return static_cast<std::size_t>(fluid::kMaxFluidMotionKeys);
    }
    if (path.ends_with(".amount.key")) {
        return static_cast<std::size_t>(fluid::kMaxFluidAmountKeys);
    }
    return (std::numeric_limits<std::size_t>::max)();
}

/// @brief sprites を持たない Single Texture の暗黙参照 (`ResolveSpriteReference` の Single) かを判定する。
/// @note この 1 枚は ID を持たないため、ID が引けないことを壊れていると判定してはいけない。
/// @note AI バス側 (AssetHandlers.cpp) にも同じ判定がある。Op 層はバスの内部を include できないので写しを持つ。
/// @see Docs/design/sprite-reference.md
bool IsImplicitSingleSprite(const std::string& texturePath, const std::string& token)
{
    asset::TextureImportSettings settings;
    if (!asset::GetCachedTextureImportSettings(texturePath, settings)) {
        return false;
    }
    if (settings.type != asset::TextureType::Sprite
        || settings.spriteMode != asset::SpriteMode::Single
        || !settings.sprites.empty()) {
        return false;
    }
    return token == util::FileSystem::PathToUtf8(
        util::FileSystem::PathFromUtf8(texturePath).stem());
}

struct FluidTextureCheck {
    std::size_t index = 0;
    bool        textureWritten = false;  ///< texture そのものを今回書いたか (shape だけ変えたなら false)。
};

/// @brief changed ("source.3.texture" / "source.3.shape") から、画像を確かめ直す発生源を拾う。
void CollectFluidTextureChecks(const std::vector<std::string>& changed, std::vector<FluidTextureCheck>& out)
{
    constexpr std::string_view kPrefix = "source.";
    for (const std::string& path : changed) {
        const std::string_view view(path);
        if (!view.starts_with(kPrefix)) {
            continue;
        }
        const std::size_t dot = view.find('.', kPrefix.size());
        if (dot == std::string_view::npos || dot == kPrefix.size()) {
            continue;
        }
        const std::string_view digits = view.substr(kPrefix.size(), dot - kPrefix.size());
        if (!std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            continue;
        }
        const std::string_view key = view.substr(dot + 1);
        if (key != "texture" && key != "shape") {
            continue;
        }
        // changed に載るのは実在した要素の添字だけなので、桁あふれは起きない (上限 kMaxFluidSources)。
        std::size_t index = 0;
        for (const char digit : digits) {
            index = index * 10 + static_cast<std::size_t>(digit - '0');
        }
        auto found = std::find_if(out.begin(), out.end(),
                                  [index](const FluidTextureCheck& check) { return check.index == index; });
        if (found == out.end()) {
            found = out.insert(out.end(), FluidTextureCheck{ index, false });
        }
        if (key == "texture") {
            found->textureWritten = true;
        }
    }
}

/// @brief 書き込み前の姿。Undo はこれへ戻す (無かったなら消す)。
struct FluidFileSnapshot {
    bool        existed = false;
    std::string text;
    bool        metaExisted = false;
};

FluidFileSnapshot CaptureFluidFile(const std::filesystem::path& file)
{
    FluidFileSnapshot snapshot;
    std::error_code ec;
    snapshot.existed = std::filesystem::is_regular_file(file, ec);
    if (snapshot.existed) {
        (void)util::FileSystem::ReadText(file, snapshot.text);
    }
    const std::filesystem::path metaFile = asset::MetaSidecarFsPath(file);
    snapshot.metaExisted = std::filesystem::exists(metaFile, ec);
    return snapshot;
}

void RestoreFluidFile(const std::filesystem::path& file, const FluidFileSnapshot& snapshot)
{
    if (snapshot.existed) {
        (void)util::FileSystem::WriteText(file, snapshot.text);
        return;
    }
    std::error_code ec;
    std::filesystem::remove(file, ec);
    // 書いた直後に Asset Browser が .meta を発行する。本体だけ消すと持ち主の無い GUID が残る。
    if (!snapshot.metaExisted) {
        const std::filesystem::path metaFile = asset::MetaSidecarFsPath(file);
        std::filesystem::remove(metaFile, ec);
    }
}

/// @brief .fluid を編集して書き、Undo で書き込み前へ戻す command。
/// @note UndoStack::Execute と editor.transaction (成否を見ない合成) の両方へ載せるため、Execute は成否を捨て、TryExecute が成否を返す。
class FluidWriteCommand final : public ICommand {
public:
    FluidWriteCommand(EditorContext& ctx, std::string label, std::filesystem::path file, FluidRecipeEdit edit,
                      bool readExisting, std::string requestedPath)
        : m_context(&ctx), m_label(std::move(label)), m_file(std::move(file)), m_edit(std::move(edit)),
          m_readExisting(readExisting), m_requestedPath(std::move(requestedPath))
    {
    }

    void Execute() override
    {
        std::string reason;
        static_cast<void>(Apply(reason));
    }

    bool TryExecute(std::string& reason) override
    {
        reason.clear();
        return Apply(reason);
    }

    void Undo() override
    {
        RestoreFluidFile(m_file, m_before);
        m_context->requests.Post(request::RefreshAssetBrowser{});
    }

    std::string GetDescription() const override { return m_label; }

private:
    /// @brief 今ディスクにある内容を読み直して編集を適用し、書く。Redo も同じ経路。
    bool Apply(std::string& reason)
    {
        const FluidFileSnapshot before = CaptureFluidFile(m_file);
        fluid::FluidRecipe recipe;
        if (m_readExisting) {
            OpResult loadError;
            if (!LoadFluidAt(m_file, m_requestedPath, recipe, loadError)) {
                reason = loadError.message;
                return false;
            }
        }
        if (!m_edit(recipe, reason)) {
            return false;
        }
        std::error_code ec;
        std::filesystem::create_directories(m_file.parent_path(), ec);
        if (!asset::SaveFluidRecipe(FluidAbsolutePath(m_file), recipe)) {
            reason = ".fluid を書き込めません: " + m_requestedPath;
            return false;
        }
        m_before = before;
        m_context->requests.Post(request::RefreshAssetBrowser{});
        return true;
    }

    EditorContext*        m_context;       ///< Asset Browser の更新を要求する先。
    std::string           m_label;         ///< 履歴に出す名前。
    std::filesystem::path m_file;          ///< 書き込む .fluid の絶対パス。
    FluidRecipeEdit       m_edit;          ///< 実行時に読み直したレシピへ適用する編集。
    bool                  m_readExisting;  ///< 実行時に既存の .fluid を読み直すか。
    std::string           m_requestedPath; ///< メッセージに載せる、呼び出し側のパス。
    FluidFileSnapshot     m_before;        ///< 直近の書き込み前の姿。Undo が戻す先。
};

} // namespace

std::span<const FluidPresetEntry> FluidPresetEntries()
{
    static constexpr FluidPresetEntry PRESETS[] = {
        { asset::FluidPreset::Smoke,       "Smoke" },
        { asset::FluidPreset::Fire,        "Fire" },
        { asset::FluidPreset::Explosion,   "Explosion" },
        { asset::FluidPreset::Steam,       "Steam" },
        { asset::FluidPreset::DustBurst,   "DustBurst" },
        { asset::FluidPreset::Ink,         "Ink" },
        { asset::FluidPreset::MagicWisp,   "MagicWisp" },
        { asset::FluidPreset::HeatHaze,    "HeatHaze" },
        { asset::FluidPreset::WaterSplash, "WaterSplash" },
        { asset::FluidPreset::WaterJet,    "WaterJet" },
        { asset::FluidPreset::BloodBurst,  "BloodBurst" },
        { asset::FluidPreset::LavaBlob,    "LavaBlob" },
        { asset::FluidPreset::PlasmaBurst, "PlasmaBurst" },
        { asset::FluidPreset::ArcHaze,     "ArcHaze" },
        { asset::FluidPreset::GroundRing,  "GroundRing" },
        { asset::FluidPreset::ColdMist,    "ColdMist" },
        { asset::FluidPreset::ChargeVortex,"ChargeVortex" },
        { asset::FluidPreset::EmberBurst,  "EmberBurst" },
        { asset::FluidPreset::SigilFlare,  "SigilFlare" },
    };
    return PRESETS;
}

bool FindFluidPreset(const std::string& requested, asset::FluidPreset& outPreset)
{
    const std::string wanted = util::StringUtils::ToLowerCopy(requested);
    for (const FluidPresetEntry& entry : FluidPresetEntries()) {
        if (wanted == util::StringUtils::ToLowerCopy(entry.id) || wanted == util::StringUtils::ToLowerCopy(asset::FluidPresetName(entry.preset))) {
            outPreset = entry.preset;
            return true;
        }
    }
    return false;
}

std::string FluidPresetIdList()
{
    std::string list;
    for (const FluidPresetEntry& entry : FluidPresetEntries()) {
        if (!list.empty()) {
            list += ", ";
        }
        list += entry.id;
    }
    return list;
}

std::string FluidAbsolutePath(const std::filesystem::path& path)
{
    std::string text = util::FileSystem::PathToUtf8(path);
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

std::string FluidProjectRelative(const EditorContext& ctx, const std::string& absolute)
{
    namespace fs = std::filesystem;
    if (absolute.empty() || ctx.projectRoot.empty()) {
        return absolute;
    }
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(fs::path(ctx.projectRoot), ec);
    const fs::path path = fs::weakly_canonical(util::FileSystem::PathFromUtf8(absolute), ec);
    const fs::path relative = fs::relative(path, root, ec);
    if (ec || relative.empty() || relative.begin()->generic_string() == "..") {
        return absolute;
    }
    return relative.generic_string();
}

bool ResolveFluidPath(const EditorContext& ctx, const std::string& requested,
                      std::filesystem::path& outFile, std::string& outRelative, OpResult& err)
{
    if (ctx.projectRoot.empty()) {
        err = OpResult::Err("NO_PROJECT", "projectRoot が未設定です");
        return false;
    }
    std::error_code ec;
    if (!ResolveProjectAssetFile(ctx, requested, outFile, outRelative)
        || std::filesystem::is_directory(outFile, ec)) {
        err = OpResult::Err("BAD_PATH", "projectRoot 配下の .fluid を指定してください: " + requested);
        return false;
    }
    if (asset::ClassifyAssetExtension(util::FileSystem::PathToUtf8(outFile.extension())) != asset::AssetKind::Fluid) {
        err = OpResult::Err("BAD_PATH", ".fluid のパスを指定してください: " + requested);
        return false;
    }
    return true;
}

bool LoadFluidAt(const std::filesystem::path& file, const std::string& relative,
                 fluid::FluidRecipe& outRecipe, OpResult& err)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        err = OpResult::Err("FLUID_NOT_FOUND", ".fluid が見つかりません: " + relative);
        return false;
    }
    std::string reason;
    if (!asset::LoadFluidRecipe(FluidAbsolutePath(file), outRecipe, &reason)) {
        err = OpResult::Err("FLUID_READ_FAILED", ".fluid を読み取れません: " + relative
                           + (reason.empty() ? std::string{} : " (" + reason + ")"));
        return false;
    }
    return true;
}

const OpData* PresentFluidArg(const OpArgs& args, std::string_view name)
{
    const OpData* value = args.GetData(name);
    return value != nullptr && !value->IsNull() ? value : nullptr;
}

bool FluidNumber(const OpData& value, double& out)
{
    if (value.IsInt()) {
        out = static_cast<double>(value.AsInt64());
        return true;
    }
    if (value.IsFloat()) {
        out = value.AsDouble();
        return true;
    }
    return false;
}

int FluidExactInt(const OpData& value, int fallback)
{
    if (value.IsInt()) {
        int exact = 0;
        return value.TryGetInt32(exact) ? exact : fallback;
    }
    if (value.IsFloat()) {
        const double number = value.AsDouble();
        if (std::isfinite(number) && std::trunc(number) == number
            && number >= static_cast<double>(std::numeric_limits<int>::min())
            && number <= static_cast<double>(std::numeric_limits<int>::max())) {
            return static_cast<int>(number);
        }
    }
    return fallback;
}

OpData FluidStringList(const std::vector<std::string>& items)
{
    OpData array = OpData::MakeArray();
    for (const std::string& item : items) {
        array.Push(OpData(item));
    }
    return array;
}

void ApplyFluidValue(fluid::FluidRecipe& recipe, const std::string& path,
                     const OpData& value, FluidFieldReport& report)
{
    if (value.IsObject()) {
        for (const auto& member : value.AsObject())
            ApplyFluidValue(recipe, path.empty() ? member.first : path + "." + member.first,
                            member.second, report);
        return;
    }
    if (path.empty()) {
        return;
    }

    if (value.IsArray()) {
        const auto& items = value.AsArray();
        const bool objectList = std::all_of(items.begin(), items.end(),
                                            [](const OpData& item) { return item.IsObject(); });
        if (objectList) {
            const std::size_t count = (std::min)(items.size(), FluidListLimit(path));
            FluidPathReflector resize(FluidPathReflector::Mode::ResizeList, path);
            resize.SetCount(count);
            asset::ReflectFluidRecipe(recipe, resize);
            if (resize.Found()) {
                report.applied.push_back(path);
                // 上限は焼き側の都合で、AI が知らずに多めに並べることがある。全部拒否すると
                // 残りの変更まで捨てることになるため切り詰め、落とした分は clamped で返す。
                if (count < items.size()) {
                    report.clamped.push_back(path + ": " + std::to_string(items.size()) + " -> " + std::to_string(count));
                }
                for (std::size_t i = 0; i < count; ++i) {
                    ApplyFluidValue(recipe, path + "." + std::to_string(i), items[i], report);
                }
                return;
            }
            // 空配列はベクトル型の誤りとして JsonWriteReflector に型エラーを言わせる。
            if (!items.empty()) {
                report.unknown.push_back(path);
                return;
            }
        }
    }

    if (value.IsString()) {
        // enum のラベルは TOML に書く名前と同じ ("smoke" / "3d")。fluid.get が添字で返した値を
        // TOML と同じ綴りでも書き戻せるようにする。
        FluidPathReflector label(FluidPathReflector::Mode::EnumLabel, path);
        label.SetLabel(value.AsString());
        asset::ReflectFluidRecipe(recipe, label);
        if (label.Found()) {
            if (label.Applied()) {
                report.applied.push_back(path);
            } else {
                report.errors.push_back(label.Error());
            }
            return;
        }
    }

    // 反射の書き込み側は JSON を受けるので、葉の 1 点だけ写す。writer は値を参照で持つため寿命を揃える。
    const ai::JsonValue json = ai::OpDataToJson(value);
    ai::JsonWriteReflector writer(path, json);
    asset::ReflectFluidRecipe(recipe, writer);
    if (writer.Applied()) {
        report.applied.push_back(path);
    } else if (!writer.Error().empty()) {
        report.errors.push_back(writer.Error());
    } else {
        report.unknown.push_back(path);
    }
}

bool ApplyFluidFields(fluid::FluidRecipe& recipe, const OpData& fields,
                      std::vector<std::string>& outChanged, OpResult& err,
                      std::vector<std::string>* outClamped,
                      const std::string& basePath)
{
    FluidFieldReport report;
    fluid::FluidRecipe working = recipe;
    ApplyFluidValue(working, basePath, fields, report);

    const auto join = [](const std::vector<std::string>& items) {
        std::string text;
        for (const std::string& item : items) {
            if (!text.empty()) {
                text += ", ";
            }
            text += item;
        }
        return text;
    };
    if (!report.unknown.empty()) {
        err = OpResult::Err("UNKNOWN_FIELD", "未知のキー: " + join(report.unknown)
                           + " (fluid_schema で項目名を確認してください。何も書き込んでいません)");
        return false;
    }
    if (!report.errors.empty()) {
        err = OpResult::Err("TYPE_MISMATCH", join(report.errors) + " (何も書き込んでいません)");
        return false;
    }
    recipe = std::move(working);
    outChanged = std::move(report.applied);
    if (outClamped != nullptr) {
        *outClamped = std::move(report.clamped);
    }
    return true;
}

bool CheckFluidTextureSources(const EditorContext& ctx, const fluid::FluidRecipe& recipe,
                              const std::vector<std::string>& changed, std::vector<std::string>& outWarnings,
                              OpResult& err, std::size_t addedSource)
{
    namespace fs = std::filesystem;
    std::vector<FluidTextureCheck> checks;
    CollectFluidTextureChecks(changed, checks);
    if (addedSource != kNoFluidSource
        && std::none_of(checks.begin(), checks.end(),
                        [addedSource](const FluidTextureCheck& check) { return check.index == addedSource; })) {
        checks.push_back({ addedSource, false });
    }

    for (const FluidTextureCheck& check : checks) {
        if (check.index >= recipe.sources.size()) {
            continue;
        }
        const fluid::FluidSource& source = recipe.sources[check.index];
        if (source.shape != fluid::FluidSourceShape::Texture) {
            continue;
        }
        const std::string key = "source." + std::to_string(check.index) + ".texture";
        if (source.texture.empty()) {
            outWarnings.push_back(key + " is empty (shape=texture は画像が無いと何も湧きません)");
            continue;
        }
        // Sprite 参照 (`<画像>::sprite::<ID>`) は元画像を確かめ、コマの在処は別に見る。
        // 参照のまま存在チェックへ回すと、実在する画像まで «見つからない» になる。
        std::string imagePath;
        std::string spriteToken;
        const bool isSprite = asset::ParseSpriteReference(source.texture, imagePath, spriteToken);
        if (imagePath.starts_with("guid:")) {
            if (asset::AssetManager::ResolveAssetPath(imagePath).empty()) {
                outWarnings.push_back("texture not found: " + source.texture + " (" + key + ")");
            }
            continue;
        }
        fs::path file;
        std::string relative;
        if (!ResolveProjectAssetFile(ctx, imagePath, file, relative)) {
            if (check.textureWritten) {
                err = OpResult::Err("BAD_PATH", key + " は projectRoot 相対の画像パスで指定してください (例 \"Assets/Textures/Logo.png\"。何も書き込んでいません): "
                                   + source.texture);
                return false;
            }
            outWarnings.push_back("texture not found: " + source.texture + " (" + key + ")");
            continue;
        }
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) {
            outWarnings.push_back("texture not found: " + relative + " (" + key + ")");
            continue;
        }
        // 切れた Sprite 参照は «アトラス全面» ではなく «読めない» になる (LoadFluidSourceMask)。
        // 黙って板の形で湧くので、書いた側に見える形で言う。
        if (!isSprite) {
            continue;
        }
        const std::string image = file.generic_string();
        asset::TextureImportSettings settings;
        if (!asset::GetCachedTextureImportSettings(image, settings)) {
            outWarnings.push_back("sprite meta not found: " + relative
                                  + " (" + key + " — Texture Type を Sprite にしてください)");
        } else if (asset::FindSprite(settings, spriteToken) == nullptr
                   && !IsImplicitSingleSprite(image, spriteToken)) {
            outWarnings.push_back("sprite not found: " + spriteToken + " in " + relative
                                  + " (" + key + " — sprite_list で ID を確かめてください)");
        }
    }
    return true;
}

void AppendFluidEditorWarning(const std::filesystem::path& file, std::vector<std::string>& warnings)
{
    if (!FluidDocument::HasUnsavedChanges(FluidAbsolutePath(file))) {
        return;
    }
    warnings.emplace_back("この .fluid は Fluid Editor が未保存の変更を抱えたまま開いています。"
                          "人が保存すると今の書き込みは消えます (エディター側で Reload を選んでください)");
}

std::unique_ptr<ICommand> MakeFluidWriteCommand(EditorContext& ctx, std::string label, const std::filesystem::path& file,
                                                FluidRecipeEdit edit, bool readExisting, std::string requestedPath)
{
    return std::make_unique<FluidWriteCommand>(ctx, std::move(label), file, std::move(edit), readExisting,
                                               std::move(requestedPath));
}

std::unique_ptr<ICommand> MakeFluidReplaceCommand(EditorContext& ctx, std::string label, const std::filesystem::path& file,
                                                  const fluid::FluidRecipe& recipe, std::string requestedPath)
{
    return MakeFluidWriteCommand(
        ctx, std::move(label), file,
        [recipe](fluid::FluidRecipe& target, std::string&) {
            target = recipe;
            return true;
        },
        false, std::move(requestedPath));
}

} // namespace fbzz::editor
