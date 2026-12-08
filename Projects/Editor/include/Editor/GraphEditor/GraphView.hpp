/// @file    GraphView.hpp
/// @brief   ノードグラフの「見た目の記述」— ツールが毎フレーム組み立ててキャンバスへ渡す。
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note Animation (ステートマシン) / VFX (DAG) / BehaviorTree (木) はデータ構造が根本的に違い、共通の抽象モデルにすると和集合になってどのツールにも使いにくい型ができる。ImGui と同じイミディエイトモードとし、キャンバスは描画と入力の解釈だけを担いデータは所有しない (ノード数は実用上 200 未満で毎フレーム構築のコストは問題にならない)。
#pragma once
#include <imgui.h>

#include <functional>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::editor {

/// ImNodesに依存しないピン形状。共通ビューをツール層・アセット層でも組み立てられるようにする。
enum class GraphPinShape {
    Circle,
    CircleFilled,
    Triangle,
    TriangleFilled,
    Quad,
    QuadFilled,
};

/// リンクの線種。描画実装はキャンバスが担当し、ツールは意味に応じた見た目だけを選ぶ。
enum class GraphLinkPattern {
    Solid,
    Dashed,
    Dotted,
};

/// ピン 1 本。id はツールが決める任意の整数で、キャンバスは中身を解釈しない。
struct GraphPinView {
    int         id    = 0; ///< ピンの ID。ノードの ID 空間とは別に一意にする。
    std::string label;              ///< 空なら描かない
    ImU32       color = 0;          ///< 0 なら既定色
    ImU32       hoveredColor = 0;   ///< 0 なら color を使用
    GraphPinShape shape = GraphPinShape::CircleFilled; ///< ピンの形状。
};

struct GraphNodeView {
    int    id       = 0; ///< ノードの ID。
    ImVec2 position = {};           ///< 論理座標 (ズーム倍率を掛ける前)

    std::string title; ///< タイトル帯に描く文字列。

    /// 色の使い分け規約 (VFXGraphCanvas.cpp:933-946 の方針を全ツールへ広げる):
    ///   タイトル帯 = 静的な状態 (ノード種別 / 未接続 / エラー / 検索ヒット)
    ///   背景       = 実行中の状態 (Running / アクティブ)
    ///   枠線       = 選択・強調
    /// @note 3 種類の情報を同じ面へ詰めると、どれか 1 つが変わった瞬間に他の情報 (エラーか実行中か) が判別できなくなるため面を分ける。
    ImU32 titleColor      = 0;
    ImU32 titleTextColor  = 0;       ///< 0 なら ImGui の既定文字色
    ImU32 backgroundColor = 0; ///< 背景色。0 なら既定色。
    ImU32 outlineColor    = 0; ///< 枠線の色。0 なら既定色。
    float outlineThickness = 0.0f;  ///< 0 なら既定

    /// 文字倍率はキャンバスの fontScale と乗算される。0 以下・非有限値は 1.0 として扱う。
    /// @note ノード名は見出し、ピンは接続先、本文は補助情報であり、同じサイズに固定すると構造と詳細情報の優先順位を変えられないため 3 領域を分ける。
    float titleFontScale = 1.0f;
    float pinFontScale   = 1.0f; ///< ピンのラベルの文字倍率。
    float bodyFontScale  = 1.0f; ///< 本文の文字倍率。

    /// ノード本体の最小幅 [論理px] (ズーム前)。0 なら中身なりの幅になる。
    /// @note ImNodes のノード幅は中身の ImGui アイテム最大幅でしか決まらず、文字数の少ないノードが極端に細くなり図の印象が文字数で決まってしまう。ズーム倍率を知るキャンバスが一括で吸収する。
    float minWidth = 0.0f;

    std::vector<GraphPinView> inputs; ///< 入力ピンの一覧。
    std::vector<GraphPinView> outputs; ///< 出力ピンの一覧。

    /// 標準ピンを使わず、drawBody から属性を組み立てる特殊ノード向け。
    /// @note VFX の Entry/Reroute は通常の In/Out と異なり、共通キャンバスが無条件にピンを追加すると同じ属性が二重登録されるため。
    bool drawDefaultInputs  = true;
    bool drawDefaultOutputs = true; ///< false なら標準の出力ピンを描かない。

    /// false の場合、drawBody は BeginStaticAttribute の外で呼ばれる。
    /// @note ImNodes 属性を自前で配置するノードでも、共通キャンバスのノード境界とツール固有の描画責務を分離できるようにする。
    bool drawBodyInStaticAttribute = true;

    /// タイトル帯の中身をツール固有UIへ差し替える。空なら title を描く。
    /// @note VFX の有効/無効チェックや Animation の状態バッジを、共通キャンバスの BeginNodeTitleBar 境界を壊さずに保持するため。
    std::function<void()> drawTitle;

    /// ImNodes::BeginNode / EndNode の間で呼ばれる。ツールがノード本体を描く。
    /// @note BeginNode / EndNode の間でしか描けないためこの 1 点だけ std::function でツールへ制御を渡す。キャプチャは this とノード ID 程度で SBO 内に収まりヒープ確保は起きない。
    std::function<void()> drawBody;

    std::string tooltip;            ///< ホバー時。空なら出さない

    /// 実行の進捗 [0,1]。負なら描かない。ノード下端へ細い帯として重ねる。
    /// @note backgroundColor は「今どこが動いているか」は表せても「あとどれくらいで終わるか」は表せない。VFX の残り時間・Animation の遷移進捗・BehaviorTree の Running 継続時間は同じ形の情報なので、drawBody でツールごとに自作させず別面にする。
    float progress = -1.0f;
    ImU32 progressColor = 0;        ///< 0 なら既定色
};

struct GraphLinkView {
    int   id      = 0; ///< リンクの ID。
    int   fromPin = 0; ///< 始点 (出力) ピンの ID。
    int   toPin   = 0; ///< 終点 (入力) ピンの ID。
    ImU32 color   = 0;              ///< 0 なら既定色
    ImU32 hoveredColor = 0;         ///< 0 なら既定色
    ImU32 selectedColor = 0;        ///< 0 なら既定色
    GraphLinkPattern pattern = GraphLinkPattern::Solid; ///< 線の描き方。

    /// 0 未満ならキャンバスの既定値を使う。単位は太さ・矢印・ホバー距離がpx。
    float thickness = -1.0f;
    float curveStrength = -1.0f; ///< ベジェの曲がり具合。負なら既定値。
    float curveMaxTangent = -1.0f; ///< ベジェ接線の最大長 [px]。負なら既定値。
    float lineSegmentsPerLength = -1.0f; ///< 線を分割する密度 (長さ当たりの分割数)。負なら既定値。
    float arrowSize = -1.0f;        ///< 0 なら矢印を無効化
    float arrowPosition = -1.0f;    ///< 0.1〜1.0
    float hoverDistance = -1.0f; ///< ホバーとみなす線からの距離 [px]。負なら既定値。

    /// 実行の進捗 [0,1]。負なら描かない。リンク上を進む点として重ねる。
    /// @note ImNodes はリンクのベジェ制御点を公開しないため、始点ノードの右端中央と終点ノードの左端中央を結ぶ直線上で近似する。曲線から少しずれるが「どこまで進んだか」を読むには十分。
    float progress = -1.0f;
    ImU32 progressColor = 0; ///< 進捗の点の色。0 なら既定色。
};

/// 注釈枠 (VFX の Group 相当)。使わないツールは空のままでよい。
struct GraphGroupView {
    int         id  = 0; ///< グループの ID。
    ImVec2      min = {};           ///< 論理座標
    ImVec2      max = {}; ///< 右下の論理座標。
    std::string title; ///< タイトル帯に描く文字列。
    ImU32       color = 0; ///< グループの基調色。0 なら既定色。
    bool        selected = false; ///< 選択中なら true。
    float       rounding = 6.0f; ///< 角の丸め半径 [論理 px]。
    float       borderThickness = 1.5f; ///< 枠線の太さ [論理 px]。
    float       titleHeight = 22.0f; ///< タイトル帯の高さ [論理 px]。
    float       fillAlpha = 0.16f; ///< 塗りの不透明度 (0..1)。
    float       borderAlpha = 0.78f; ///< 枠線の不透明度 (0..1)。
    ImU32       titleTextColor = IM_COL32(240, 244, 250, 255); ///< タイトル文字の色。
};

struct GraphView {
    std::vector<GraphNodeView>  nodes; ///< 描くノード。
    std::vector<GraphLinkView>  links; ///< 描くリンク。
    std::vector<GraphGroupView> groups; ///< 描く注釈枠。
    /// EndNodeEditor 後に描くツール固有オーバーレイ (選択枠・実行リング等)。
    /// ImNodes の座標問い合わせが必要な描画を共通キャンバスの外へ漏らさない。
    std::function<void()> drawOverlay;

    /// 接続ドラッグ中に「このピンへ繋げてよいか」を答える。空なら全ピンが等価。
    /// @note 判定はツールが持ったままで、キャンバスは見た目にしか使わない。ピンを減光するには BeginNodeEditor〜EndNodeEditor 内で色を積む必要がありツール側では書けないため、この口を用意した。
    /// @note 掴んだ最初の 1 フレームは fromPin が未確定なので、減光は次フレームから効く (ImNodes::IsLinkStarted は EndNodeEditor の後でしか取れないため)。
    std::function<bool(int fromPin, int toPin)> linkDragFilter;
};

/// ピン ID → ノード ID の逆引き表を view から作る。
/// @note GraphView の各ピンは既にノードの中にあるため、逆引きは view だけで決まる。表を作れば、ピン ID の規約 (GraphIds の偶奇など) はツールが任意に選べる。
[[nodiscard]] std::unordered_map<int, int> BuildPinOwnerMap(const GraphView& view);

/// @note AnimationGraphPanel は「ピン ID の偶奇」、VFXGraphCanvas は OutputPinId(node.id) の総当りとツール固有の都合で解決しており、キャンバスが規約を決めると片方が不自然になるため強制しない (受け取った ID をそのまま ImNodes へ渡し、そのまま返す)。
/// GraphInteraction はピン ID しか返さないため、単純な規約で済むツール向けに逆引きをここへ用意する。
namespace GraphIds {

/// ノード ID は 1 以上とし、ImNodes の int ID 空間を超える値は無効にする。
/// @note 2 倍してピン ID を作るため、無検証だと大きなノード ID が符号反転して別ノードのピンと衝突する。無効値は 0 へ畳み込む。
inline constexpr int MAX_NODE_ID = (std::numeric_limits<int>::max() - 2) / 2;

/// @brief ノード ID がピン ID へ変換できる有効な値かを返す。
/// @param[in] nodeId 判定するノード ID。
[[nodiscard]] constexpr bool IsValidNodeId(int nodeId)
{
    return nodeId > 0 && nodeId <= MAX_NODE_ID;
}

/// @brief ノードの入力ピン ID (奇数) を返す。
/// @param[in] nodeId ノード ID。
/// @return 無効なノード ID なら 0。
[[nodiscard]] constexpr int InputPin(int nodeId)
{
    // 奇数
    return IsValidNodeId(nodeId) ? nodeId * 2 + 1 : 0;
}

/// @brief ノードの出力ピン ID (偶数) を返す。
/// @param[in] nodeId ノード ID。
/// @return 無効なノード ID なら 0。
[[nodiscard]] constexpr int OutputPin(int nodeId)
{
    // 偶数
    return IsValidNodeId(nodeId) ? nodeId * 2 + 2 : 0;
}

/// @brief ピン ID が出力ピン (偶数) かを返す。
/// @param[in] pinId 判定するピン ID。
[[nodiscard]] constexpr bool IsOutputPin(int pinId)
{
    return pinId >= 2 && (pinId % 2) == 0;
}

/// @brief ピン ID が入力ピン (奇数) かを返す。
/// @param[in] pinId 判定するピン ID。
[[nodiscard]] constexpr bool IsInputPin(int pinId)
{
    return pinId >= 3 && (pinId % 2) != 0;
}

/// @brief ピン ID から所属するノード ID を求める。
/// @param[in] pinId ピン ID。
[[nodiscard]] constexpr int NodeOfPin(int pinId)
{
    if (IsOutputPin(pinId)) {
        return (pinId - 2) / 2;
    }
    if (IsInputPin(pinId)) {
        return (pinId - 1) / 2;
    }
    return 0;
}

} // namespace GraphIds

} // namespace fbzz::editor
