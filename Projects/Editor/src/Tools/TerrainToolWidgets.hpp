/// @file    TerrainToolWidgets.hpp
/// @brief   地形ツールの各部品が共有する ImGui 部品・ワールド座標の画面投影・ブラシ円の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>
#include <string>
#include <imgui.h>

namespace fbzz::editor {

struct OpResult;

/// @return 参照が Terrain Paint アセット (.terrainpaint) か。メッシュ配置の素材と見分けるために使う。
bool IsTerrainPaintReference(const std::string& reference);

/// @return 配置パレットの index 番目の素材に割り当てる表示色。
ImU32 TerrainPaintColor(size_t index);

/// @return 地形 GO を一覧で見分ける名前。GUID の先頭 8 文字を添える。
std::string TerrainToolObjectLabel(const scene::GameObject& object);

/// @brief アセットブラウザーからのドロップを受ける 1 行の入力欄。
/// @param[in] id ImGui の ID 文字列。
/// @param[in,out] path 入力文字列の保存先。
/// @param[in] capacity path のバイト容量。
void TerrainToolPathField(const char* id, char* path, size_t capacity);

/// @brief 結果の 1 行を描く。"OK" で始まれば緑、それ以外は赤。空なら何も描かない。
/// @param[in] status 表示する結果文字列。
void TerrainToolStatus(const std::string& status);

/// @return オペレーターの結果を "OK: ..." / "Error: ..." の 1 行にした文字列。
std::string TerrainToolOpStatus(const OpResult& result);

/// @brief 地形の層を選ぶコンボ。
/// @param[in,out] layer 選択中の層番号。負なら未選択。
/// @param[in] allowAll true なら未選択 (-1) の項目を先頭に出す。
/// @param[in] unsetLabel 未選択の項目の表示名。
void TerrainToolLayerCombo(const char* label, const scene::TerrainComponent* terrain, int& layer, bool allowAll = false,
    const char* unsetLabel = LOCT("All layers"));

/// @return パスの末尾 (ファイル名) の表示名。空なら "(empty)"。
const char* TerrainToolLayerDisplayName(const std::string& path);

/// @param[out] outObject 見つけた地形の GO。不要なら null。
/// @return シーン内の最初の有効な地形。無ければ null。
scene::TerrainComponent* TerrainToolFirstTerrain(scene::Scene& scene, scene::GameObject** outObject);

/// @brief ワールド座標をビューポートのスクリーン座標へ投影する。カメラの後ろは画面外の値を返す。
/// @param[in] viewProjection ビュー射影行列。
/// @param[in] viewportMin ビューポートの左上スクリーン座標。
/// @param[in] viewportSize ビューポートの寸法。
/// @param[in] p 投影するワールド座標の点。
/// @return スクリーン座標。
ImVec2 TerrainToolProject(const math::Matrix4& viewProjection, const ImVec2& viewportMin,
                          const ImVec2& viewportSize, const math::Vector3& p);

/// @brief 横幅に収まる限り同じ行へ並べる SmallButton。
/// @param[in] rightEdge 行の右端のスクリーン X。
/// @param[in] first 行の先頭のボタンか。先頭なら改行しない。
/// @return 押されたか。
bool TerrainToolFlowButton(const char* label, bool active, float rightEdge, bool first, ThemeColor activeColor);

/// @brief ブラシ円の描画指定。
struct TerrainBrushRing {
    scene::GameObject* terrain = nullptr; ///< 円を重ねる地形。null なら描かない。
    math::Vector3 centerWorld;                  ///< 円の中心のワールド座標。
    float radius = 0.0f;                        ///< 円の半径 [m]。
    bool compensateScale = false;               ///< true なら半径を地形のスケール適用後の距離として扱う。
    ImU32 color = 0;                            ///< 線の色。
    std::string label;                          ///< カーソル脇に出す文字。空なら出さない。
};

/// @brief ブラシ円を地表に沿ってビューポートへ ImGui DrawList で描く (スクリーン空間投影)。
/// @param[in] ring 描く円の設定。
/// @param[in] viewportMin ビューポートの左上スクリーン座標。
/// @param[in] viewportSize ビューポートの寸法。
/// @param[in] camera 投影に使うカメラ。
void DrawTerrainBrushRing(const TerrainBrushRing& ring, const ImVec2& viewportMin, const ImVec2& viewportSize,
    const renderer::Camera& camera);

} // namespace fbzz::editor
