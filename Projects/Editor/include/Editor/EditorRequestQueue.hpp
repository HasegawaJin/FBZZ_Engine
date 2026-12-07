/// @file    EditorRequestQueue.hpp
/// @brief   パネル・オペレーター・EditorApp の間で受け渡す一回限りの要求を、型付きで積む入れ物。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace fbzz::editor::request {

/// @brief Asset Browser に一覧の再構築を頼む。
struct RefreshAssetBrowser {};
/// @brief 選択中のオブジェクトの名前変更を始めるよう Hierarchy に頼む。
struct RenameSelected {};
/// @brief Game Viewport にフォーカスを移すよう頼む。
struct FocusGameViewport {};
/// @brief ゲームへカーソルを返す (キャプチャする) よう EditorApp に頼む。
struct CaptureGameCursor {};
/// @brief ワークスペース (マップ編集モード) の切り替えを頼む。
struct ToggleMapEditingMode {};
/// @brief Build Output パネルを開くよう頼む。
struct OpenBuildOutput {};
/// @brief Build Output を開き、最初のエラーまで移動するよう頼む。
struct FocusBuildError {};
/// @brief Project Settings パネルを開くよう頼む。
struct OpenProjectSettings {};
/// @brief Build Settings パネルを開くよう頼む。
struct OpenBuildSettings {};
/// @brief Analysis パネルへ移動するよう頼む。
struct OpenAnalysis {};
/// @brief Animation Graph パネルを出すよう頼む。開く Controller は別の経路で渡す。
struct OpenAnimationGraph {};
/// @brief Behavior Tree パネルを出すよう頼む。
struct OpenBehaviorTree {};
/// @brief SFX Editor を出すよう頼む。
struct OpenSfxEditor {};
/// @brief Sequence パネルを出すよう頼む。
struct OpenSequence {};
/// @brief 現在の Prefab 編集をディスクへ保存するよう頼む。
struct SavePrefabEdit {};
/// @brief 現在の Prefab 編集を保存せずに閉じるよう頼む。
struct ClosePrefabEdit {};
/// @brief EditorSettings を通常の終了時保存を待たずに書き出すよう頼む。
struct SaveEditorSettings {};
/// @brief 自動保存の待機を省いて ProjectSettings を書くよう頼む。
struct SaveProjectSettings {};
/// @brief Scene View の視点を現在の選択へ合わせるよう頼む。
struct FocusOnSelected {};
/// @brief Scene View カメラをブックマーク位置へ移すよう頼む。
struct TeleportCamera {};
/// @brief Scene View の射影モードを切り替えるよう頼む。
struct SwitchCameraProjection {};
/// @brief Behavior Tree の自動整列 (Undo 履歴を作る) を頼む。
struct AutoLayoutBehaviorTree {};
/// @brief 現在のシーンを保存するよう頼む。
/// @note StatusBar の未保存マークが Post し、EditorApp::RenderPanels が Ctrl+S と同じ Operator (scene.save) で処理する。
struct SaveScene {};

/// @brief Prefab 編集モードで .prefab を開くよう頼む。
struct OpenPrefabEdit {
    std::string path; ///< 開く .prefab の Assets 相対パス。
};
/// @brief Fluid Editor で .fluid を開くよう頼む。
struct OpenFluidEditor {
    std::string path; ///< 開く .fluid の実パス。
};
/// @brief Asset Browser が再インポート画面を開くよう頼む。
struct OpenImportModal {
    std::string path; ///< 再インポートの対象パス。
};
/// @brief Asset Browser で項目を見せるよう頼む。
struct RevealAsset {
    std::string path; ///< 見せる項目のパス。絶対パスまたは Assets 相対。
    bool        select = false; ///< 処理した Asset Browser が選択と Inspector の対象も移すか。
};
/// @brief Inspector が改名したアニメーションステートを Animation Graph へ知らせる。
struct AnimationGraphStateRenamed {
    std::string from; ///< 改名前のステート名。
    std::string to; ///< 改名後のステート名。
};
/// @brief Inspector が改名したアニメーションレイヤーを Animation Graph へ知らせる。
struct AnimationGraphLayerRenamed {
    std::string from; ///< 改名前のレイヤー名。
    std::string to; ///< 改名後のレイヤー名。
};
/// @brief Inspector が消したアニメーションレイヤーを Animation Graph へ知らせる。
struct AnimationGraphLayerRemoved {
    std::string name; ///< 消したレイヤー名。
};

/// @brief 積める要求の全種類。
using Request = std::variant<
    RefreshAssetBrowser, RenameSelected, FocusGameViewport, CaptureGameCursor, ToggleMapEditingMode,
    OpenBuildOutput, FocusBuildError, OpenProjectSettings, OpenBuildSettings, OpenAnalysis,
    OpenAnimationGraph, OpenBehaviorTree, OpenSfxEditor, OpenSequence, SavePrefabEdit,
    ClosePrefabEdit, SaveEditorSettings, SaveProjectSettings, FocusOnSelected, TeleportCamera,
    SwitchCameraProjection, AutoLayoutBehaviorTree, SaveScene, OpenPrefabEdit, OpenFluidEditor,
    OpenImportModal, RevealAsset, AnimationGraphStateRenamed, AnimationGraphLayerRenamed,
    AnimationGraphLayerRemoved>;

} // namespace fbzz::editor::request

namespace fbzz::editor {

/// @brief 型付きの要求キュー。発行側が Post し、処理側が自分の型だけを取り出す。
/// @note 要求の型 (request:: の構造体) は「誰が何を頼んでいるか」を表す。以前の EditorContext の bool / 文字列フラグ 1 本に 1 型を対応させる。
///       型名で grep すれば、発行側 (Post) と処理側 (Take / Peek) の両方が見つかる。
/// @note 同じ型の要求は 1 件にまとめる。2 回 Post すると後の内容が残る (以前のフラグと同じ「立てる」「最新の値で上書きする」の意味)。
///       異なる型は最初に Post された順に並ぶ。処理側はこれまでと同じ場所で自分の型を Take するので、
///       同じフレームのどこで処理されるかは変わらない。
class EditorRequestQueue {
public:
    /// @brief 要求を積む。同じ型の要求が既にあれば内容を置き換える。
    /// @param[in] value 積む要求。
    template <typename T>
    void Post(T value)
    {
        for (request::Request& entry : m_entries) {
            if (std::holds_alternative<T>(entry)) {
                entry = std::move(value);
                return;
            }
        }
        m_entries.emplace_back(std::move(value));
    }

    /// @brief 型 T の要求が積まれているか。取り出さない。
    /// @return 積まれていれば true。
    template <typename T>
    [[nodiscard]] bool Has() const
    {
        return Peek<T>() != nullptr;
    }

    /// @brief 型 T の要求を取り出さずに見る。
    /// @return 要求への参照。無ければ nullptr。次に Post か Take か Cancel をするまで有効。
    template <typename T>
    [[nodiscard]] const T* Peek() const
    {
        for (const request::Request& entry : m_entries) {
            if (const T* found = std::get_if<T>(&entry)) {
                return found;
            }
        }
        return nullptr;
    }

    /// @brief 型 T の要求を取り出して、キューから外す。
    /// @return 取り出した要求。無ければ空。
    template <typename T>
    [[nodiscard]] std::optional<T> Take()
    {
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
            if (T* found = std::get_if<T>(&*it)) {
                std::optional<T> taken(std::move(*found));
                m_entries.erase(it);
                return taken;
            }
        }
        return std::nullopt;
    }

    /// @brief 型 T の要求を処理せずに取り下げる。
    /// @return 取り下げた要求があれば true。
    template <typename T>
    bool Cancel()
    {
        return Take<T>().has_value();
    }

    /// @brief 積まれている要求の数。
    [[nodiscard]] std::size_t Size() const { return m_entries.size(); }

    /// @brief 先頭から数えて index 番目の要求の型の位置 (request::Request の index) を返す。順序の検証用。
    [[nodiscard]] std::size_t KindAt(std::size_t index) const { return m_entries[index].index(); }

    /// @brief 積まれている要求をすべて捨てる。
    void Clear() { m_entries.clear(); }

private:
    std::vector<request::Request> m_entries; ///< Post された順に並ぶ未処理の要求。同じ型は 1 件だけ。
};

} // namespace fbzz::editor
