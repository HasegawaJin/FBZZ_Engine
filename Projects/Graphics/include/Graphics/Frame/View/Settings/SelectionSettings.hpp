/// @file    SelectionSettings.hpp
/// @brief   選択アウトラインとオブジェクトマスクの要求の設定と項目一覧。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cstdint>
#include <tuple>
#include <vector>

namespace fbzz::renderer {

struct RenderSelectionID {
    uint32_t index = 0xFFFFFFFFu;  ///< 選択対象のスロット番号。0xFFFFFFFF は無効。
    uint32_t generation = 0;  ///< スロット再利用を見分ける世代番号。
};

/// @note オブジェクトマスクへの申告 1 件。selectedObjects (エディタ選択) とは別系統で、
/// @note スクリプトが「この GameObject をマスクへ描け」と毎フレーム申告する。
/// @note RGB/A の意味は «エンジンが決めた意味» を持たず、読む側 (カスタムパスの
/// @note       シェーダー) と対で決まる (輪郭=縁の色/太さ、グロー=光る色/強さ、シルエット=
/// @note       透視色/濃さ等)。同じフレームに複数の意味が並びうるため要求ごとに値を持つ。
/// @note frame は Time::frameCount。対象破棄・Play 停止・スクリプト無効化のいずれでも
/// @note       消し忘れが起こりうる上、EntityID の index は世代を跨いで再利用されるため、
/// @note       申告フレームだけ有効とみなして生存を判定する (IsObjectMaskRequestLive)。
struct RenderObjectMaskRequest {
    RenderSelectionID id;  ///< マスクへ描く対象。
    /// @note マスクの RGB (輪郭=縁の色 / グロー=光らせる色 / シルエット=透視する色 / DoF=任意)。
    float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    /// @note マスクの A へ入る 0〜1 のスカラー (輪郭=太さ / グロー=強さ / シルエット=濃さ / DoF=ボカすな重み)。
    float value = 1.0f;
    /// @note 子の MeshRenderer / SkinnedMeshRenderer も同じ値で描くか。マテリアル単位で
    /// @note メッシュを分けたモデルは、これが無いとルートだけが描かれて形にならない。
    bool includeChildren = true;
    /// @note 手前に何かある画素を捨てるか。
    /// @note 輪郭は «見えているもの» の縁でないと透視になるが、壁越しのシルエット表示は
    /// @note       «見えていない» ことそのものが目的で判定の向きが逆になる。ここ 1 つで両方書ける。
    bool visibleOnly = true;
    /// @note Time::frameCount。描画側はこのフレームに申告されたものだけを描く。
    uint64_t frame = 0;
};

/// @note 今フレームの申告として扱ってよいか。
/// @note frame + 1 >= frameCount という不等式にしないのは、Time::frameCount がシーンの
/// @note       リセットで 0 へ戻りうる (Time::Reset) ため。不等式だとリセット前の古い要求が
/// @note       すべて «未来» として生き残り、EntityID の index 再利用と噛み合って誤爆する。
/// @note 1 フレーム前まで許すのは、スクリプト更新より前に描かれるビュー (Editor が
/// @note       1 フレームに 2 面描く構成) で片方だけ輪郭が消えるのを防ぐため。
[[nodiscard]] inline bool IsObjectMaskRequestLive(const RenderObjectMaskRequest& request,
                                               uint64_t frameCount)
{
    return request.frame == frameCount || request.frame + 1 == frameCount;
}

/// @brief エディターの選択アウトラインと、スクリプトのオブジェクトマスク要求の設定。
/// @note selectedObjects と objectMaskRequests は毎フレーム組み立てる実行時の値で、保存しない。
struct SelectionSettings {
    bool showOutline = true;  ///< 選択アウトラインを描くか。
    float outlineWidth = 0.045f;  ///< 選択アウトラインの太さ。
    float outlineColor[4] = { 1.0f, 0.82f, 0.22f, 1.0f };  ///< 選択アウトラインの色 (RGBA)。
    std::vector<RenderSelectionID> selectedObjects;  ///< アウトラインを描く選択中のオブジェクト。
    /// @note ランタイムの輪郭要求。エディタ選択とは別の RT (objectMask) へ描かれ、
    /// @note 見た目は CustomPostProcess のシェーダーが決める。ProjectSettings へは保存しない。
    std::vector<RenderObjectMaskRequest> objectMaskRequests;

    /// @brief エディターで選択中か (selectedObjects は選択の子孫も含む)。
    /// @param[in] index 調べる Entity の番号。
    /// @param[in] generation 調べる Entity の世代。
    /// @return selectedObjects に同じ番号・世代があれば true。
    [[nodiscard]] bool IsSelected(uint32_t index, uint32_t generation) const
    {
        for (const RenderSelectionID& selected : selectedObjects) {
            if (selected.index == index && selected.generation == generation) {
                return true;
            }
        }
        return false;
    }
};

/// @brief SelectionSettings の項目一覧。
/// @note アウトラインの 3 項目は ProjectSettings.toml の `[render]` だけが保存する (アセットは保存もコピーもしない)。
/// @note リスト 2 つは実行時の値で、どの保存先も保存しない。
/// @note `InProject` の綴りは ProjectSettings.toml の `[render]` の旧来のキー。
inline constexpr auto SELECTION_SETTINGS_FIELDS = std::tuple{
    RuntimeField("showOutline", &SelectionSettings::showOutline).InProject("showSelectionOutline"),
    RuntimeField("outlineWidth", &SelectionSettings::outlineWidth).InProject("outlineWidth"),
    RuntimeField("outlineColor", &SelectionSettings::outlineColor).InProject("outlineColor"),
    RuntimeField("selectedObjects", &SelectionSettings::selectedObjects),
    RuntimeField("objectMaskRequests", &SelectionSettings::objectMaskRequests),
};
static_assert(IsCompleteSettingFieldList<SelectionSettings>(SELECTION_SETTINGS_FIELDS),
    "SelectionSettings にメンバーを足したら SELECTION_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief SelectionSettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<SelectionSettings> = SELECTION_SETTINGS_FIELDS;

} // namespace fbzz::renderer
