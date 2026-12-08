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
    /// @brief ハンドルを持たない直接登録として制約を所有する。窓の外でも同期で消えない。
    /// @param[in] constraint 登録する制約。所有権を受け取る。
    void Add(std::unique_ptr<Constraint> constraint);
    /// @brief Scene 同期で申告された制約を登録し、今回の同期で維持する印を付ける。
    /// @param[in] previousHandle 前回の同期で受け取ったハンドル。世代が合い、今回まだ申告されていなければスロットを再利用する。
    /// @param[in] constraint 登録する制約。所有権を受け取る。nullptr なら何もしない。
    /// @return 登録先のハンドル。constraint が nullptr なら空のハンドル。
    ConstraintHandle Sync(ConstraintHandle previousHandle, std::unique_ptr<Constraint> constraint);
    /// @brief 制約を作り直さずに、今回の同期でも維持する印を付ける。
    /// @param[in] handle 維持したい制約のハンドル。
    /// @return ハンドルが有効で印を付けられたら true。
    bool Keep(ConstraintHandle handle);
    /// @param[in] handle 探す制約のハンドル。
    /// @return 世代が一致する制約。無ければ nullptr。
    Constraint* Find(ConstraintHandle handle) const;
    /// @brief ハンドルの制約を外し、スロットの世代を進めて古いハンドルを無効にする。
    /// @param[in] handle 外す制約のハンドル。
    /// @return 外せたら true。ハンドルが無効なら false。
    bool Remove(ConstraintHandle handle);
    /// @brief Scene 同期を始める。すべてのスロットの維持印を外す。
    void BeginSceneSync();
    /// @brief Scene 同期を終え、維持印の無い制約を外して有効ビューを作り直す。
    /// @return 1 つでも外したら true。
    bool EndSceneSync();
    /// @brief 片方の剛体の寿命が尽きた制約を外す。
    /// @return 1 つでも外したら true。
    bool RetireExpired();
    /// @return 解決に使う有効な制約の非所有ビュー。
    const std::vector<Constraint*>& Active() const { return m_activeConstraints; }

private:
    /// @brief 直接登録分とスロット分から有効ビューを作り直す。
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

} // namespace fbzz::physics
