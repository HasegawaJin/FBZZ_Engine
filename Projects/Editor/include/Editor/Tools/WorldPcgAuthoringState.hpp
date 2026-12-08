/// @file    WorldPcgAuthoringState.hpp
/// @brief   World PCG の Undo 履歴が参照するトークン表とキャッシュの持ち主。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Scene/World/WorldCell.hpp>
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <utility>

namespace fbzz::editor {

namespace world_pcg_profile_draft {

/// @brief 生成ノードの同一性を Undo 履歴の間で共有するトークン。エンティティが作り直されても履歴が同じノードを指せる。
struct NodeIdentity {
    scene::EntityID entity{}; ///< 現在このトークンが指すエンティティ。
};

} // namespace world_pcg_profile_draft

namespace world_pcg_authoring {

/// @brief ディスク上の配置アセットの読み取り結果。複数の未保存ストロークが同じ保存済み基準を共有する。
struct PersistedPlacement {
    asset::MeshInstancesAsset asset; ///< ディスクから読んだ配置アセット。
    std::string bytes;               ///< 読んだ時点のファイルのバイト列。
};

/// @brief 配置スナップショット 1 つぶんの XZ 範囲のキャッシュ。revision が変わったら作り直す。
struct PlacementBoundsEntry {
    std::weak_ptr<const renderer::InstanceSetData> snapshot; ///< 範囲を計算したスナップショット。
    uint64_t revision = 0;                                   ///< 計算時点のスナップショットの revision。
    std::optional<scene::WorldCellBounds> bounds;            ///< 有効な配置行の XZ 範囲。行が無ければ空。
};

/// @brief コンポーネントの寿命番号から Undo 用トークンを引く表。
struct LifetimeTokenTable {
    std::unordered_map<uint64_t, std::weak_ptr<uint64_t>> tokens; ///< 寿命番号 → 履歴が持つ共有トークン。
    std::size_t nextPrune = 256;                                  ///< 期限切れを掃除する大きさのしきい値。
};

} // namespace world_pcg_authoring

/// @brief World PCG の編集が使うトークン表とキャッシュを束ねた持ち主。
/// @note トークン表は weak_ptr で履歴コマンドが持つトークンを引き当てる。履歴 (UndoStack) と同じ寿命を持つ EditorContext が所有するので、Editor を作り直せば表も消え、別の Editor 同士でトークンを取り違えない。
/// @note EditorContext::worldPcgAuthoring に遅延生成される。
struct WorldPcgAuthoringState {
    /// @note 配置スナップショット (ポインタ) → XZ 範囲。地形編集のたびに全行を走査し直さないためのキャッシュ。
    std::unordered_map<const renderer::InstanceSetData*, world_pcg_authoring::PlacementBoundsEntry> placementBounds;
    /// @note 配置アセットのパス → 保存済み基準。AssetDirtyRegistry の破棄世代が変わったら捨てる。
    std::unordered_map<std::string, std::weak_ptr<world_pcg_authoring::PersistedPlacement>> persistedPlacements;
    std::optional<uint64_t> persistedEpoch; ///< persistedPlacements を作った時点の破棄世代。未使用のうちは空。
    /// @note (シーン世代, ノード ID) → ノード同一性トークン。
    std::map<std::pair<uint64_t, std::string>, std::weak_ptr<world_pcg_profile_draft::NodeIdentity>> nodeTokens;
    std::size_t nodeTokensNextPrune = 256; ///< nodeTokens の期限切れを掃除するしきい値。
    std::unordered_map<std::type_index, world_pcg_authoring::LifetimeTokenTable> lifetimeTokens; ///< コンポーネント型ごとの寿命トークン表。

    /// @brief コンポーネント型 T の寿命トークン表を返す。無ければ作る。
    template<typename T>
    [[nodiscard]] world_pcg_authoring::LifetimeTokenTable& LifetimeTokens()
    {
        return lifetimeTokens[std::type_index(typeid(T))];
    }
};

} // namespace fbzz::editor
