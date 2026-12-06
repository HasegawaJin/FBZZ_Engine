/// @file    EditorHandlers.cpp
/// @brief   editor.* / console / shader / profiler / build の Query と Command。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include "BusInternal.hpp"

#include <Editor/Ai/Serialization/JsonReflector.hpp>
#include <Editor/Ai/Bus/OperatorBridge.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Script/Managed/ManagedScriptEditor.hpp>
#include <Editor/BuildPipeline/PackageBuildService.hpp>
#include <Editor/Diagnostics/Logging/BuildConsole.hpp>
#include <Editor/Asset/Authoring/SpriteSlicer.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Graphics/Renderer/Diagnostics/RenderDebugOverlay.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/Shaders/ShaderCompileDiagnostics.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Diagnostics/Logging/ConsoleSink.hpp>
#include <Core/Memory/MemorySystem.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

namespace {

const char* ComponentCategoryName(scene::ComponentCategory category)
{
    switch (category) {
    case scene::ComponentCategory::Rendering:   return "Rendering";
    case scene::ComponentCategory::Lighting:    return "Lighting";
    case scene::ComponentCategory::Physics:     return "Physics";
    case scene::ComponentCategory::Animation:   return "Animation";
    case scene::ComponentCategory::Audio:       return "Audio";
    case scene::ComponentCategory::Effects:     return "Effects";
    case scene::ComponentCategory::Environment: return "Environment";
    case scene::ComponentCategory::Navigation:  return "Navigation";
    case scene::ComponentCategory::Terrain:     return "Terrain";
    case scene::ComponentCategory::UI:          return "UI";
    case scene::ComponentCategory::Misc:        return "Misc";
    case scene::ComponentCategory::Internal:    return "Internal";
    }
    return "Misc";
}

const char* ComponentInspectorName(scene::ComponentInspectorMode mode)
{
    switch (mode) {
    case scene::ComponentInspectorMode::Automatic: return "automatic";
    case scene::ComponentInspectorMode::Custom:    return "custom";
    case scene::ComponentInspectorMode::Hidden:    return "hidden";
    }
    return "hidden";
}

/// @brief ComponentRegistry と各 Reflect() を走査し、component.add/set の正確な入力契約を返す。
JsonValue BuildEditorCatalog()
{
    JsonValue components = JsonValue::MakeArray();
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        if constexpr (Reg::inspectorMode != scene::ComponentInspectorMode::Hidden) {
            JsonValue entry = JsonValue::MakeObject();
            entry.Set("type", JsonValue(Reg::serializedName));
            entry.Set("displayName", JsonValue(Reg::displayName));
            entry.Set("category", JsonValue(ComponentCategoryName(Reg::category)));
            entry.Set("inspector", JsonValue(ComponentInspectorName(Reg::inspectorMode)));
            constexpr bool addable = Reg::addable
                && std::is_default_constructible_v<T>
                && std::is_move_constructible_v<T>;
            entry.Set("addable", JsonValue(addable));

            JsonValue fields = JsonValue::MakeArray();
            if constexpr (Reg::hasReflect && std::is_default_constructible_v<T>) {
                T component{};
                JsonCatalogReflector reflector;
                component.Reflect(reflector);
                fields = reflector.Result();
            }
            entry.Set("fields", std::move(fields));
            components.Push(std::move(entry));
        }
    });

    JsonValue result = JsonValue::MakeObject();
    result.Set("components", std::move(components));
    return result;
}

Outcome SearchEditorCatalog(const JsonValue& payload)
{
    const std::string query = util::StringUtils::ToLowerCopy(StringField(payload, "query"));
    const std::string category = util::StringUtils::ToLowerCopy(StringField(payload, "category"));
    const JsonValue* limitValue = payload.Find("limit");
    const int limit = std::clamp(limitValue != nullptr && limitValue->IsNumber() ? limitValue->AsInt() : 25, 1, 100);
    if (query.empty() && category.empty()) {
        return Outcome::Err("BAD_ARG", "query / category のいずれかが必要です");
    }

    JsonValue catalog = BuildEditorCatalog();
    const JsonValue* source = catalog.Find("components");
    JsonValue matches = JsonValue::MakeArray();
    int total = 0;
    if (source != nullptr && source->IsArray()) {
        for (const JsonValue& entry : source->AsArray()) {
            const std::string entryCategory = util::StringUtils::ToLowerCopy(StringField(entry, "category"));
            const bool categoryMatches = category.empty() || entryCategory == category;
            const bool queryMatches = query.empty()
                || util::StringUtils::ToLowerCopy(SerializeJson(entry)).find(query) != std::string::npos;
            if (!categoryMatches || !queryMatches) {
                continue;
            }
            ++total;
            if (static_cast<int>(matches.AsArray().size()) < limit) {
                matches.Push(entry);
            }
        }
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("components", std::move(matches));
    result.Set("count", JsonValue(total));
    result.Set("truncated", JsonValue(total > limit));
    return Outcome::Ok(std::move(result));
}

/// @brief シェーダーの変数目録を JSON にする。descriptor が無効なら空配列を返す。
/// @note ShaderDescriptor は PS バイトコードのリフレクション結果で、書ける変数の唯一の正本。
JsonValue ShaderVarsToJson(const renderer::ShaderDescriptor& descriptor)
{
    const auto typeName = [](renderer::ShaderVarType type) -> const char* {
        switch (type) {
        case renderer::ShaderVarType::Int:  return "int";
        case renderer::ShaderVarType::UInt: return "uint";
        case renderer::ShaderVarType::Bool: return "bool";
        case renderer::ShaderVarType::Float: return "float";
        default: return "unsupported";
        }
    };
    JsonValue vars = JsonValue::MakeArray();
    for (const auto& var : descriptor.vars) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("name", JsonValue(var.name));
        // components はパディングを除いた値数。行列も配列も全要素を要求する。
        item.Set("components", JsonValue(static_cast<int>(var.ValueCount())));
        item.Set("class", JsonValue(std::string(var.varClass == renderer::ShaderVarClass::Scalar ? "scalar"
            : var.varClass == renderer::ShaderVarClass::Vector ? "vector"
            : var.varClass == renderer::ShaderVarClass::Matrix ? "matrix" : "unsupported")));
        item.Set("rows", JsonValue(static_cast<int>(var.rows)));
        item.Set("columns", JsonValue(static_cast<int>(var.columns)));
        item.Set("elements", JsonValue(static_cast<int>(var.elements)));
        item.Set("rowMajor", JsonValue(var.rowMajor));
        item.Set("valueOrder", JsonValue(std::string("array-element, row, column; no padding")));
        item.Set("writable", JsonValue(var.IsWritable()));
        item.Set("unsupportedReason", JsonValue(var.unsupportedReason));
        item.Set("type", JsonValue(std::string(typeName(var.varType))));
        item.Set("sizeBytes", JsonValue(static_cast<int>(var.size)));
        vars.Push(std::move(item));
    }
    return vars;
}

/// @brief シェーダーが公開する変数とテクスチャスロットの目録を返す。
/// @note 効くのはコンパイル済みバイトコードのリフレクション結果でありソース宣言ではない (未使用変数は最適化で消える)。存在しない名前は保存は通り実行時に無視される。
Outcome DoShaderInspect(editor::EditorContext& ctx, const JsonValue& payload)
{
    if (ctx.resources == nullptr) {
        return Outcome::Err("NO_RENDERER", "ResourceManager がありません");
    }
    const std::string path = StringField(payload, "path");
    if (path.empty()) {
        return Outcome::Err("BAD_ARG", "path が必要です");
    }

    // `guid:` 参照も含めて AssetManager に解決させる (.mat の shader フィールドは guid 形式)。
    const std::string resolved = asset::AssetManager::ResolveAssetPath(path);
    const auto handle = ctx.resources->LoadShader(resolved.empty() ? path : resolved);
    const renderer::IShader* shader = handle.IsValid() ? ctx.resources->Get(handle) : nullptr;
    if (shader == nullptr) {
        return Outcome::Err("SHADER_NOT_FOUND", "シェーダーを読み込めません: " + path);
    }

    const renderer::ShaderDescriptor& descriptor = shader->GetDescriptor();
    JsonValue result = JsonValue::MakeObject();
    result.Set("path", JsonValue(path));
    result.Set("valid", JsonValue(descriptor.IsValid()));
    result.Set("cbufferSize", JsonValue(static_cast<int>(descriptor.cbufferSize)));
    result.Set("vars", ShaderVarsToJson(descriptor));

    renderer::ShaderDescriptor postProcess;
    postProcess.vars = descriptor.postProcessVars;
    result.Set("postProcessVars", ShaderVarsToJson(postProcess));

    JsonValue textures = JsonValue::MakeArray();
    for (const auto& texture : descriptor.textures) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("name", JsonValue(texture.name));
        item.Set("slot", JsonValue(static_cast<int>(texture.slot)));
        textures.Push(std::move(item));
    }
    result.Set("textures", std::move(textures));
    result.Set("hint", JsonValue(std::string(
        "writable=true の変数へ components 個の値を渡してください。配列要素順・行優先でパディング不要です。"
        "構造体メンバーは name の完全名を使います。整数は整数値、bool は 0/1 を指定してください。"
        "Script は SetValues、float4x4 は SetMatrix を使えます。未対応型は unsupportedReason を確認してください。"
        "未使用変数はコンパイル時に消えるため、HLSL に書いてあってもここに出ないことがあります。")));
    return Outcome::Ok(std::move(result));
}

/// @brief Editor の表示と同じ正本から、シェーダーコンパイル診断を AI へ返す。
Outcome DoShaderCompileDiagnostics()
{
    const auto diagnostics = renderer::GetShaderCompileDiagnostics();
    JsonValue result = JsonValue::MakeObject();
    JsonValue items = JsonValue::MakeArray();
    int errorCount = 0;
    int warningCount = 0;
    for (const auto& diagnostic : diagnostics) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("sequence", JsonValue(static_cast<double>(diagnostic.sequence)));
        item.Set("severity", JsonValue(diagnostic.isError ? "error" : "warning"));
        item.Set("path", JsonValue(diagnostic.path));
        item.Set("entryPoint", JsonValue(diagnostic.entryPoint));
        item.Set("target", JsonValue(diagnostic.target));
        item.Set("message", JsonValue(diagnostic.message));
        items.Push(std::move(item));
        if (diagnostic.isError) {
            ++errorCount;
        } else {
            ++warningCount;
        }
    }
    result.Set("errorCount", JsonValue(errorCount));
    result.Set("warningCount", JsonValue(warningCount));
    result.Set("diagnostics", std::move(items));
    return Outcome::Ok(std::move(result));
}

Outcome DoEditorState(const editor::EditorContext& ctx)
{
    if (ctx.playMode == nullptr) {
        return Outcome::Err("NO_PLAY_MODE", "PlayModeController が未設定です");
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("playState", JsonValue(PlayStateName(*ctx.playMode)));
    result.Set("executionMode", JsonValue(ctx.playExecutionMode == PlayExecutionMode::STANDALONE ? "standalone" : "inEditor"));
    if (ctx.standalonePlay) {
        result.Set("standaloneActive", JsonValue(ctx.standalonePlay->IsActive()));
        result.Set("standaloneStopping", JsonValue(ctx.standalonePlay->IsStopping()));
        result.Set("standaloneFailed", JsonValue(ctx.standalonePlay->Failed()));
        result.Set("standaloneExitCode", JsonValue(static_cast<int64_t>(ctx.standalonePlay->ExitCode())));
        result.Set("standaloneLog", JsonValue(util::FileSystem::PathToUtf8(ctx.standalonePlay->LogPath())));
        result.Set("standaloneDiagnostic", JsonValue(ctx.standalonePlay->Diagnostic()));
    }
    result.Set("restorePending", JsonValue(ctx.playMode->HasPendingRestore()));
    result.Set("scene", JsonValue(ctx.currentScenePath));
    result.Set("sceneDirty", JsonValue(ctx.sceneDirty));
    result.Set("managedBuildBusy", JsonValue(ctx.managedBuildBusy));
    result.Set("frameIndex", JsonValue(static_cast<std::int64_t>(Time::frameCount)));
    if (ctx.activeScene) {
        result.Set("sceneGeneration", JsonValue(static_cast<std::int64_t>(ctx.activeScene->GetRenderSceneGeneration())));
    }
    return Outcome::Ok(std::move(result));
}

/// @brief Undo/Redo スタックの状態を返す (read+)。
/// @note 自律ループが自分の編集を期待どおりのラベル付きエントリとして検証し、何回 undo すれば戻れるかを判断できるようにする。
Outcome DoUndoHistory(const editor::EditorContext& ctx, const JsonValue& payload)
{
    if (ctx.undoStack == nullptr) {
        return Outcome::Err("NO_UNDOSTACK", "UndoStack が未設定です");
    }
    const JsonValue* limitValue = payload.Find("limit");
    const int limit = std::clamp(
        limitValue != nullptr && limitValue->IsNumber() ? limitValue->AsInt() : 50, 1, 128);

    const auto history = ctx.undoStack->GetHistory();
    const int total = static_cast<int>(history.size());
    // 新しい順 (末尾から) に最大 limit 件返す。index は履歴内の実位置を保つ。
    JsonValue entries = JsonValue::MakeArray();
    for (int i = total - 1; i >= 0 && static_cast<int>(entries.AsArray().size()) < limit; --i) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("index", JsonValue(i));
        entry.Set("description", JsonValue(history[static_cast<size_t>(i)].description));
        entry.Set("applied", JsonValue(history[static_cast<size_t>(i)].applied));
        entries.Push(std::move(entry));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("canUndo", JsonValue(ctx.undoStack->CanUndo()));
    result.Set("canRedo", JsonValue(ctx.undoStack->CanRedo()));
    result.Set("cursor", JsonValue(static_cast<int>(ctx.undoStack->GetCursor())));
    result.Set("count", JsonValue(total));
    if (ctx.undoStack->CanUndo()) {
        result.Set("undoDescription", JsonValue(ctx.undoStack->GetUndoDescription()));
    }
    if (ctx.undoStack->CanRedo()) {
        result.Set("redoDescription", JsonValue(ctx.undoStack->GetRedoDescription()));
    }
    result.Set("entries", std::move(entries));
    return Outcome::Ok(std::move(result));
}

int LogLevelRank(core::LogLevel level)
{
    return static_cast<int>(level);
}

const char* LogLevelName(core::LogLevel level)
{
    switch (level) {
    case core::LogLevel::DEBUG:     return "debug";
    case core::LogLevel::INFO:      return "info";
    case core::LogLevel::WARNING:   return "warning";
    case core::LogLevel::LOG_ERROR: return "error";
    }
    return "unknown";
}

Outcome DoConsoleLogs(const editor::EditorContext& ctx, const JsonValue& payload)
{
    if (ctx.consoleSink == nullptr) {
        return Outcome::Err("NO_CONSOLE", "ConsoleSink が未設定です");
    }
    const std::string requestedLevel = StringField(payload, "minLevel");
    int minimumRank = 0;
    if (requestedLevel == "info") {
        minimumRank = 1;
    } else if (requestedLevel == "warning") {
        minimumRank = 2;
    } else if (requestedLevel == "error") {
        minimumRank = 3;
    }
    const std::string contains = util::StringUtils::ToLowerCopy(StringField(payload, "contains"));
    const JsonValue* limitValue = payload.Find("limit");
    const int limit = std::clamp(limitValue != nullptr && limitValue->IsNumber() ? limitValue->AsInt() : 100, 1, 512);
    const JsonValue* afterSequenceValue = payload.Find("afterSequence");
    constexpr double MAX_SAFE_JSON_INTEGER = 9007199254740991.0;
    const double requestedAfterSequence = afterSequenceValue != nullptr && afterSequenceValue->IsNumber()
        ? afterSequenceValue->AsNumber() : 0.0;
    const std::uint64_t afterSequence = static_cast<std::uint64_t>(
        std::clamp(requestedAfterSequence, 0.0, MAX_SAFE_JSON_INTEGER));

    JsonValue entries = JsonValue::MakeArray();
    int matched = 0;
    const auto& source = ctx.consoleSink->GetEntries();
    std::uint64_t sequence = ctx.consoleSink->GetLatestSequence();
    for (auto iterator = source.rbegin(); iterator != source.rend(); ++iterator) {
        const std::uint64_t entrySequence = sequence--;
        if (entrySequence <= afterSequence) {
            continue;
        }
        if (LogLevelRank(iterator->level) < minimumRank) {
            continue;
        }
        if (!contains.empty() && util::StringUtils::ToLowerCopy(iterator->message).find(contains) == std::string::npos) {
            continue;
        }
        ++matched;
        if (static_cast<int>(entries.AsArray().size()) >= limit) {
            continue;
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("sequence", JsonValue(static_cast<std::int64_t>(entrySequence)));
        entry.Set("level", JsonValue(LogLevelName(iterator->level)));
        entry.Set("message", JsonValue(iterator->message));
        entries.Push(std::move(entry));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("entries", std::move(entries));
    result.Set("count", JsonValue(matched));
    result.Set("truncated", JsonValue(matched > limit));
    result.Set("order", JsonValue("newest-first"));
    result.Set("cursor", JsonValue(static_cast<std::int64_t>(ctx.consoleSink->GetLatestSequence())));
    result.Set("oldestSequence", JsonValue(static_cast<std::int64_t>(ctx.consoleSink->GetOldestSequence())));
    result.Set("dropped", JsonValue(afterSequence > 0
        && afterSequence + 1 < ctx.consoleSink->GetOldestSequence()));
    return Outcome::Ok(std::move(result));
}

Outcome DoProfilerSnapshot(editor::EditorContext& ctx, const JsonValue& payload)
{
    const JsonValue* limitValue = payload.Find("limit");
    const int limit = std::clamp(limitValue != nullptr && limitValue->IsNumber() ? limitValue->AsInt() : 20, 1, 100);
    const auto& records = profiler::Profiler::GetLastFrameRecords();
    std::vector<const profiler::ProfileRecord*> sorted;
    sorted.reserve(records.size());
    double frameMs = 0.0;
    for (const auto& record : records) {
        sorted.push_back(&record);
        if (record.depth == 0) {
            frameMs += record.elapsedMs;
        }
    }
    std::sort(sorted.begin(), sorted.end(), [](const auto* left, const auto* right) {
        return left->elapsedMs > right->elapsedMs;
    });
    JsonValue samples = JsonValue::MakeArray();
    for (int index = 0; index < std::min(limit, static_cast<int>(sorted.size())); ++index) {
        JsonValue sample = JsonValue::MakeObject();
        sample.Set("name", JsonValue(sorted[index]->name));
        sample.Set("category", JsonValue(sorted[index]->category));
        sample.Set("elapsedMs", JsonValue(sorted[index]->elapsedMs));
        sample.Set("depth", JsonValue(static_cast<int>(sorted[index]->depth)));
        samples.Push(std::move(sample));
    }
    const auto& rendering = renderer::RenderDebugOverlay::GetLastSnapshot();
    JsonValue result = JsonValue::MakeObject();
    result.Set("profilerEnabled", JsonValue(profiler::Profiler::IsEnabled()));
    const auto& cpu = profiler::Profiler::GetSnapshot();
    result.Set("cpuCaptureAvailable", JsonValue(cpu.available));
    result.Set("cpuCaptureComplete", JsonValue(cpu.complete));
    result.Set("cpuRecordedSampleCount", JsonValue(static_cast<std::int64_t>(cpu.recordedSampleCount)));
    result.Set("cpuSampleCapacity", JsonValue(static_cast<std::int64_t>(cpu.sampleCapacity)));
    result.Set("cpuDroppedSampleCount", JsonValue(static_cast<std::int64_t>(cpu.droppedSampleCount)));
    result.Set("cpuFilteredSampleCount", JsonValue(static_cast<std::int64_t>(cpu.filteredSampleCount)));
    result.Set("cpuCapacityDroppedSampleCount", JsonValue(static_cast<std::int64_t>(cpu.capacityDroppedSampleCount)));
    result.Set("cpuDepthDroppedSampleCount", JsonValue(static_cast<std::int64_t>(cpu.depthDroppedSampleCount)));
    result.Set("cpuDescriptorDroppedSampleCount", JsonValue(static_cast<std::int64_t>(cpu.descriptorDroppedSampleCount)));
    result.Set("cpuFaultedSampleCount", JsonValue(static_cast<std::int64_t>(cpu.faultedSampleCount)));
    result.Set("cpuAbortedSampleCount", JsonValue(static_cast<std::int64_t>(cpu.abortedSampleCount)));
    result.Set("cpuTopSamplesTruncated", JsonValue(sorted.size() > static_cast<size_t>(limit)));
    JsonValue collection = JsonValue::MakeObject();
    collection.Set("category", JsonValue(cpu.captureFilter.category));
    collection.Set("scope", JsonValue(cpu.captureFilter.scope));
    result.Set("cpuCaptureFilter", std::move(collection));
    result.Set("cpuCaptureWarning", JsonValue(!cpu.available
        ? "CPU capture unavailable; enable profiler and record a completed frame."
        : (!cpu.complete || cpu.droppedSampleCount)
            ? "Incomplete CPU capture; scope totals and Self are partial. Narrow the collection filter before recording." : ""));
    result.Set("frameIndex", JsonValue(static_cast<std::int64_t>(profiler::Profiler::GetLastFrameIndex())));
    const double engineFrameMs = static_cast<double>(Time::unscaledDeltaTime) * 1000.0;
    result.Set("frameMs", JsonValue(engineFrameMs));
    result.Set("fps", JsonValue(engineFrameMs > 0.0 ? 1000.0 / engineFrameMs : 0.0));
    const bool lockstep = Time::GetLockstepDelta() > 0.0f;
    result.Set("lockstep", JsonValue(lockstep));
    result.Set("frameMsSource", JsonValue(lockstep ? "lockstep" : "engine-delta-time"));
    result.Set("cpuProfiledMs", JsonValue(frameMs));
    result.Set("drawCalls", JsonValue(rendering.renderStats.drawCalls));
    result.Set("triangles", JsonValue(rendering.renderStats.triangleCount));
    result.Set("vertices", JsonValue(rendering.renderStats.vertexCount));
    result.Set("skinningVertices", JsonValue(
        static_cast<std::int64_t>(rendering.renderStats.skinningVertexCount)));
    // uint32_t は JsonValue の int/int64_t/double と暗黙変換が競合するため、JSON の整数表現へ明示的に昇格させる。
    result.Set("skinningDispatches", JsonValue(
        static_cast<std::int64_t>(rendering.renderStats.skinningDispatchCount)));
    result.Set("skinningPaletteUploadBytes", JsonValue(
        static_cast<std::int64_t>(rendering.renderStats.skinningPaletteUploadBytes)));
    result.Set("skinningPaletteUploads", JsonValue(
        static_cast<std::int64_t>(rendering.renderStats.skinningPaletteUploads)));
    result.Set("skinningDemandMode", JsonValue(static_cast<std::int64_t>(rendering.renderStats.skinningDemandMode)));
    result.Set("skinningDemandCandidates", JsonValue(static_cast<std::int64_t>(rendering.renderStats.skinningDemandCandidates)));
    result.Set("skinningDemandRequired", JsonValue(static_cast<std::int64_t>(rendering.renderStats.skinningDemandRequired)));
    result.Set("skinningDemandPrepared", JsonValue(static_cast<std::int64_t>(rendering.renderStats.skinningDemandPrepared)));
    result.Set("skinningDemandSubmitted", JsonValue(static_cast<std::int64_t>(rendering.renderStats.skinningDemandSubmitted)));
    result.Set("skinningDemandSkipped", JsonValue(static_cast<std::int64_t>(rendering.renderStats.skinningDemandSkipped)));
    result.Set("totalObjects", JsonValue(rendering.renderStats.totalObjects));
    result.Set("frustumCulled", JsonValue(rendering.renderStats.frustumCulled));
    result.Set("occlusionCulled", JsonValue(rendering.renderStats.occlusionCulled));
    result.Set("distanceCulled", JsonValue(rendering.renderStats.distanceCulled));
    result.Set("smallObjectCulled", JsonValue(rendering.renderStats.smallObjectCulled));
    result.Set("gpuVisibilityUnknownObjects", JsonValue(rendering.renderStats.gpuVisibilityUnknownObjects));
    // シャドウマップ描画はカメラ視点の統計と別枠。合計だけで「描画が軽い」と誤判断しないよう分けて返す。
    result.Set("shadowDrawCalls", JsonValue(rendering.renderStats.shadowDrawCalls));
    result.Set("shadowTriangles", JsonValue(rendering.renderStats.shadowTriangleCount));
    result.Set("staticShadowUpdateMask", JsonValue(static_cast<int>(rendering.renderStats.staticShadowUpdateMask)));
    result.Set("staticShadowReadyMask", JsonValue(static_cast<int>(rendering.renderStats.staticShadowReadyMask)));
    // drawCalls / shadowDrawCalls は束ねた後の数。何回束ねて何回ぶん減ったかを併記しないと、
    // «描画が減った» のが束ねによるものかカリングによるものか読み分けられない。
    result.Set("instancedBatches", JsonValue(rendering.renderStats.instancedBatches));
    result.Set("instancedDrawsSaved", JsonValue(rendering.renderStats.instancedDrawsSaved));
    const bool visibilityComplete=rendering.renderStats.gpuVisibilityUnknownObjects==0;
    result.Set("visibleObjectsComplete", JsonValue(visibilityComplete));
    result.Set("knownVisibleObjects", JsonValue(rendering.renderStats.KnownVisibleObjects()));
    result.Set("visibleObjects", visibilityComplete ? JsonValue(rendering.renderStats.KnownVisibleObjects()) : JsonValue{});
    result.Set("topSamples", std::move(samples));
    JsonValue cpuPasses = JsonValue::MakeArray();
    for (const auto& [name, elapsedMs] : rendering.passTimings) {
        JsonValue pass = JsonValue::MakeObject();
        pass.Set("name", JsonValue(name));
        pass.Set("elapsedMs", JsonValue(elapsedMs));
        cpuPasses.Push(std::move(pass));
    }
    JsonValue gpuPasses = JsonValue::MakeArray();
    const auto metadataJson = [](const renderer::GpuProfilerViewMetadata& metadata) {
        JsonValue value = JsonValue::MakeObject();
        value.Set("applicationFrameSerial", JsonValue(static_cast<std::int64_t>(metadata.applicationFrameSerial)));
        value.Set("viewId", JsonValue(static_cast<std::int64_t>(metadata.viewId)));
        value.Set("sceneGeneration", JsonValue(static_cast<std::int64_t>(metadata.sceneGeneration)));
        value.Set("planGeneration", JsonValue(static_cast<std::int64_t>(metadata.planGeneration)));
        value.Set("resourceEpoch", JsonValue(static_cast<std::int64_t>(metadata.resourceEpoch)));
        value.Set("outputId", JsonValue(static_cast<std::int64_t>(metadata.outputId)));
        value.Set("outputGeneration", JsonValue(static_cast<std::int64_t>(metadata.outputGeneration)));
        value.Set("width", JsonValue(static_cast<std::int64_t>(metadata.width)));
        value.Set("height", JsonValue(static_cast<std::int64_t>(metadata.height)));
        return value;
    };
    for (const auto& profile : rendering.gpuProfiler.passes) {
        JsonValue pass = JsonValue::MakeObject();
        pass.Set("name", JsonValue(profile.name));
        pass.Set("elapsedMs", JsonValue(profile.gpuMs));
        pass.Set("source", metadataJson(profile.metadata));
        pass.Set("physicalFrameSerial", JsonValue(static_cast<std::int64_t>(profile.physicalFrameSerial)));
        pass.Set("deviceEpoch", JsonValue(static_cast<std::int64_t>(profile.deviceEpoch)));
        pass.Set("available", JsonValue(profile.available));
        gpuPasses.Push(std::move(pass));
    }
    result.Set("cpuRenderPasses", std::move(cpuPasses));
    result.Set("gpuRenderPasses", std::move(gpuPasses));
    const auto& gpu = rendering.gpuProfiler;
    JsonValue gpuStatus = JsonValue::MakeObject();
    gpuStatus.Set("supported", JsonValue(gpu.supported));
    gpuStatus.Set("available", JsonValue(gpu.available));
    gpuStatus.Set("complete", JsonValue(gpu.complete));
    gpuStatus.Set("physicalFrameSerial", JsonValue(static_cast<std::int64_t>(gpu.physicalFrameSerial)));
    gpuStatus.Set("deviceEpoch", JsonValue(static_cast<std::int64_t>(gpu.deviceEpoch)));
    gpuStatus.Set("recordedPassCount", JsonValue(static_cast<std::int64_t>(gpu.recordedPassCount)));
    gpuStatus.Set("droppedPassCount", JsonValue(static_cast<std::int64_t>(gpu.droppedPassCount)));
    gpuStatus.Set("viewSampleCount", JsonValue(static_cast<std::int64_t>(gpu.passes.size())));
    gpuStatus.Set("currentView", metadataJson(rendering.gpuCurrentView));
    // 合計・準備・別 queue はまだ未計測。0 ms を返すと高速だと誤認するため unavailable を明示する。
    gpuStatus.Set("totalGpuTimeAvailable", JsonValue(gpu.totalGpuTimeAvailable));
    gpuStatus.Set("totalGpuMs", gpu.totalGpuTimeAvailable ? JsonValue(gpu.totalGpuMs) : JsonValue());
    gpuStatus.Set("preparationGpuTimeAvailable", JsonValue(gpu.preparationGpuTimeAvailable));
    gpuStatus.Set("perQueueGpuTimeAvailable", JsonValue(gpu.perQueueGpuTimeAvailable));
    gpuStatus.Set("queue", JsonValue("direct"));
    gpuStatus.Set("sampleKind", JsonValue("completed-asynchronous-view-passes"));
    result.Set("gpuProfiler", std::move(gpuStatus));
    if (ctx.memorySystem != nullptr) {
        const core::MemoryStats memory = ctx.memorySystem->GetTracker().GetTotalStats();
        JsonValue memoryJson = JsonValue::MakeObject();
        memoryJson.Set("used", JsonValue(static_cast<std::int64_t>(memory.used)));
        memoryJson.Set("peakUsed", JsonValue(static_cast<std::int64_t>(memory.peakUsed)));
        memoryJson.Set("activeAllocations", JsonValue(static_cast<std::int64_t>(memory.activeCount)));
        result.Set("memory", std::move(memoryJson));
    }
    return Outcome::Ok(std::move(result));
}

/// @name Build (スクリプト DLL / HLSL のコンパイル状態)

std::string ManagedFingerprintText(std::uint64_t fingerprint)
{
    std::string text(16, '0');
    constexpr char DIGITS[] = "0123456789abcdef";
    for (std::size_t index = 0; index < text.size(); ++index) {
        text[text.size() - 1 - index] = DIGITS[fingerprint & 15];
        fingerprint >>= 4;
    }
    return text;
}

JsonValue ManagedRequestJson(const editor::ManagedBuildRequest& request, bool includeDetails = true)
{
    JsonValue result = JsonValue::MakeObject();
    result.Set("managedRequestId", JsonValue(request.managedRequestId));
    result.Set("sourceFingerprint", JsonValue(ManagedFingerprintText(request.sourceFingerprint)));
    result.Set("effectiveSourceFingerprint", JsonValue(ManagedFingerprintText(request.effectiveSourceFingerprint)));
    result.Set("state", JsonValue(editor::ManagedBuildHistory::StateName(request.state)));
    result.Set("terminal", JsonValue(editor::ManagedBuildHistory::IsTerminal(request.state)));
    result.Set("automatic", JsonValue(request.automatic));
    result.Set("inputDiscoveryRetries", JsonValue(static_cast<int>(request.inputDiscoveryRetries)));
    result.Set("candidateId", JsonValue(request.candidateId));
    result.Set("previousGeneration", JsonValue(std::to_string(request.previousGeneration)));
    result.Set("appliedGeneration", JsonValue(std::to_string(request.appliedGeneration)));
    result.Set("exitCode", JsonValue(request.exitCode));
    result.Set("errorCode", JsonValue(request.errorCode));
    result.Set("message", JsonValue(request.message));
    const editor::ManagedBuildRequest timed = editor::ManagedBuildHistory::WithCurrentTiming(request);
    result.Set("elapsedMilliseconds", JsonValue(timed.elapsedMilliseconds));
    result.Set("queueMilliseconds", JsonValue(timed.queueMilliseconds));
    result.Set("compileMilliseconds", JsonValue(timed.compileMilliseconds));
    result.Set("applyMilliseconds", JsonValue(timed.applyMilliseconds));
    result.Set("sourceMilliseconds", JsonValue(timed.sourceMilliseconds));
    result.Set("validationMilliseconds", JsonValue(timed.validationMilliseconds));
    if (includeDetails) {
        result.Set("log", JsonValue(request.log));
    }
    JsonValue diagnostics = JsonValue::MakeArray();
    if (includeDetails) for (const editor::ManagedBuildDiagnostic& diagnostic : request.diagnostics) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("severity", JsonValue(diagnostic.warning ? "warning" : "error"));
        item.Set("file", JsonValue(diagnostic.file));
        item.Set("line", JsonValue(diagnostic.line));
        item.Set("column", JsonValue(diagnostic.column));
        item.Set("code", JsonValue(diagnostic.code));
        item.Set("message", JsonValue(diagnostic.message));
        diagnostics.Push(std::move(item));
    }
    if (includeDetails) {
        result.Set("diagnostics", std::move(diagnostics));
    }
    return result;
}

/// @brief C++ / HLSL の既存応答を保ち、C# の要求版と適用状態を別の履歴で返す。
/// @note コンパイルが通っていないと Play も component_add も無意味な結果になるが、console_get_logs の断片からは何行目で落ちたか組み立て直す必要がある。
Outcome DoBuildStatus(editor::EditorContext& ctx, const JsonValue& payload)
{
    if (ctx.buildConsole == nullptr) {
        return Outcome::Err("NO_BUILD_CONSOLE", "BuildConsole が未設定です");
    }
    const editor::BuildConsole& console = *ctx.buildConsole;

    int limit = 5;
    if (const JsonValue* v = payload.Find("limit"); v != nullptr && v->IsNumber()) {
        limit = std::clamp(v->AsInt(), 1, 20);
    }

    auto recordJson = [](const editor::BuildRecord& record) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("kind", JsonValue("hlsl"));
        const char* resultName = "building";
        switch (record.result) {
        case editor::BuildRecord::Result::Success:   resultName = "success"; break;
        case editor::BuildRecord::Result::Failed:    resultName = "failed"; break;
        case editor::BuildRecord::Result::Cancelled: resultName = "cancelled"; break;
        case editor::BuildRecord::Result::Building:  resultName = "building"; break;
        }
        entry.Set("result", JsonValue(resultName));
        entry.Set("exitCode", JsonValue(record.exitCode));
        entry.Set("startClock", JsonValue(record.startClock));
        entry.Set("durationSec", JsonValue(record.durationSec));
        entry.Set("errorCount", JsonValue(record.errorCount));
        entry.Set("warnCount", JsonValue(record.warnCount));
        JsonValue diagnostics = JsonValue::MakeArray();
        for (const editor::BuildDiagnostic& diagnostic : record.diagnostics) {
            JsonValue item = JsonValue::MakeObject();
            item.Set("severity", JsonValue(
                diagnostic.severity == editor::BuildDiagnostic::Severity::Warning ? "warning" : "error"));
            item.Set("file", JsonValue(diagnostic.file));
            item.Set("line", JsonValue(diagnostic.line));
            item.Set("column", JsonValue(diagnostic.column));
            item.Set("code", JsonValue(diagnostic.code));
            item.Set("message", JsonValue(diagnostic.message));
            diagnostics.Push(std::move(item));
        }
        entry.Set("diagnostics", std::move(diagnostics));
        return entry;
    };

    JsonValue result = JsonValue::MakeObject();
    result.Set("building", JsonValue(console.IsBuilding()));
    result.Set("currentFile", JsonValue(console.CurrentFile()));
    result.Set("hasActiveFailure", JsonValue(console.HasActiveFailure()));
    // Play 開始が弾かれる理由そのもの。build_run の直後に見るのはここ。
    result.Set("managedBuildBusy", JsonValue(ctx.managedBuildBusy));
    if (const editor::BuildRecord* latest = console.Latest()) {
        result.Set("latest", recordJson(*latest));
    }
    JsonValue history = JsonValue::MakeArray();
    const auto& records = console.History();
    for (auto it = records.rbegin(); it != records.rend() && static_cast<int>(history.AsArray().size()) < limit; ++it) {
        history.Push(recordJson(*it));
    }
    result.Set("history", std::move(history));
    JsonValue managed = JsonValue::MakeObject();
    managed.Set("available", JsonValue(ctx.managedScripts && ctx.managedScripts->IsAvailable()));
    managed.Set("busy", JsonValue(ctx.managedScripts && ctx.managedScripts->IsBusy()));
    managed.Set("appliedGeneration", JsonValue(std::to_string(ctx.managedScripts ? ctx.managedScripts->AppliedGeneration() : 0)));
    managed.Set("requiresExplicitEditApply", JsonValue(ctx.managedScripts && ctx.managedScripts->RequiresExplicitEditApply()));
    managed.Set("availabilityDiagnostic", JsonValue(ctx.managedScripts ?
        ctx.managedScripts->AvailabilityDiagnostic() : "C# build service is unavailable"));
    JsonValue managedHistory = JsonValue::MakeArray();
    if (ctx.managedScripts) {
        const editor::ManagedBuildHistory& builds = ctx.managedScripts->Builds();
        if (const editor::ManagedBuildRequest* latest = builds.Latest()) {
            managed.Set("latest", ManagedRequestJson(*latest));
        }
        for (auto iterator = builds.History().rbegin(); iterator != builds.History().rend() &&
            static_cast<int>(managedHistory.AsArray().size()) < limit; ++iterator) {
            managedHistory.Push(ManagedRequestJson(*iterator, false));
        }
    }
    const JsonValue* requested = payload.Find("managedRequestId");
    if (requested) {
        if (!requested->IsString() || requested->AsString().empty()) {
            return Outcome::Err("BAD_ARG", "managedRequestId は空でない要求 ID を指定してください");
        }
        const editor::ManagedBuildRequest* request = ctx.managedScripts ?
            ctx.managedScripts->Builds().Find(requested->AsString()) : nullptr;
        if (!request) {
            return Outcome::Err("MANAGED_REQUEST_NOT_FOUND", "要求 ID は現在のプロジェクトの履歴にありません");
        }
        managed.Set("request", ManagedRequestJson(*request));
    }
    managed.Set("history", std::move(managedHistory));
    result.Set("managed", std::move(managed));
    if (ctx.packageBuild) {
        JsonValue query = JsonValue::MakeObject();
        query.Set("id", JsonValue("build.package_status"));
        if (const JsonValue* requestedPackage = payload.Find("packageRequestId")) {
            if (!requestedPackage->IsString() || requestedPackage->AsString().empty()) {
                return Outcome::Err("BAD_ARG", "packageRequestId must be a nonempty request ID.");
            }
            JsonValue args = JsonValue::MakeObject();
            args.Set("packageRequestId", *requestedPackage);
            query.Set("args", std::move(args));
        }
        const auto package = editor::ai::QueryOperator(ctx, query);
        if (!package.ok) {
            return Outcome::Err(package.code, package.message);
        }
        if (const JsonValue* data = package.result.Find("data")) {
            result.Set("package", *data);
        }
    } else if (payload.Find("packageRequestId")) {
        return Outcome::Err("NO_PACKAGE_SERVICE", "Package build service is unavailable.");
    }
    return Outcome::Ok(std::move(result));
}

/// @brief スクリプト DLL の再ビルドを要求する。完了は build.status のポーリングで確認する。
/// @note MSBuild は数十秒かかるため同期にすると、バスの drain (メインスレッド) が止まり Editor が固まって応答も返らない。
Outcome DoBuildRun(editor::EditorContext& ctx, const JsonValue& payload, bool dryRun)
{
    std::string target = util::StringUtils::ToLowerCopy(StringField(payload, "target"));
    if (target.empty()) {
        target = "managed";
    }
    if (target != "package" && payload.Find("package")) {
        return Outcome::Err("BAD_ARG", "package settings require target=package.");
    }
    if (target != "managed" && target != "package") {
        return Outcome::Err("BAD_ARG", "target must be managed or package.");
    }
    if (target == "package") {
        JsonValue invoke = JsonValue::MakeObject();
        invoke.Set("id", JsonValue("build.package"));
        if (const JsonValue* settings = payload.Find("package")) {
            if (!settings->IsObject()) {
                return Outcome::Err("BAD_ARG", "package must be an object of build settings.");
            }
            invoke.Set("args", *settings);
        }
        const auto invoked = editor::ai::InvokeOperator(ctx, invoke, dryRun);
        if (!invoked.ok) {
            return Outcome::Err(invoked.code, invoked.message);
        }
        if (const JsonValue* data = invoked.result.Find("data")) {
            return Outcome::Ok(*data);
        }
        return Outcome::Ok(invoked.result);
    }
    if (target == "managed") {
        if (!ctx.managedScripts || !ctx.managedScripts->IsAvailable())
            return Outcome::Err("MANAGED_BUILD_UNAVAILABLE", ctx.managedScripts ?
                ctx.managedScripts->AvailabilityDiagnostic() : "C# build service is unavailable");
        if (dryRun) {
            return DryRunPreview("build.run");
        }
        const editor::OpResult invoked = editor::InvokeOperator(ctx, "script.managed_build");
        if (!invoked.ok) {
            return Outcome::Err(invoked.errorCode.empty() ? "MANAGED_BUILD_UNAVAILABLE" : invoked.errorCode, invoked.message);
        }
        const editor::ManagedBuildRequest* request = ctx.managedScripts->Builds().Latest();
        if (!request) {
            return Outcome::Err("MANAGED_BUILD_UNAVAILABLE", "C# build request was not recorded");
        }
        JsonValue result = JsonValue::MakeObject();
        result.Set("requested", JsonValue("managed"));
        result.Set("async", JsonValue(true));
        result.Set("managedRequestId", JsonValue(request->managedRequestId));
        result.Set("sourceFingerprint", JsonValue(ManagedFingerprintText(request->sourceFingerprint)));
        result.Set("state", JsonValue(editor::ManagedBuildHistory::StateName(request->state)));
        result.Set("poll", JsonValue("build_get_status(managedRequestId) の managed.request が terminal=true になるまで確認してください"));
        return Outcome::Ok(std::move(result));
    }
    return Outcome::Err("BAD_ARG", "target must be managed or package.");
}

Outcome DoUndoRedo(editor::EditorContext& ctx, const std::string& type, bool dryRun)
{
    // Operator へ移送済み。2 つ目の実装を残すと「実行できるか」の判定が AI 側だけ別式になるため、応答の形 (applied/description) は互換のまま維持する。
    /// @see Docs/design/editor-operator-model.md
    if (ctx.undoStack == nullptr) {
        return Outcome::Err("NO_UNDOSTACK", "UndoStack が未設定です");
    }
    if (ctx.operators == nullptr) {
        return Outcome::Err("NO_REGISTRY", "Operator レジストリが未初期化です");
    }

    const bool isUndo = (type == "editor.undo");
    const char* operatorId = isUndo ? "edit.undo" : "edit.redo";
    // 説明は実行前に読む (実行するとカーソルが動いて別のエントリを指す)。
    const std::string desc = isUndo ? ctx.undoStack->GetUndoDescription()
                                    : ctx.undoStack->GetRedoDescription();

    OpContext opContext{ ctx, *ctx.undoStack };
    if (!ctx.operators->CanInvoke(operatorId, opContext)) {
        JsonValue result = JsonValue::MakeObject();
        result.Set("applied", JsonValue(false));
        return Outcome::Ok(std::move(result));
    }
    if (dryRun) {
        JsonValue result = JsonValue::MakeObject();
        result.Set("dryRun", JsonValue(true));
        result.Set("would", JsonValue(type));
        result.Set("description", JsonValue(desc));
        return Outcome::Ok(std::move(result));
    }

    const OpResult opResult = ctx.operators->Invoke(operatorId, opContext);
    if (!opResult.ok)
        return Outcome::Err(opResult.errorCode.empty() ? "OP_FAILED" : opResult.errorCode,
                            opResult.message);

    JsonValue result = JsonValue::MakeObject();
    result.Set("applied", JsonValue(true));
    result.Set("description", JsonValue(desc));
    return Outcome::Ok(std::move(result));
}

Outcome DoSelectionSet(editor::EditorContext& ctx, const JsonValue& payload, bool dryRun)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return Outcome::Err("NO_SCENE", "アクティブシーンがありません");
    }
    const JsonValue* ids = payload.Find("ids");
    if (ids == nullptr || !ids->IsArray()) {
        return Outcome::Err("BAD_ARG", "ids 配列が必要です");
    }
    std::vector<EntityID> resolved;
    int missing = 0;
    for (const JsonValue& idValue : ids->AsArray()) {
        if (!idValue.IsString()) {
            continue;
        }
        if (GameObject* go = activeScene->FindByGuid(idValue.AsString())) {
            resolved.push_back(go->GetID());
        } else {
            ++missing;
        }
    }
    if (dryRun) {
        JsonValue result = JsonValue::MakeObject();
        result.Set("dryRun", JsonValue(true));
        result.Set("resolved", JsonValue(static_cast<int>(resolved.size())));
        result.Set("missing", JsonValue(missing));
        return Outcome::Ok(std::move(result));
    }
    // AI が選んだものは人が確かめる対象なので、畳まれた親を開いてでも Hierarchy に出す。
    editor::SelectEntities(ctx, std::move(resolved));
    JsonValue result = JsonValue::MakeObject();
    result.Set("selected", JsonValue(static_cast<int>(ctx.selectedEntities.size())));
    result.Set("missing", JsonValue(missing));
    return Outcome::Ok(std::move(result));
}

Outcome DoSceneSelectionQuery(editor::EditorContext& ctx)
{
    scene::Scene* activeScene = ctx.activeScene;
    JsonValue ids = JsonValue::MakeArray();
    if (activeScene != nullptr) {
        for (EntityID id : ctx.selectedEntities) {
            if (GameObject* go = activeScene->GetGameObject(id)) {
                ids.Push(JsonValue(go->instanceId));
            }
        }
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("ids", std::move(ids));
    return Outcome::Ok(std::move(result));
}
} // namespace

void RegisterEditorHandlers(BusHandlerTable& table)
{
    table.AddQuery("editor.catalog", [](BusCall&) { return Outcome::Ok(BuildEditorCatalog()); });
    table.AddQuery("editor.catalog.search", [](BusCall& call) { return SearchEditorCatalog(call.payload); });
    table.AddQuery("editor.state", [](BusCall& call) { return DoEditorState(call.ctx); });
    table.AddQuery("editor.undoHistory", [](BusCall& call) { return DoUndoHistory(call.ctx, call.payload); });
    table.AddQuery("console.logs", [](BusCall& call) { return DoConsoleLogs(call.ctx, call.payload); });
    table.AddQuery("scene.selection", [](BusCall& call) { return DoSceneSelectionQuery(call.ctx); });
    table.AddQuery("shader.inspect", [](BusCall& call) { return DoShaderInspect(call.ctx, call.payload); });
    table.AddQuery("shader.diagnostics", [](BusCall&) { return DoShaderCompileDiagnostics(); });
    table.AddQuery("profiler.snapshot", [](BusCall& call) { return DoProfilerSnapshot(call.ctx, call.payload); });
    table.AddQuery("build.status", [](BusCall& call) { return DoBuildStatus(call.ctx, call.payload); });
    // Operator 登録簿はメニュー・ホットキー・パレットと同じもの。AI だけに見える操作を作れない (Docs/design/editor-operator-model.md)。
    table.AddQuery("editor.op.list", [](BusCall& call) { return FromBridge(ListOperators(call.ctx, call.payload)); });
    // kind=query の Operator は read 権限で呼べるよう Query 側に置く。
    table.AddQuery("editor.op.query", [](BusCall& call) { return FromBridge(QueryOperator(call.ctx, call.payload)); });

    table.AddCommand("editor.op.invoke", [](BusCall& call) { return FromBridge(InvokeOperator(call.ctx, call.payload, call.dryRun)); });
    table.AddCommand("editor.undo", [](BusCall& call) { return DoUndoRedo(call.ctx, call.type, call.dryRun); });
    table.AddCommand("editor.redo", [](BusCall& call) { return DoUndoRedo(call.ctx, call.type, call.dryRun); });
    table.AddCommand("selection.set", [](BusCall& call) { return DoSelectionSet(call.ctx, call.payload, call.dryRun); });
    // シーンの中身の変更ではないため UndoStack へ載せない。
    table.AddCommand("build.run", [](BusCall& call) { return DoBuildRun(call.ctx, call.payload, call.dryRun); });
}

} // namespace fbzz::editor::ai::bus
