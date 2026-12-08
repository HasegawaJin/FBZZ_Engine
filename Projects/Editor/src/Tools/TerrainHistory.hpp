/// @file    TerrainHistory.hpp
/// @brief   検証つきの Undo / Redo が共有する、作った地形のスナップショット。
/// @author  Hasegawa Jin
/// @date    2026-11-14
#pragma once

#include "TerrainAuthoring.hpp"
#include <algorithm>
#include <cstring>
#include <memory>
#include <type_traits>

namespace fbzz::editor {

template<typename T>
struct TerrainHistoryBlocks {
    static constexpr std::size_t BLOCK_SIZE = 64 * 1024 / sizeof(T); ///< 1 ブロックあたりの要素数。64 KiB に収まる数。
    using Block = std::vector<T>;

    std::size_t size = 0; ///< 全体の要素数。
    std::vector<std::shared_ptr<const Block>> blocks; ///< 要素を固定サイズに分けたブロック。変更の無いブロックは前の状態と共有する。

    /// @note 基準は保存領域の重複を省くだけ。リビジョンが変わっていなくても、直接の書き込みは比較する。
    void Capture(std::span<const T> values, const TerrainHistoryBlocks* baseline, const TerrainHistoryBlocks* other)
    {
        size = values.size();
        blocks.reserve((size + BLOCK_SIZE - 1) / BLOCK_SIZE);
        for (std::size_t offset = 0; offset < size; offset += BLOCK_SIZE) {
            const auto section = values.subspan(offset, (std::min)(BLOCK_SIZE, size - offset));
            const auto index = blocks.size();
            const auto blockAt = [index](const TerrainHistoryBlocks* state) {
                return state && index < state->blocks.size() ? state->blocks[index] : nullptr;
            };
            const auto matches = [section](const std::shared_ptr<const Block>& block) {
                return block && section.size() == block->size()
                    && std::memcmp(section.data(), block->data(), section.size_bytes()) == 0;
            };
            auto block = blockAt(baseline);
            if (!matches(block)) {
                auto alternate = blockAt(other);
                if (alternate == block || !matches(alternate)) {
                    alternate = std::make_shared<Block>(section.begin(), section.end());
                }
                block = std::move(alternate);
            }
            blocks.push_back(std::move(block));
        }
    }

    /// @brief 保持した内容が、渡された配列と一致するか。
    /// @param[in] values 比べる配列。
    /// @return 要素数と全要素が一致したら true。float は TerrainAuthoringHeightsEqual で比べる。
    [[nodiscard]] bool Matches(std::span<const T> values) const
    {
        if (values.size() != size) {
            return false;
        }
        std::size_t offset = 0;
        for (const auto& block : blocks) {
            const auto section = values.subspan(offset, block->size());
            if constexpr (std::is_same_v<T, float>) {
                if (!TerrainAuthoringHeightsEqual(section, *block)) {
                    return false;
                }
            } else if (std::memcmp(section.data(), block->data(), section.size_bytes()) != 0) {
                return false;
            }
            offset += block->size();
        }
        return true;
    }

    /// @brief ブロックを 1 本の配列へ連結して取り出す。
    /// @return 全ブロックを順に連結した配列。
    [[nodiscard]] Block Materialize() const
    {
        Block values;
        values.reserve(size);
        for (const auto& block : blocks) {
            values.insert(values.end(), block->begin(), block->end());
        }
        return values;
    }

    [[nodiscard]] T At(std::size_t index) const { return (*blocks[index / BLOCK_SIZE])[index % BLOCK_SIZE]; }

    /// @pre 編集は有効な格子の番号の順に並んでいること。
    template<typename Edits, typename Value>
    void Apply(const Edits& edits, const Value& value)
    {
        std::shared_ptr<Block> changed;
        std::size_t changedIndex = blocks.size();
        for (const auto& edit : edits) {
            const auto index = edit.index / BLOCK_SIZE;
            if (index != changedIndex) {
                changedIndex = index;
                changed = std::make_shared<Block>(*blocks[index]);
                blocks[index] = changed;
            }
            (*changed)[edit.index % BLOCK_SIZE] = value(edit);
        }
    }
};

struct TerrainHistorySnapshot {
    scene::TerrainComponent metadata; ///< 地形の設定値。配列を除く。
    TerrainHistoryBlocks<float> heights; ///< 高さの配列。
    TerrainHistoryBlocks<std::uint8_t> indices, weights, holes; ///< スプラット層番号、重み、穴の配列。
    std::uint64_t lifetime; ///< 地形コンポーネントの寿命。

    /// @brief 地形の現在の状態を記録する。
    /// @param[in] source 記録する地形。
    /// @param[in] token 地形コンポーネントの寿命。
    /// @param[in] baseline 変更の無いブロックを共有する比較元。無ければ nullptr。
    /// @param[in] other baseline と並ぶ別の比較元。無ければ nullptr。
    TerrainHistorySnapshot(const scene::TerrainComponent& source, std::uint64_t token,
        const TerrainHistorySnapshot* baseline, const TerrainHistorySnapshot* other = nullptr);

    /// @brief 記録した状態が、現在の地形と一致するか。
    /// @param[in] current 比べる地形。
    /// @return 設定値と高さ・スプラット・穴の全配列が一致したら true。
    [[nodiscard]] bool Matches(const scene::TerrainComponent& current) const;
    /// @brief 記録した設定値と配列から、地形コンポーネントを復元する。
    /// @return 復元した地形コンポーネント。
    [[nodiscard]] scene::TerrainComponent Materialize() const;
};

} // namespace fbzz::editor
