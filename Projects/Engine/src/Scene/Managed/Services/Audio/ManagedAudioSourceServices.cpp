/// @file    ManagedAudioSourceServices.cpp
/// @brief   既存 audio selector を維持し、音源設定と局所フィルターを公開する。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#include "ManagedAudioSourceServices.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
namespace fbzz::scene::managed_detail {
ManagedBridgeStatus RunAudioSourceSettings(GameObject& target, const ManagedBridgeRequest& request,
    int64_t integer, std::span<const float> values, std::span<const std::string> text,
    uint64_t relatedId, ManagedServiceResult& result)
{
    // この入口が扱うオーディオ操作 (AudioSource の設定) と、数値だけを受け付ける転送形式を確認する。
    const uint32_t first = SelectorNumber(AudioSelector::GET_PRIORITY);
    const uint32_t last = SelectorNumber(AudioSelector::FADE_LOW_PASS_TO);
    if (request.op != ManagedBridgeOp::SERVICE_AUDIO || request.index < first || request.index > last) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (request.flags > 1 || relatedId != 0 || !text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }

    // 読み取りか・実行条件は契約の属性表で決める (範囲内の selector は全て宣言済み)。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const bool read = info->access == ManagedSelectorAccess::READ;
    if (read != (request.flags == 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, false)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // selector ごとの引数の個数と値の範囲を検査する。
    const auto selector = static_cast<AudioSelector>(request.index);
    size_t expectedValueCount = 1;
    if (read || selector == AudioSelector::SET_PRIORITY || selector == AudioSelector::SET_STREAMING) {
        expectedValueCount = 0;
    } else if (selector == AudioSelector::FADE_LOW_PASS_TO) {
        expectedValueCount = 2;
    }
    if (values.size() != expectedValueCount) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (selector == AudioSelector::SET_PRIORITY) {
        if (integer < (std::numeric_limits<int>::min)() || integer > (std::numeric_limits<int>::max)()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    } else if (selector == AudioSelector::SET_STREAMING) {
        if (integer != 0 && integer != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    } else if (integer != 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (expectedValueCount != 0 && (values[0] < 0.0f || values[0] > 1.0f || (expectedValueCount == 2 && values[1] < 0.0f))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 対象の AudioSourceComponent を確かめ、selector ごとに設定を読み書きする。
    constexpr auto audioSourceKind = static_cast<uint32_t>(ManagedNativeComponentKind::AUDIO_SOURCE);
    if (ManagedObjectControls::IsPendingComponentRemoval(target, audioSourceKind)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    auto* source = target.GetComponent<AudioSourceComponent>();
    if (!source) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    ManagedServiceResult output;
    switch (selector) {
    case AudioSelector::GET_PRIORITY:
        output.integer = source->priority;
        break;
    case AudioSelector::SET_PRIORITY:
        source->priority = static_cast<int>(integer);
        break;
    case AudioSelector::GET_STREAMING:
        output.integer = source->streaming;
        break;
    case AudioSelector::SET_STREAMING:
        source->streaming = integer != 0;
        break;
    case AudioSelector::GET_AIR_ABSORPTION:
        output.values = {source->airAbsorption};
        break;
    case AudioSelector::SET_AIR_ABSORPTION:
        source->airAbsorption = values[0];
        break;
    case AudioSelector::GET_DOPPLER_LEVEL:
        output.values = {source->dopplerLevel};
        break;
    case AudioSelector::SET_DOPPLER_LEVEL:
        source->dopplerLevel = values[0];
        break;
    case AudioSelector::GET_LOW_PASS_CUTOFF:
        output.values = {source->lowPassCutoff};
        break;
    case AudioSelector::SET_LOW_PASS_CUTOFF:
        source->SetLowPassCutoff(values[0]);
        break;
    case AudioSelector::FADE_LOW_PASS_TO:
        source->FadeLowPassTo(values[0], values[1]);
        break;
    default:
        break;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
