/// @file    TerrainStrokeRecorder.hpp
/// @brief   ブラシのストロークで触れた地形の変更前を記録し、確定時に 1 つの Undo へまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 複数地形にまたがるストロークは全対象の寿命を確認してから一括で復元する。シーンが変わったストロークは記録しない。
/// @see Docs/design/terrain-layers.md
#pragma once
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::editor {

struct EditorContext;
struct TerrainHistorySnapshot;

/// @brief 1 本のストロークが触れた地形の変更前スナップショットと、確定時の Undo 登録を持つ。
class TerrainStrokeRecorder {
public:
    /// @brief 変更範囲を分けて記録する配列の種類。
    enum class Channel { HEIGHT, SPLAT, HOLES, COUNT };

    /// @brief 1 行ぶんの編集範囲。minX > maxX なら未編集。
    struct Row {
        int minX = 0;  ///< 編集した最小の X 添字。
        int maxX = -1; ///< 編集した最大の X 添字。
    };

    /// @brief ストロークで初めて触れた地形の変更前と、その後に編集した範囲。
    struct Snapshot {
        std::string instanceId;                                  ///< 地形 GO の GUID。
        /// @note このストロークで初めて触れた時点の地形。Undo で戻す値を確定まで保持する。
        std::shared_ptr<const TerrainHistorySnapshot> before;
        std::uint64_t lifetime = 0;                              ///< 取得時の TerrainComponent の寿命番号。
        scene::EntityID entity;                                  ///< 取得時の地形 GO の ID。
        scene::TerrainHeightRegion edited;                       ///< 全チャンネルを合わせた編集範囲。
        scene::TerrainHeightRegion heightRegion;                 ///< 高さの編集範囲。
        scene::TerrainHeightRegion splatRegion;                  ///< 塗りの編集範囲。
        scene::TerrainHeightRegion holeRegion;                   ///< 穴の編集範囲。
        bool fullPcgBounds = false;                              ///< 取得時に配列が不正で、PCG の更新範囲を全域にするか。
        /// @note 高さ・塗り・穴ごとに各行の編集範囲を記録し、斜めに描いたときも囲み矩形の空白を調べずに済む。
        std::array<std::vector<Row>, static_cast<std::size_t>(Channel::COUNT)> rows;

        /// @brief 編集した矩形を全体と指定チャンネルの範囲・行ごとの範囲へ加える。空の矩形は無視する。
        /// @param[in] region 編集した矩形。
        /// @param[in] channel 編集したチャンネル。
        void Include(const scene::TerrainHeightRegion& region, Channel channel);
    };

    /// @brief 描画シーンの世代が変わっていたら記録をすべて捨てる。
    /// @param[in] generation 現在の描画シーンの世代。
    /// @return 世代が変わって捨てたとき true。
    bool SyncSceneGeneration(std::uint64_t generation);

    /// @brief ストロークで初めて触れる地形の変更前を取っておく。2 回目以降は同じ記録を返す。
    /// @param[in,out] go 変更前を取る地形の GameObject。
    /// @param[in] terrain 変更前を取る地形コンポーネント。
    /// @return その地形の変更前の記録。
    Snapshot& CaptureBefore(scene::GameObject& go, const scene::TerrainComponent& terrain);

    /// @brief 記録中の変更前を捨てる。ストロークの有効状態は変えない。
    void ClearSnapshots();

    /// @brief ストロークが始まっていなければ始める。記録を空にして適用回数を 0 に戻す。
    void BeginIfIdle();

    /// @return ストロークが進行中か。
    [[nodiscard]] bool IsActive() const { return m_active; }

    /// @return このストローク内で何回目の適用か。侵食の乱数を回ごとに変えるために使う。
    [[nodiscard]] std::uint32_t Step() const { return m_step; }

    /// @brief 適用回数を 1 つ進める。
    void AdvanceStep() { ++m_step; }

    /// @brief ストロークを確定し、触れた地形を 1 つの Undo にまとめる。
    /// @param[in,out] context Undo スタックとシーンを持つエディタ文脈。
    /// @param[in] undoLabel Undo 履歴に出す名前。
    /// @param[in] rebuildCollider 形が変わる操作 (Sculpt / Ramp / Hole) なら true。
    void Commit(EditorContext& context, const char* undoLabel, bool rebuildCollider);

private:
    std::vector<Snapshot> m_snapshots;                                                   ///< 触れた地形の変更前。触れた順。
    std::unordered_map<std::string, std::size_t> m_indices;                              ///< 地形 GUID から m_snapshots の添字を引く表。
    std::unordered_map<std::string, std::weak_ptr<const TerrainHistorySnapshot>> m_baselines; ///< 地形ごとの直近の確定結果。次のストロークで共有ブロックを再利用する。
    std::uint64_t m_sceneGeneration = 0;                                                 ///< 記録を取った描画シーンの世代。
    bool          m_active = false;                                                      ///< ストロークが進行中か。
    std::uint32_t m_step = 0;                                                            ///< 侵食の乱数をストローク内の適用回ごとに変える。
};

} // namespace fbzz::editor
