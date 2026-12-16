/// @file    RenderObjectStorage.hpp
/// @brief   物体の姿勢列の置き場。抽出中は直接所有し、複数ビューへ公開した後は不変の列を共有する。
/// @author  Hasegawa Jin
/// @date    2026-11-23
#pragma once
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <memory>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 抽出中は姿勢列を直接所有し、複数ビューへ公開するときだけ同じ不変の列を参照する。
class RenderObjectStorage {
public:
    /// @brief 現在有効な姿勢列 (共有中なら共有の列) を読む。
    [[nodiscard]] const std::vector<RenderObject>& Read() const { return m_shared ? *m_shared : m_local; }
    /// @brief 複数ビューで共有する不変の列を参照しているか。
    [[nodiscard]] bool IsShared() const { return static_cast<bool>(m_shared); }

    /// @brief 書き込める姿勢列を返す。共有中なら、このビューの姿勢だけを複製してから返す。
    std::vector<RenderObject>& EditObjects()
    {
        if (m_shared) {
            m_local = *m_shared;
            m_shared.reset();
        }
        return m_local;
    }
    /// @brief 共有の不変の列の参照へ切り替える。直前の所有値は捨てる。
    /// @param[in] objects 参照する姿勢列。公開後は書き換えないこと。
    void UseShared(std::shared_ptr<const std::vector<RenderObject>> objects)
    {
        m_local = {};
        m_shared = std::move(objects);
    }

private:
    std::vector<RenderObject> m_local; ///< 抽出中に直接所有する姿勢列。
    std::shared_ptr<const std::vector<RenderObject>> m_shared; ///< 複数ビューへ公開した不変の列。設定中は m_local より優先して読む。
};

}
