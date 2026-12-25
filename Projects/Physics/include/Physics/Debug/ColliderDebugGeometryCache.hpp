/// @file    ColliderDebugGeometryCache.hpp
/// @brief   視点と形が変わらない間、当たり判定の線を使い回す。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Debug/ColliderDebugGeometry.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>

namespace fbzz::physics
{
    /// @brief 三角形メッシュと地形の線を、前のフレームから使い回す。
    /// @note この 2 つは 1 個で 2 万本近い線を選び直すため、止まっている画面でも毎フレーム数 ms かかる。
    /// @note 箱や球は線が少なく、覚えておくより作り直す方が安いので対象にしない。
    class ColliderDebugGeometryCache
    {
    public:
        /// @brief この形が使い回しの対象か。
        [[nodiscard]] FBZZ_PHYSICS_API static bool Handles(const Collider& collider);

        /// @brief 線を返す。前と同じ形・同じ視点なら、前に作った物を返す。
        /// @param[in] collider ワールド姿勢を反映済みのコライダー。Handles が true を返す形であること。
        /// @param[in] view カメラの位置と、格子を出す範囲。
        /// @return この物が持つ線。次に同じコライダーで Get を呼ぶか、EndFrame を呼ぶまで有効。
        [[nodiscard]] FBZZ_PHYSICS_API const ColliderDebugGeometry& Get(const Collider& collider, const ColliderDebugView& view);

        /// @brief このフレームで使わなかった線を捨てる。描き終えた後に 1 回呼ぶ。
        FBZZ_PHYSICS_API void EndFrame();

        /// @return 覚えている形の数。
        [[nodiscard]] std::size_t Size() const { return m_entries.size(); }

    private:
        struct Entry
        {
            std::weak_ptr<const void> lifetime; ///< 形の寿命。同じアドレスに作られた別の形と取り違えないために調べる。
            uint64_t shapeRevision = 0; ///< 線を作ったときの、形の版。
            ColliderDebugView view; ///< 線を作ったときの視点。frustum は空にし、中身を下に写す。
            bool hasFrustum = false; ///< 視錐台で絞って作ったか。
            math::Frustum frustum; ///< 線を作ったときの視錐台。
            ColliderDebugGeometry geometry; ///< 作った線。
            bool used = false; ///< このフレームで使ったか。
        };

        std::unordered_map<const Collider*, Entry> m_entries; ///< 形ごとに覚えた線。
    };

} // namespace fbzz::physics
