/// @file    AudioControlOperatorsInternal.hpp
/// @brief   AudioSource の再生制御 Operator の登録関数。Op 層の内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

namespace fbzz::editor {

class OperatorRegistry;

/// @brief audio.control を登録する。
/// @param[in,out] registry 登録先のレジストリー。
/// @note RegisterEffectOperators が呼ぶ。AI バスの対応表も、登録簿が結線されていない文脈で同じ関数を使う。
void RegisterAudioControlOperators(OperatorRegistry& registry);

} // namespace fbzz::editor
