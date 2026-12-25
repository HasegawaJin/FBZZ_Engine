/// @file    ImGuiWidgetsInternal.hpp
/// @brief   ImGui カスタムウィジェット実装 (Asset / Input / Layout / Card) が共有する内部状態と補助関数の宣言。src 配下で閉じる内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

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

namespace fbzz::editor::widgets::internal {

/// @name AssetPathField / DrawAssetPickerModal
struct AssetPickerState {
    bool                     open             = false; ///< ピッカーのモーダルが開いているか。
    AssetPickerHost          host             = AssetPickerHost::INSPECTOR; ///< ピッカーを開いた画面の種類。
    std::string*             target           = nullptr; ///< 選択結果を書き込む文字列。所有しない。
    std::string*             justPickedTarget = nullptr; ///< 直前のフレームで選ばれた値の書き込み先。所有しない。
    ImGuiID                  fieldId          = 0; ///< ピッカーを開いたフィールドの ImGui ID。0 ならフィールドを経由しない。
    std::string              fieldValue; ///< フィールド経由で選ばれた値。
    bool                     fieldPicked      = false; ///< フィールド経由で値が選ばれたか。
    int                      fieldSeenFrame   = -1; ///< フィールドを最後に描いたフレーム番号。未描画は -1。
    std::string              projectRoot; ///< プロジェクトルートの絶対パス。
    std::vector<std::string> filterExts; ///< 一覧に出す拡張子の絞り込み。
    char                     search[256]      = {}; ///< 検索文字列の入力バッファ。
    std::vector<std::string> files; ///< 絞り込み後に一覧へ並べるファイル。
    ImVec2                   anchorPos        = {};  ///< "..." ボタンの直下位置
};

/// @note ピッカー行のサムネイル。texId があれば画像を、無ければ color スウォッチを描く。
struct PickerThumb {
    void*  texId = nullptr;              ///< 画像 / マテリアルのアルベドテクスチャ
    ImVec4 color = { 0.0f, 0.0f, 0.0f, 0.0f }; ///< マテリアルのアルベド色 (テクスチャ無し時, a>0 で有効)
    uint32_t width = 0; ///< 元画像の幅 [画素]。Sprite の矩形を UV へ直すのに使う。
    uint32_t height = 0; ///< 元画像の高さ [画素]。
};

/// @note ピッカーが並べる Sprite 一覧。.meta の書き込み時刻で必ず作り直す。
/// @note 無効化を持たないと、Sprite Editor で切り直した直後に «既に消えた ID» を配り続け割り当てた瞬間に参照が切れる。
struct CachedSpriteList {
    std::filesystem::file_time_type writeTime{}; ///< .meta の書き込み時刻。キャッシュの失効判定に使う。
    std::vector<asset::SpriteRect>  sprites; ///< Sprite の矩形一覧。
};

/// @brief ImGui コンテキストごとに持つウィジェットの作業状態。
/// @note ピッカーの開閉・サムネイルのキャッシュ・Reveal 要求・式入力の編集中バッファなど、即時モードのウィジェットが複数フレームにまたがって持つ値を 1 か所に束ねる。ImGui のコンテキストに結び付けて持つので、コンテキストを作り直せば (Editor の再起動やテスト) 状態も一緒に消え、プロセス全体の静的状態は持たない。
struct WidgetsState {
    AssetPickerState picker; ///< アセットピッカーの状態。
    /// @note パス → サムネイル。ピッカーを開くたびにクリアして最新の見た目を反映する。
    std::unordered_map<std::string, PickerThumb> thumbCache;
    /// @note パス → Sprite 一覧。.meta の書き込み時刻が変わったら作り直す。
    std::unordered_map<std::string, CachedSpriteList> spriteCache;
    renderer::ResourceManager* thumbnailResources = nullptr; ///< DrawAssetPickerModal が毎フレーム受け取るサムネイル解決先。
    renderer::IImGuiRenderer*  thumbnailImGui = nullptr;     ///< サムネイルを ImGui のテクスチャ ID へ変換する描画窓口。

    /// @note AssetBrowser へ渡す Ping / 選択要求の唯一の置き場。
    /// @note 1 フレームに何度クリックが起きても最後の 1 件だけが意味を持つため、キューではなく上書きの単一スロットにする。EditorApp が取り出した時点で空へ戻す。
    AssetRevealRequest revealRequest;
    bool               revealRequestPending = false; ///< Reveal 要求が未処理か。

    /// @note 式を打っている最中の 1 つ。同時に 2 か所は編集できないので単一で足りる。
    ImGuiID expressionEditId = 0;
    char    expressionBuffer[64] = {}; ///< 式入力の編集中バッファ。
    bool    expressionJustOpened = false; ///< 式入力を開いた直後のフレームか。

    /// @note ComponentHeader が折り畳み状態を書き込む ImGuiID の集合。
    /// @note 1 セッション内で描かれたカードのぶんだけ溜まる (ラベルごとに 1 つなので数百程度)。
    std::unordered_set<ImGuiID> headerStateIds;
};

struct AssignedSpriteThumb {
    void* texId = nullptr; ///< 割り当て済みスプライトのテクスチャ ID。
    ImVec2 uvMin = { 0.0f, 0.0f }; ///< UV の左上。
    ImVec2 uvMax = { 1.0f, 1.0f }; ///< UV の右下。
    std::string displayName; ///< 表示名。
    std::string brokenReason;   ///< 非空なら参照が切れている (フィールドを赤で描く)
    std::filesystem::file_time_type metaWriteTime{}; ///< .meta の書き込み時刻。キャッシュの失効判定に使う。
    bool resolved = false; ///< 解決処理を済ませたか。
};

/// @brief 割り当て済みテクスチャ参照を GPU プレビューへ解決した結果。
/// @note texId が null かつ broken なら «参照はあるのに読めない»。空欄は両方とも偽。
struct TexturePreview {
    void*         texId  = nullptr; ///< GPU のテクスチャ ID。
    ImVec2        uvMin  = { 0.0f, 0.0f }; ///< UV の左上。
    ImVec2        uvMax  = { 1.0f, 1.0f }; ///< UV の右下。
    std::uint32_t width  = 0;   ///< 0 なら解像度不明 (Sprite のコマ等)
    std::uint32_t height = 0; ///< 解像度の高さ [画素]。0 なら解像度不明。
    bool          broken = false; ///< 参照はあるのに読めない状態か。
};

/// @note カード / 区切り表現の寸法。すべて現在のフォントサイズから作る。
/// @note px 直値だと、UI スケールが文字だけを拡大するので倍率ごとに比率が崩れる。
/// @note ヘッダーと本文で別々に計算しないこと。継ぎ目で帯の太さが変わると段差になる。
struct CardMetrics {
    float accent; ///< 左帯の太さ
    float indent; ///< 本文の字下げ
};

/// @brief 文字列の先頭を省略記号に置き換え、末尾側を残して幅に収める。
std::string ElideLeadingToWidth(std::string_view value, float width);

/// @brief 現在の ImGui コンテキストのウィジェット状態を返す。無ければ作ってコンテキストの終了フックへ結び付ける。
[[nodiscard]] WidgetsState& State();

void CompleteAssetPick(const std::string& reference);

const std::string* AssetPickerValue();

/// @brief アセットのサムネイルを解決する。
const PickerThumb& ResolveThumb(const std::string& absPath, const std::string& rel,
                                const std::string& ext,
                                renderer::ResourceManager* res,
                                renderer::IImGuiRenderer* imgui);

/// @brief Sprite 型 Texture のサブアセット矩形を解決する。
const std::vector<asset::SpriteRect>& ResolveSprites(const std::string& absPath);

/// @brief 割り当て済みの Sprite 参照を解決する。
const AssignedSpriteThumb& ResolveAssignedSpriteThumb(const std::string& reference);

/// @brief 画像パス / Sprite 参照をサムネイル描画に必要な情報へ解決する。
TexturePreview ResolveTexturePreview(const std::string& reference);

/// @brief 透明部分を «黒い絵» と区別するための市松模様を敷く。
void DrawCheckerboard(ImDrawList* dl, ImVec2 min, ImVec2 max, int cells);

/// @brief 拡張子に対応するバッジの色を返す。
ImVec4 ExtBadgeColor(const std::string& ext);

/// @brief 拡張子フィルタ文字列を拡張子ごとに分解する。
std::vector<std::string> SplitFilterExts(const char* exts);

/// @brief 拡張子フィルタが Sprite サブアセット参照を受けるか判定する。
bool AllowsSprites(const std::vector<std::string>& allowed);

CardMetrics Metrics();

} // namespace fbzz::editor::widgets::internal
