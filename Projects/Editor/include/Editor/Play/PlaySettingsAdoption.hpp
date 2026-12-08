/// @file    PlaySettingsAdoption.hpp
/// @brief   捕捉した Play 設定は、Stop 後の明示的な取り込みのために、安定した生成の証明とプリミティブのハンドルを保つ。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Editor/Op/EditorOperator.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
namespace fbzz::editor {
class PlaySettingsBirthTable;
struct PlaySettingsAdoptionTarget {
    uint64_t captureId = 0;
    scene::EntityID originalEntity;
    std::string ownerGuid, savedScriptId, originalBirth, type;
    OpData summary;
};
struct PlaySettingsAdoptionDraft {
    ~PlaySettingsAdoptionDraft();
    uint64_t id = 0, editLifetime = 0;
    std::shared_ptr<const PlaySettingsBirthTable> births;
    std::vector<PlaySettingsAdoptionTarget> targets;
    std::string diagnostic, plan;
    bool consumed = false;
    bool referenceProofReady = true;
    uint64_t preparedHostToken = 0, preparedGeneration = 0;
    void Consume();
};
void RegisterPlaySettingsAdoptionOperators(OperatorRegistry& registry);
void DrawPlaySettingsAdoptionReview(EditorContext& context);
} // namespace fbzz::editor
