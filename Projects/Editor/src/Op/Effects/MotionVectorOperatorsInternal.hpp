/// @file    MotionVectorOperatorsInternal.hpp
/// @brief   Flipbook のモーションベクター生成 Operator の登録関数。Op 層の内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

namespace fbzz::editor {

class OperatorRegistry;

/// @brief vfx.generate_motion_vectors を登録する。
/// @param[in,out] registry 登録先のレジストリー。
/// @note RegisterFlipbookBakeOperators が呼ぶ。AI バスの対応表も、登録簿が結線されていない文脈で同じ関数を使う。
void RegisterMotionVectorOperators(OperatorRegistry& registry);

} // namespace fbzz::editor
