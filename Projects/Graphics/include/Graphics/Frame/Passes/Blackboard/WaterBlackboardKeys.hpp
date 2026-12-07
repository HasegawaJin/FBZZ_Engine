/// @file    WaterBlackboardKeys.hpp
/// @brief   水の媒質・界面・水中散乱が実行中にパス間へ渡す結果のブラックボードキー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

namespace fbzz::renderer::bbkey {

/// @note 計画時の「媒質を使える見込み」は RenderPassContext::waterMediumPlanned が持つ。こちらは Execute 中の失敗の記録。
/// @note 書き手は WaterMediumAtlasPass (アトラスの描画に失敗したとき true)。読み手はアトラスを読むパス。使う側は IsWaterMediumActive() で読む。
inline constexpr BlackboardKey<bool> WATER_MEDIUM_INVALIDATED{ "waterMediumInvalidated" }; ///< 水域の媒質アトラスが使えなくなったかどうか。
/// @note 書き手は WaterMediumAtlasPass (媒質が使えなくなったとき) と WaterInterfacePass (界面マスクを作れなかったとき)。使う側は IsWaterInterfaceActive() で読む。
inline constexpr BlackboardKey<bool> WATER_INTERFACE_INVALIDATED{ "waterInterfaceInvalidated" }; ///< 水面界面マスクが使えなくなったかどうか。
/// @note 書き手は VolumetricLightPass、読み手は CompositePass。水中散乱を Composite へ遅延合成できたときだけ true。
inline constexpr BlackboardKey<bool> UNDERWATER_LIGHT_ACTIVE{ "underwaterLightActive" }; ///< 水中散乱の Composite への遅延合成を記録できたかどうか。

}
