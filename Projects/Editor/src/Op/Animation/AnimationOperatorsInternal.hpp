/// @file    AnimationOperatorsInternal.hpp
/// @brief   Animator 編集の Operator 群の登録関数。RegisterAnimationOperators が呼ぶ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 公開ヘッダー (Editor/Op/OperatorGroups.hpp) へ足さないための、この領域の内側だけの宣言。
#pragma once

namespace fbzz::editor {

class OperatorRegistry;

/// @brief ステートマシン (パラメーター・ステート・Motion・遷移・条件) を編集する 11 個の Operator を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterAnimatorGraphOperators(OperatorRegistry& registry);

/// @brief レイヤーと Slot を編集する 5 個の Operator を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterAnimatorLayerOperators(OperatorRegistry& registry);

/// @brief Animator の再生制御とパラメーター設定の Operator を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterAnimatorDriveOperators(OperatorRegistry& registry);

/// @brief Avatar Mask (.mask) を書く Operator を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterAvatarMaskWriteOperator(OperatorRegistry& registry);

} // namespace fbzz::editor
