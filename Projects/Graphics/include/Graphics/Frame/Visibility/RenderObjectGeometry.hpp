/// @file    RenderObjectGeometry.hpp
/// @brief   描画候補の姿勢と、その配列について検証した空間差分。
/// @author  Hasegawa Jin
/// @date    2026-11-23
#pragma once
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @note version は形状の公開版。baseVersion・シーン世代・件数が一致した場合だけ添字による差分を適用できる。
struct RenderSpatialUpdate {
    uint64_t version = 0;  ///< 形状の公開版。
    uint64_t baseVersion = 0;  ///< 差分の基準にした版。一致したときだけ差分を適用できる。
    size_t objectCount = 0;  ///< 公開時の物体数。
    bool fullReplacement = true;  ///< true なら差分でなく全件の置き換え。
    std::vector<uint32_t> changedObjectOrdinals;  ///< 変更があった物体の添字 (姿勢列内の番号)。
};

/// @note 差分の添字はこの姿勢列を指す。構成・順序・レンダラーの寿命が変われば全件を再公開する。
struct RenderObjectGeometry {
    std::vector<RenderObject> objects;  ///< 物体の姿勢列。
    std::optional<RenderSpatialUpdate> spatialUpdate;  ///< 空間索引への差分。無ければ全件を扱う。
};

/// @brief 抽出中は姿勢と差分を直接所有し、複数ビューへ公開するときだけ同じ不変値を参照する。
class RenderObjectStorage {
public:
    /// @brief 現在有効な姿勢と差分 (共有中なら共有値) を読む。
    [[nodiscard]] const RenderObjectGeometry& Read() const { return m_shared ? *m_shared : m_local; }
    /// @brief 複数ビューで共有する不変値を参照しているか。
    [[nodiscard]] bool IsShared() const { return static_cast<bool>(m_shared); }
    /// @brief 現在有効な空間差分を返す。
    /// @return 差分が無ければ nullptr。
    [[nodiscard]] const RenderSpatialUpdate* SpatialUpdate() const
    {
        const auto& update = Read().spatialUpdate;
        return update ? &*update : nullptr;
    }

    /// @note 書き込み前に以前の空間差分を失効させる。共有中なら、このビューの姿勢だけを複製する。
    std::vector<RenderObject>& EditObjects()
    {
        if (m_shared) {
            ReplaceObjects(m_shared->objects);
        }
        m_local.spatialUpdate.reset();
        return m_local.objects;
    }
    /// @brief 空間差分を設定する。共有中ならこのビューの姿勢を複製してから置き換える。
    /// @param[in] update 設定する差分。空なら差分なし。
    void SetSpatialUpdate(std::optional<RenderSpatialUpdate> update)
    {
        if (m_shared) {
            ReplaceObjects(m_shared->objects);
        }
        m_local.spatialUpdate = std::move(update);
    }
    /// @brief 姿勢列を丸ごと置き換え、差分を消して共有参照を外す。
    /// @param[in] objects 新しい姿勢列。
    void ReplaceObjects(std::vector<RenderObject> objects)
    {
        m_local = {std::move(objects), std::nullopt};
        m_shared.reset();
    }
    /// @brief 共有の不変値を参照へ切り替える。直前の所有値は捨てる。
    /// @param[in] geometry 参照する不変値。
    void UseShared(std::shared_ptr<const RenderObjectGeometry> geometry)
    {
        m_local = {};
        m_shared = std::move(geometry);
    }

private:
    RenderObjectGeometry m_local;  ///< 抽出中に直接所有する姿勢と差分。
    std::shared_ptr<const RenderObjectGeometry> m_shared;  ///< 複数ビューへ公開した不変値。設定中は m_local より優先して読む。
};

}
