/// @file    AnimatorControllerToml.hpp
/// @brief   Scene と .animcontroller が共有するアニメーション状態の TOML 入出力。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once

#include <Engine/Asset/Animation/Controllers/AnimatorControllerDefinition.hpp>
#include <toml++/toml.hpp>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::asset::animator_toml {

/// @brief ブレンドツリーの 1 モーションを TOML テーブルへ書く。
/// @param[in] motion 書き出すモーション。
inline toml::table WriteMotion(const scene::BlendTreeMotion& motion)
{
    toml::table table;
    table.insert("threshold", static_cast<double>(motion.threshold));
    table.insert("posX", static_cast<double>(motion.posX));
    table.insert("posY", static_cast<double>(motion.posY));
    table.insert("sourcePath", motion.sourcePath);
    table.insert("clipName", motion.clipName);
    table.insert("clipIndex", static_cast<int64_t>(motion.clipIndex));
    table.insert("speed", static_cast<double>(motion.speed));
    table.insert("ikWeight", static_cast<double>(motion.ikWeight));
    return table;
}

/// @brief 遷移 1 件を TOML テーブルへ書く。
/// @param[in] transition 書き出す遷移。
inline toml::table WriteTransition(const scene::AnimationTransition& transition)
{
    toml::table table;
    table.insert("toStateName", transition.toStateName);
    table.insert("hasExitTime", transition.hasExitTime);
    table.insert("exitTime", static_cast<double>(transition.exitTime));
    table.insert("fixedDuration", transition.fixedDuration);
    table.insert("transitionDuration", static_cast<double>(transition.transitionDuration));
    if (transition.interruptActiveBlend) {
        table.insert("interruptActiveBlend", true);
    }
    toml::array conditions;
    for (const auto& condition : transition.conditions) {
        toml::table conditionTable;
        conditionTable.insert("paramName", condition.paramName);
        conditionTable.insert("op", static_cast<int64_t>(condition.op));
        conditionTable.insert("threshold", static_cast<double>(condition.threshold));
        conditions.push_back(std::move(conditionTable));
    }
    table.insert("conditions", std::move(conditions));
    return table;
}

/// @brief TOML テーブルからモーション 1 件を読む。足りないキーは既定値のまま。
/// @param[in] table 読み取る対象。
inline scene::BlendTreeMotion ReadMotion(const toml::table& table)
{
    scene::BlendTreeMotion motion;
    motion.threshold = static_cast<float>(table["threshold"].value_or(0.0));
    motion.posX = static_cast<float>(table["posX"].value_or(0.0));
    motion.posY = static_cast<float>(table["posY"].value_or(0.0));
    motion.sourcePath = table["sourcePath"].value_or(std::string{});
    motion.clipName = table["clipName"].value_or(std::string{});
    motion.clipIndex = static_cast<int>(table["clipIndex"].value_or(int64_t{-1}));
    motion.speed = static_cast<float>(table["speed"].value_or(1.0));
    motion.ikWeight = static_cast<float>(table["ikWeight"].value_or(1.0));
    return motion;
}

/// @brief TOML テーブルから遷移 1 件を読む。足りないキーは既定値のまま。
/// @param[in] table 読み取る対象。
inline scene::AnimationTransition ReadTransition(const toml::table& table)
{
    scene::AnimationTransition transition;
    transition.toStateName = table["toStateName"].value_or(std::string{});
    transition.hasExitTime = table["hasExitTime"].value_or(false);
    transition.exitTime = static_cast<float>(table["exitTime"].value_or(1.0));
    // 秒指定しか持たない旧シーンも同じ既定値で復元する。
    transition.fixedDuration = table["fixedDuration"].value_or(true);
    transition.transitionDuration =
        static_cast<float>(table["transitionDuration"].value_or(0.25));
    transition.interruptActiveBlend = table["interruptActiveBlend"].value_or(false);
    if (const auto* conditions = table["conditions"].as_array()) {
        for (const auto& element : *conditions) {
            const auto* conditionTable = element.as_table();
            if (!conditionTable) {
                continue;
            }
            scene::AnimatorCondition condition;
            condition.paramName = (*conditionTable)["paramName"].value_or(std::string{});
            condition.op = static_cast<scene::ConditionOp>(
                (*conditionTable)["op"].value_or(static_cast<int64_t>(scene::ConditionOp::True)));
            condition.threshold =
                static_cast<float>((*conditionTable)["threshold"].value_or(0.0));
            transition.conditions.push_back(std::move(condition));
        }
    }
    return transition;
}

/// @brief 遷移の配列を TOML の配列へ書く。
/// @param[in] transitions 書き出す遷移。
inline toml::array WriteTransitions(const std::vector<scene::AnimationTransition>& transitions)
{
    toml::array array;
    for (const auto& transition : transitions) {
        array.push_back(WriteTransition(transition));
    }
    return array;
}

/// @return 入力が配列でない場合は空。配列内のテーブルだけを元の順に読む。
inline std::vector<scene::AnimationTransition> ReadTransitions(const toml::array* array)
{
    std::vector<scene::AnimationTransition> transitions;
    if (array) {
        for (const auto& element : *array) {
            if (const auto* table = element.as_table()) {
                transitions.push_back(ReadTransition(*table));
            }
        }
    }
    return transitions;
}

/// @brief モーションの配列を TOML の配列へ書く。
/// @param[in] motions 書き出すモーション。
inline toml::array WriteMotions(const std::vector<scene::BlendTreeMotion>& motions)
{
    toml::array array;
    for (const auto& motion : motions) {
        array.push_back(WriteMotion(motion));
    }
    return array;
}

/// @brief TOML の配列からモーションの列を読む。
/// @param[in] array 読み取る配列。null なら空の列を返す。
inline std::vector<scene::BlendTreeMotion> ReadMotions(const toml::array* array)
{
    std::vector<scene::BlendTreeMotion> motions;
    if (array) {
        for (const auto& element : *array) {
            if (const auto* table = element.as_table()) {
                motions.push_back(ReadMotion(*table));
            }
        }
    }
    return motions;
}

/// @brief 保存済みの状態モードと 2D ブレンド方式に無効値がある場合の読み込み方。
enum class InvalidEnumValues {
    PRESERVE, ///< Controller アセットの従来どおり、整数をそのまま列挙型へ変換する。
    USE_DEFAULTS, ///< Scene の従来どおり、定義範囲外なら型の既定値を使う。
};

/// @brief 保存用の定義型と Scene の再生用状態から、共通の設定項目を書き出す。
template<class State>
toml::table WriteState(const State& state)
{
    toml::table stateTable;
    stateTable.insert("name", state.name);
    stateTable.insert("mode", static_cast<int64_t>(state.mode));
    stateTable.insert("sourcePath", state.sourcePath);
    stateTable.insert("clipName", state.clipName);
    stateTable.insert("clipIndex", static_cast<int64_t>(state.clipIndex));
    stateTable.insert("speed", static_cast<double>(state.speed));
    stateTable.insert("loop", state.loop);
    stateTable.insert("ikWeight", static_cast<double>(state.ikWeight));

    stateTable.insert("transitions", WriteTransitions(state.transitions));

    toml::table blendTree1D;
    blendTree1D.insert("paramName", state.blendTree1D.paramName);
    blendTree1D.insert("dampTime", static_cast<double>(state.blendTree1D.dampTime));
    blendTree1D.insert("syncNormalizedTime", state.blendTree1D.syncNormalizedTime);
    blendTree1D.insert("motions", WriteMotions(state.blendTree1D.motions));
    stateTable.insert("blendTree1D", std::move(blendTree1D));

    toml::table blendTree2D;
    blendTree2D.insert("paramX", state.blendTree2D.paramX);
    blendTree2D.insert("paramY", state.blendTree2D.paramY);
    blendTree2D.insert("type", static_cast<int64_t>(state.blendTree2D.type));
    blendTree2D.insert("dampTime", static_cast<double>(state.blendTree2D.dampTime));
    blendTree2D.insert("syncNormalizedTime", state.blendTree2D.syncNormalizedTime);
    blendTree2D.insert("motions", WriteMotions(state.blendTree2D.motions));
    stateTable.insert("blendTree2D", std::move(blendTree2D));
    return stateTable;
}

/// @brief TOML から状態の保存項目を読み込み、実行時の状態は既定値で作る。
template<class State>
State ReadState(const toml::table& stateTable, InvalidEnumValues invalidEnums)
{
    State state{};
    state.name = stateTable["name"].value_or(std::string{});
    const auto mode = stateTable["mode"].value_or(int64_t{0});
    const bool validMode = mode >= static_cast<int64_t>(scene::AnimationStateMode::Clip)
        && mode <= static_cast<int64_t>(scene::AnimationStateMode::BlendTree2D);
    if (invalidEnums == InvalidEnumValues::PRESERVE || validMode) {
        state.mode = static_cast<scene::AnimationStateMode>(mode);
    }
    state.sourcePath = stateTable["sourcePath"].value_or(std::string{});
    state.clipName = stateTable["clipName"].value_or(std::string{});
    state.clipIndex = static_cast<int>(stateTable["clipIndex"].value_or(int64_t{-1}));
    state.speed = static_cast<float>(stateTable["speed"].value_or(1.0));
    state.loop = stateTable["loop"].value_or(true);
    state.ikWeight = static_cast<float>(stateTable["ikWeight"].value_or(1.0));

    state.transitions = ReadTransitions(stateTable["transitions"].as_array());

    if (const auto* blend1D = stateTable["blendTree1D"].as_table()) {
        state.blendTree1D.paramName = (*blend1D)["paramName"].value_or(std::string{});
        state.blendTree1D.dampTime =
            static_cast<float>((*blend1D)["dampTime"].value_or(0.0));
        state.blendTree1D.syncNormalizedTime =
            (*blend1D)["syncNormalizedTime"].value_or(false);
        state.blendTree1D.motions = ReadMotions((*blend1D)["motions"].as_array());
    }
    if (const auto* blend2D = stateTable["blendTree2D"].as_table()) {
        state.blendTree2D.paramX = (*blend2D)["paramX"].value_or(std::string{});
        state.blendTree2D.paramY = (*blend2D)["paramY"].value_or(std::string{});
        const auto blendType = (*blend2D)["type"].value_or(int64_t{0});
        const bool validType = blendType >= static_cast<int64_t>(scene::BlendTree2DType::SimpleDirectional)
            && blendType <= static_cast<int64_t>(scene::BlendTree2DType::FreeformCartesian);
        if (invalidEnums == InvalidEnumValues::PRESERVE || validType) {
            state.blendTree2D.type = static_cast<scene::BlendTree2DType>(blendType);
        }
        state.blendTree2D.dampTime =
            static_cast<float>((*blend2D)["dampTime"].value_or(0.0));
        state.blendTree2D.syncNormalizedTime =
            (*blend2D)["syncNormalizedTime"].value_or(false);
        state.blendTree2D.motions = ReadMotions((*blend2D)["motions"].as_array());
    }
    return state;
}

} // namespace fbzz::asset::animator_toml
