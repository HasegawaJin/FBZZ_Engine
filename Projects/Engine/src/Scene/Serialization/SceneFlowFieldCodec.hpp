/// @file    SceneFlowFieldCodec.hpp
/// @brief   流れの場 Component の TOML 復元と、旧形式（ForceField / WindZone）の移行。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <toml++/toml.hpp>

namespace fbzz::scene {

class GameObject;
class Scene;
struct SceneEnvironment;

namespace scene_codec {

/// @note 流れの場コンポーネントを読む。旧い 4 つの形をここで吸収する: (a) FlowField (現行。strength は
/// @note 流速 [m/s])、(b) ForceField (strength は加速度 [m/s^2]。単位を換算)、(c) ForceField フラット
/// @note (力 1 本ぶんのキーが直下に並ぶ)、(d) WindZoneComponent (廃止。SceneEnvironment へ写す)。
/// @note 捨てると既存シーンの風が黙って止まり «風が弱い» と区別が付かないため、値は移して
/// @note 言い方だけを 1 つにする。
/// @param[out] outEnvironment 旧 WindZoneComponent を見つけたらここへ書く。
void ReadFlowFieldComponent(GameObject& go, const toml::table& goTbl,
                            SceneEnvironment& outEnvironment);

/// @note [environment] を持たないシーンから環境流を救い出す。
/// @note «半径 0 の Uniform (+ 同じ GameObject の Curl)» が旧 «環境風» の書き方だった。
/// @note 残したままにすると環境流と局所の場で二重に掛かるので、写したら FlowField から取り除く。
/// @note 最初に見つかった 1 体だけを環境流とする。2 つ置いてあったシーンでは
/// @note «GameObject の並び順で勝者が決まる» 旧挙動をそのまま引き継ぐことになるが、
/// @note 移行後は Inspector に 1 本だけ見えるので «沈黙» ではなくなる。
void MigrateAmbientFlowFields(Scene& scene);

} // namespace scene_codec
} // namespace fbzz::scene
