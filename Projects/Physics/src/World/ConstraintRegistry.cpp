/// @file    ConstraintRegistry.cpp
/// @brief   制約の所有、世代付き登録、実行用ビュー。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include <Physics/World/ConstraintRegistry.hpp>
#include "RegistrationSlots.hpp"
#include <utility>

namespace fbzz::physics {

using registration_detail::AcquireVacantSlot;
using registration_detail::FindSlotWithGeneration;
using registration_detail::MakeRegistrationHandle;
using registration_detail::NextRegistrationGeneration;

void ConstraintRegistry::Add(std::unique_ptr<Constraint> constraint)
{
    m_ownedConstraints.push_back(std::move(constraint));
    RebuildActiveView();
}

ConstraintHandle ConstraintRegistry::Sync(ConstraintHandle previousHandle, std::unique_ptr<Constraint> constraint)
{
    if (!constraint) {
        return {};
    }

    const auto updateConstraintSlot = [this, &constraint](ConstraintSlot& constraintSlot) {
        constraintSlot.constraint = std::move(constraint);
        constraintSlot.touched = true;
        RebuildActiveView();
    };

    if (ConstraintSlot* matchingSlot = FindSlotWithGeneration(m_constraintPool, previousHandle);
        matchingSlot && !matchingSlot->touched) {
        updateConstraintSlot(*matchingSlot);
        return previousHandle;
    }

    const size_t vacantSlotIndex = AcquireVacantSlot(m_constraintPool, [](const ConstraintSlot& constraintSlot) {
        return !constraintSlot.constraint && !constraintSlot.touched;
    });
    ConstraintSlot& constraintSlot = m_constraintPool[vacantSlotIndex];
    updateConstraintSlot(constraintSlot);
    return MakeRegistrationHandle<ConstraintHandle>(vacantSlotIndex, constraintSlot.generation);
}

bool ConstraintRegistry::Keep(ConstraintHandle handle)
{
    ConstraintSlot* constraintSlot = FindSlotWithGeneration(m_constraintPool, handle);
    if (!constraintSlot || !constraintSlot->constraint) {
        return false;
    }
    constraintSlot->touched = true;
    return true;
}

Constraint* ConstraintRegistry::Find(ConstraintHandle handle) const
{
    const ConstraintSlot* constraintSlot = FindSlotWithGeneration(m_constraintPool, handle);
    return constraintSlot ? constraintSlot->constraint.get() : nullptr;
}

bool ConstraintRegistry::Remove(ConstraintHandle handle)
{
    ConstraintSlot* constraintSlot = FindSlotWithGeneration(m_constraintPool, handle);
    if (!constraintSlot || !constraintSlot->constraint) {
        return false;
    }
    constraintSlot->constraint.reset();
    constraintSlot->touched = false;
    constraintSlot->generation = NextRegistrationGeneration(constraintSlot->generation);
    RebuildActiveView();
    return true;
}

void ConstraintRegistry::RebuildActiveView()
{
    m_activeConstraints.clear();
    m_activeConstraints.reserve(m_ownedConstraints.size() + m_constraintPool.size());
    for (const auto& constraint : m_ownedConstraints) {
        if (constraint) {
            m_activeConstraints.push_back(constraint.get());
        }
    }
    for (const ConstraintSlot& constraintSlot : m_constraintPool) {
        if (constraintSlot.constraint) {
            m_activeConstraints.push_back(constraintSlot.constraint.get());
        }
    }
}

void ConstraintRegistry::BeginSceneSync()
{
    for (auto& slot : m_constraintPool) {
        slot.touched = false;
    }
}

bool ConstraintRegistry::EndSceneSync()
{
    bool removed = false;
    for (ConstraintSlot& constraintSlot : m_constraintPool) {
        if (constraintSlot.touched || !constraintSlot.constraint) {
            continue;
        }
        constraintSlot.constraint.reset();
        constraintSlot.generation = NextRegistrationGeneration(constraintSlot.generation);
        removed = true;
    }

    RebuildActiveView();
    return removed;
}

bool ConstraintRegistry::RetireExpired()
{
    bool constraintsRetired = std::erase_if(m_ownedConstraints, [](const auto& constraint) {
        return constraint && !constraint->HasLiveBodies();
    }) != 0;
    for (ConstraintSlot& constraintSlot : m_constraintPool) {
        if (!constraintSlot.constraint || constraintSlot.constraint->HasLiveBodies()) {
            continue;
        }
        constraintSlot.constraint.reset();
        constraintSlot.generation = NextRegistrationGeneration(constraintSlot.generation);
        constraintsRetired = true;
    }
    if (constraintsRetired) {
        RebuildActiveView();
    }
    return constraintsRetired;
}

} /// @note namespace fbzz::physics
