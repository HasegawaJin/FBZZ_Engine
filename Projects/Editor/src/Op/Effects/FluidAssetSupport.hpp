/// @file    FluidAssetSupport.hpp
/// @brief   .fluid アセットを編集する Operator (fluid.asset.* / fluid.bake.*) と AI バスの fluid 照会が共有する補助。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 編集の実体 (パスの解決・fields の適用・部品の増減・書き込みと Undo) はここと FluidAssetOperators.cpp / FluidBakeOperators.cpp にだけ置く。AI バス (FluidHandlers.cpp) は payload を引数へ写して Operator を呼び、読み取りの Query だけがこの補助を直接使う。
/// @note Op 層は AI 層を知らない契約 (Editor/Op/OpData.hpp) なので、fields は OpData で受ける。TOML と同じキー名で書く反射 (JsonWriteReflector) へ渡す葉の 1 点だけ JSON へ写す。
#pragma once

#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OpData.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::editor {

struct EditorContext;

/// @brief プリセットの識別子テーブルの 1 行。
/// @note FluidPresetName は «Fire (loop)» のような表示名で、空白や括弧を含むため AI が引数として書き写す識別子には向かない。
struct FluidPresetEntry {
    asset::FluidPreset preset; ///< 作るプリセット。
    const char*        id;     ///< 引数として書き写せる識別子。
};

/// @brief 受け付けるプリセットの識別子表。
[[nodiscard]] std::span<const FluidPresetEntry> FluidPresetEntries();

/// @brief 識別子または表示名 (大文字小文字は問わない) からプリセットを引く。
/// @param[in] requested プリセットの識別子または表示名。
/// @param[out] outPreset 見つけたプリセット。失敗時は未変更。
/// @return 見つかれば true。
[[nodiscard]] bool FindFluidPreset(const std::string& requested, asset::FluidPreset& outPreset);

/// @brief UNKNOWN_PRESET のメッセージへ載せる、識別子の「, 」区切りの一覧。
[[nodiscard]] std::string FluidPresetIdList();

/// @brief LoadFluidRecipe / SaveFluidRecipe / FluidBakeService が受け取る UTF-8 のパス文字列に変換する。
/// @param[in] path 変換するパス。
/// @return UTF-8 のパス文字列。
[[nodiscard]] std::string FluidAbsolutePath(const std::filesystem::path& path);

/// @brief FluidBakeService が返す実パスを、要求と同じ projectRoot 相対へ戻す。
/// @param[in] ctx エディターコンテキスト。projectRoot を使う。
/// @param[in] absolute 実パス。
/// @return projectRoot の外なら実パスのまま。
[[nodiscard]] std::string FluidProjectRelative(const EditorContext& ctx, const std::string& absolute);

/// @brief projectRoot 配下の .fluid のパスへ解決する。
/// @param[out] outFile 解決した絶対パス。
/// @param[out] outRelative projectRoot 相対のパス。
/// @param[out] err 失敗時のエラー (NO_PROJECT / BAD_PATH)。
/// @return 解決できれば true。
[[nodiscard]] bool ResolveFluidPath(const EditorContext& ctx, const std::string& requested,
                                    std::filesystem::path& outFile, std::string& outRelative, OpResult& err);

/// @brief .fluid を読む。
/// @param[out] err 失敗時のエラー (FLUID_NOT_FOUND / FLUID_READ_FAILED)。
/// @return 読めれば true。
[[nodiscard]] bool LoadFluidAt(const std::filesystem::path& file, const std::string& relative,
                               fluid::FluidRecipe& outRecipe, OpResult& err);

/// @brief Data 引数のうち、値があって null でないもの。
/// @param[in] args Operator の引数。
/// @param[in] name 引数名。
/// @return 無ければ nullptr。
[[nodiscard]] const OpData* PresentFluidArg(const OpArgs& args, std::string_view name);

/// @brief 数値 (整数か小数) の引数を double で読む。
/// @param[in] value 読む引数。
/// @param[out] out 読んだ数値。
/// @return 数値でなければ false。
[[nodiscard]] bool FluidNumber(const OpData& value, double& out);

/// @brief int に正確に収まる整数 (3.0 のような小数表記を含む) だけを読む。
/// @param[in] value 読む引数。
/// @param[in] fallback 整数として収まらないときの値。
/// @return 収まらなければ fallback。
[[nodiscard]] int FluidExactInt(const OpData& value, int fallback = 0);

/// @brief 文字列の配列を OpData の配列へ写す。
/// @param[in] items 写す文字列。
/// @return 文字列の配列の Data。
[[nodiscard]] OpData FluidStringList(const std::vector<std::string>& items);

/// @brief fields の適用で何を書いたかの記録。
struct FluidFieldReport {
    std::vector<std::string> applied; ///< 書けたキー。
    std::vector<std::string> unknown; ///< レシピに無いキー。
    std::vector<std::string> errors;  ///< 型や綴りが合わなかった理由。
    std::vector<std::string> clamped; ///< 上限で切り詰めた配列 ("source: 20 -> 16")。
};

/// @brief fields の 1 項目をレシピへ書く。オブジェクトは入れ子として潜る。
/// @param[in] path ドット区切りのキー。空なら value をレシピ直下の部分指定として読む。
/// @note オブジェクトの配列は «要素数をその長さにしてから各要素へ部分適用» する。配列内で省いたキーは既存値のまま。
void ApplyFluidValue(fluid::FluidRecipe& recipe, const std::string& path, const OpData& value, FluidFieldReport& report);

/// @brief fields をレシピへ適用する。1 つでも書けないキーがあれば何も書かない。
/// @param[in] basePath 指定すると fields をその下 ("source.3" など) への部分指定として読む。
/// @param[out] err 失敗時のエラー (UNKNOWN_FIELD / TYPE_MISMATCH)。
/// @return 全部書けたら true。
/// @note 一部だけ書いて成功にすると、書けなかったキーを AI が見落としたまま焼き直しに進み、何度焼いても狙いの絵にならない。
[[nodiscard]] bool ApplyFluidFields(fluid::FluidRecipe& recipe, const OpData& fields, std::vector<std::string>& outChanged,
                                    OpResult& err, std::vector<std::string>* outClamped = nullptr,
                                    const std::string& basePath = std::string{});

/// @brief addedSource に「追加した発生源はなし」を渡すための値。
constexpr std::size_t kNoFluidSource = (std::numeric_limits<std::size_t>::max)();

/// @brief texture 形の発生源の画像を確かめる。
/// @param[in] changed ApplyFluidFields が返した、今回書いたキー。
/// @param[in] addedSource 今回追加した発生源の添字。texture を書いていなくても確かめる。
/// @param[out] outWarnings 見つからない画像などの警告。
/// @param[out] err 今回書いた画像が projectRoot の外なら BAD_PATH。
/// @return 書いてよければ true。
/// @note 画像が無くても書けるのは、レシピを先に組み後から画像を描き起こす運用があるため。
[[nodiscard]] bool CheckFluidTextureSources(const EditorContext& ctx, const fluid::FluidRecipe& recipe,
                                            const std::vector<std::string>& changed, std::vector<std::string>& outWarnings,
                                            OpResult& err, std::size_t addedSource = kNoFluidSource);

/// @brief Fluid Editor が未保存で開いていると、ここで書いた内容は保存時に消えることを警告へ足す。
/// @param[in] file 書き込み先の .fluid のパス。
/// @param[in,out] warnings 警告の追加先。
/// @note 黙って書けたことにするより消えうると伝える方が、AI が次の書き込みを諦めるか人に知らせられる。
void AppendFluidEditorWarning(const std::filesystem::path& file, std::vector<std::string>& warnings);

/// @brief 実行時に読み直したレシピへ適用する編集。
/// @param[in,out] recipe そのとき .fluid にあるレシピ。
/// @param[out] reason 失敗の理由。
/// @return 適用できれば true。
using FluidRecipeEdit = std::function<bool(fluid::FluidRecipe& recipe, std::string& reason)>;

/// @brief .fluid を編集して書く command (Undo で書き込み前のバイト列へ戻す。無かったなら消す)。
/// @param[in] edit Execute のたびに、その時点のファイルを読み直したレシピへ適用する。
/// @param[in] readExisting false なら読まず、空のレシピへ edit を適用する (新規作成)。
/// @param[in] requestedPath 失敗のメッセージへ載せる、呼び出し側が指定したパス。
/// @return 未適用の command。TryExecute が成否を返す。
/// @note editor.transaction は全 command を組み立ててから実行する。書き込む内容を組み立て時に決めると、同じ .fluid への 2 回目の編集が 1 回目を上書きするので、編集は実行時にディスクの現状へ適用する。Redo も同じ。
/// @note 実行時は Asset Browser の更新を要求する。
[[nodiscard]] std::unique_ptr<ICommand> MakeFluidWriteCommand(EditorContext& ctx, std::string label,
                                                              const std::filesystem::path& file, FluidRecipeEdit edit,
                                                              bool readExisting, std::string requestedPath);

/// @brief レシピ全体を置き換えて書く command (新規作成・上書き)。読み直しはしない。
/// @param[in,out] ctx エディターコンテキスト。
/// @param[in] label Undo 履歴に出す名前。
/// @param[in] file 書き込み先の .fluid のパス。
/// @param[in] recipe 書き込むレシピ。
/// @param[in] requestedPath 失敗のメッセージへ載せる、呼び出し側が指定したパス。
/// @return 未適用の command。
[[nodiscard]] std::unique_ptr<ICommand> MakeFluidReplaceCommand(EditorContext& ctx, std::string label,
                                                                const std::filesystem::path& file,
                                                                const fluid::FluidRecipe& recipe, std::string requestedPath);

/// @brief .fluid の作成・編集 Operator (fluid.asset.*) を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterFluidAssetOperators(OperatorRegistry& registry);
/// @brief 焼き・プレビュー・ジョブ取消・演出の作成 Operator (fluid.bake.* / fluid.asset.create_effect) を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterFluidBakeOperators(OperatorRegistry& registry);

} // namespace fbzz::editor
