/// @file    ConstraintRegistry.hpp
/// @brief   制約の所有、世代付き登録、実行用ビュー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Physics/Constraints/Constraint.hpp>
#include <Physics/World/BodyHandle.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace fbzz::physics {

/// @brief 直接登録した制約と、Scene 同期で申告された制約を 1 つの有効ビューにまとめて所有する。
class ConstraintRegistry {
public:
    void Add(std::unique_ptr<Constraint> constraint);
    ConstraintHandle Sync(ConstraintHandle previousHandle, std::unique_ptr<Constraint> constraint);
    bool Keep(ConstraintHandle handle);
    Constraint* Find(ConstraintHandle handle) const;
    bool Remove(ConstraintHandle handle);
    void BeginSceneSync();
    bool EndSceneSync();
    bool RetireExpired();
    const std::vector<Constraint*>& Active() const { return m_activeConstraints; }

private:
    void RebuildActiveView();
    struct ConstraintSlot {
        std::unique_ptr<Constraint> constraint; ///< このスロットに登録した拘束の単独所有ポインター。
        uint32_t generation = 1; ///< このスロットの再利用を区別する世代番号。
        bool touched = false; ///< 今回の Scene 同期で既存の登録を維持したかどうか。
    };
    std::vector<std::unique_ptr<Constraint>> m_ownedConstraints; ///< ハンドル同期を使わない直接登録の拘束を所有する配列。
    std::vector<Constraint*> m_activeConstraints; ///< 解決に使う有効な拘束の非所有ビュー。
    std::vector<ConstraintSlot> m_constraintPool; ///< Scene のハンドルで引く拘束の所有スロット配列。
};

} /// @note namespace fbzz::physics
