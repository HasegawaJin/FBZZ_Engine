/// @file    SceneHandlers.cpp
/// @brief   scene.* / node.* / component.* / prefab.* / material.* / physics.* のハンドラー。編集の型は Operator の対応表だけを持つ。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include "BusInternal.hpp"
#include "Op/Scene/ComponentReflection.hpp"
#include "Op/Asset/ProjectFileResolve.hpp"
#include "OperatorBacked.hpp"
#include "PayloadArgs.hpp"

#include <initializer_list>

#include "Op/Scene/SceneFileOperators.hpp"
#include <Editor/Op/OperatorGroups.hpp>

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Inspector/Authoring/ComponentDefaults.hpp>
#include <Editor/Scene/Objects/ObjectCreation.hpp>
#include <Editor/Scene/Objects/ObjectPresets.hpp>
#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Editor/Scene/Editing/SceneEditUtils.hpp>
#include <Editor/Scene/Persistence/SceneIO.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include "../../Material/MaterialAuthoringEditing.hpp"
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Prefab/PrefabInstantiate.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Project/ProjectRuntime.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

namespace {

/// @brief 反射値を検索演算子で比較する。
/// @return 型が演算子に合わない場合は false。
bool PropertyValueMatches(const JsonValue& actual, const JsonValue& expected, const std::string& op)
{
    if (op == "equals") {
        return SerializeJson(actual) == SerializeJson(expected);
    }
    if (op == "notEquals") {
        return SerializeJson(actual) != SerializeJson(expected);
    }
    if (op == "contains") {
        return actual.IsString() && expected.IsString()
            && util::StringUtils::ToLowerCopy(actual.AsString()).find(util::StringUtils::ToLowerCopy(expected.AsString())) != std::string::npos;
    }
    if (!actual.IsNumber() || !expected.IsNumber()) {
        return false;
    }
    if (op == "greater") {
        return actual.AsNumber() > expected.AsNumber();
    }
    if (op == "less") {
        return actual.AsNumber() < expected.AsNumber();
    }
    return false;
}

/// @brief 名前・タグ・状態・複数コンポーネント・反射プロパティを AND 条件で検索する。
OpResult FindSceneNodes(scene::Scene& activeScene, const JsonValue& payload)
{
    const std::string name = StringField(payload, "name");
    const std::string tag = StringField(payload, "tag");
    const std::string component = StringField(payload, "comp");
    const JsonValue* activeValue = payload.Find("active");
    const JsonValue* componentsValue = payload.Find("components");
    const JsonValue* propertiesValue = payload.Find("properties");
    if (name.empty() && tag.empty() && component.empty() && activeValue == nullptr
        && componentsValue == nullptr && propertiesValue == nullptr) {
        return OpResult::Err("BAD_ARG", "A search condition is required.");
    }

    std::vector<std::string> requiredComponents;
    // 旧 comp 入力との互換性を維持する。
    if (!component.empty()) {
        requiredComponents.push_back(component);
    }
    if (componentsValue != nullptr && componentsValue->IsArray()) {
        for (const JsonValue& value : componentsValue->AsArray()) {
            if (value.IsString()) {
                requiredComponents.push_back(value.AsString());
            }
        }
    }
    for (const std::string& required : requiredComponents) {
        if (!component_reflection::IsPublicName(required)) {
            return OpResult::Err("UNKNOWN_COMPONENT", "Unknown component: " + required);
        }
    }
    if (propertiesValue != nullptr && propertiesValue->IsArray()) {
        for (const JsonValue& filter : propertiesValue->AsArray()) {
            const std::string filterComponent = StringField(filter, "comp");
            if (!component_reflection::IsPublicName(filterComponent)) {
                return OpResult::Err("UNKNOWN_COMPONENT", "Unknown component: " + filterComponent);
            }
        }
    }

    const JsonValue* limitValue = payload.Find("limit");
    int limit = 100;
    if (limitValue && (!limitValue->TryGetInt32(limit) || limit < 1 || limit > 500)) {
        return OpResult::Err("BAD_ARG", "limit is a page size of 1..500.");
    }
    int64_t offset = 0;
    if (const JsonValue* start = payload.Find("offset"); start && (!start->TryGetInt64(offset) || offset < 0)) {
        return OpResult::Err("BAD_ARG", "offset must be an integer of 0 or more.");
    }
    const std::string nameNeedle = util::StringUtils::ToLowerCopy(name);
    JsonValue matches = JsonValue::MakeArray();
    int total = 0;

    std::function<void(GameObject*, const std::string&)> visit;
    visit = [&](GameObject* go, const std::string& parentPath) {
        if (go == nullptr) {
            return;
        }
        const std::string nodePath = parentPath.empty() ? go->name : parentPath + "/" + go->name;
        const bool nameMatches = name.empty()
            || util::StringUtils::ToLowerCopy(go->name).find(nameNeedle) != std::string::npos;
        const bool tagMatches = tag.empty() || go->tag == tag;
        const bool activeMatches = activeValue == nullptr || !activeValue->IsBool()
            || go->activeSelf() == activeValue->AsBool();
        bool componentsMatch = true;
        for (const std::string& required : requiredComponents) {
            if (!component_reflection::Inspect(*go, required).present) {
                componentsMatch = false;
                break;
            }
        }
        bool propertiesMatch = true;
        if (propertiesValue != nullptr && propertiesValue->IsArray()) {
            for (const JsonValue& filter : propertiesValue->AsArray()) {
                const std::string filterComponent = StringField(filter, "comp");
                const std::string field = StringField(filter, "field");
                const std::string op = StringField(filter, "op");
                const JsonValue* expected = filter.Find("value");
                const auto fields = component_reflection::ReadFields(*go, filterComponent);
                const JsonValue* actual = fields.has_value() ? fields->Find(field) : nullptr;
                if (actual == nullptr || expected == nullptr
                    || !PropertyValueMatches(*actual, *expected, op.empty() ? "equals" : op)) {
                    propertiesMatch = false;
                    break;
                }
            }
        }
        if (nameMatches && tagMatches && activeMatches && componentsMatch && propertiesMatch) {
            const int position = total++;
            if (position >= offset && static_cast<int>(matches.AsArray().size()) < limit) {
                JsonValue match = JsonValue::MakeObject();
                match.Set("id", JsonValue(go->instanceId));
                match.Set("name", JsonValue(go->name));
                match.Set("tag", JsonValue(go->tag));
                match.Set("active", JsonValue(go->activeSelf()));
                match.Set("activeInHierarchy", JsonValue(go->activeInHierarchy()));
                match.Set("layer", JsonValue(go->layer));
                match.Set("path", JsonValue(nodePath));
                if (GameObject* parent = go->GetParent()) {
                    match.Set("parent", JsonValue(parent->instanceId));
                }
                matches.Push(std::move(match));
            }
        }
        for (int index = 0; index < go->GetChildCount(); ++index) {
            visit(go->GetChild(index), nodePath);
        }
    };

    for (GameObject* root : activeScene.GetRootGameObjects()) {
        visit(root, "");
    }

    JsonValue result = JsonValue::MakeObject();
    const auto returned = static_cast<int64_t>(matches.AsArray().size());
    result.Set("matches", std::move(matches));
    result.Set("count", JsonValue(total));
    const bool more = offset < total && returned < total - offset;
    result.Set("offset", JsonValue(offset));
    result.Set("limit", JsonValue(limit));
    result.Set("returned", JsonValue(returned));
    result.Set("nextOffset", more ? JsonValue(offset + returned) : JsonValue{});
    result.Set("truncated", JsonValue(more));
    result.Set("sample", JsonValue("request"));
    return OkJson(std::move(result));
}

GameObject* FindColliderOwner(scene::Scene& activeScene, const physics::Collider* collider)
{
    if (collider == nullptr) {
        return nullptr;
    }
    for (GameObject& go : activeScene.GameObjects()) {
        GameObject* owner = nullptr;
        scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
            if (owner != nullptr) {
                return;
            }
            if constexpr (std::is_base_of_v<scene::ColliderComponent, T>) {
                if (T* component = go.GetComponent<T>(); component != nullptr && component->collider.get() == collider) {
                    owner = &go;
                }
            }
        });
        if (owner != nullptr) {
            return owner;
        }
    }
    return nullptr;
}

/// @brief Scene の比較に必要な安定 ID・Transform・公開 Component を正規化して返す。
JsonValue BuildSceneSnapshot(scene::Scene& activeScene)
{
    JsonValue nodes = JsonValue::MakeArray();
    int generatedCount = 0;
    for (GameObject& go : activeScene.GameObjects()) {
        // ランタイム生成物は保存されず再生状態で差分が出るため snapshot 対象外。
        if (go.IsRuntimeGenerated()) {
            ++generatedCount;
            continue;
        }
        JsonValue node = JsonValue::MakeObject();
        node.Set("id", JsonValue(go.instanceId));
        node.Set("name", JsonValue(go.name));
        node.Set("tag", JsonValue(go.tag));
        node.Set("active", JsonValue(go.activeSelf()));
        node.Set("activeInHierarchy", JsonValue(go.activeInHierarchy()));
        node.Set("layer", JsonValue(go.layer));
        if (GameObject* parent = go.GetParent()) {
            node.Set("parent", JsonValue(parent->instanceId));
        }

        JsonValue transform = JsonValue::MakeObject();
        transform.Set("position", VectorToJson(go.transform.position));
        transform.Set("rotation", QuaternionToJson(go.transform.rotation));
        transform.Set("scale", VectorToJson(go.transform.scale));
        transform.Set("worldPosition", VectorToJson(go.transform.worldPosition));
        node.Set("transform", std::move(transform));
        node.Set("components", component_reflection::Snapshot(go));
        nodes.Push(std::move(node));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("nodes", std::move(nodes));
    result.Set("count", JsonValue(static_cast<int>(activeScene.GameObjectCount()) - generatedCount));
    // 除外件数は出す。snapshot に無いことを不整合と読ませないため。
    if (generatedCount > 0) {
        result.Set("excludedGenerated", JsonValue(generatedCount));
    }
    return result;
}

JsonValue PhysicsHitToJson(scene::Scene& activeScene, const physics::RaycastHit& hit)
{
    JsonValue result = JsonValue::MakeObject();
    result.Set("point", VectorToJson(hit.point));
    result.Set("normal", VectorToJson(hit.normal));
    result.Set("distance", JsonValue(hit.distance));
    if (GameObject* owner = FindColliderOwner(activeScene, hit.collider)) {
        result.Set("id", JsonValue(owner->instanceId));
        result.Set("name", JsonValue(owner->name));
    }
    return result;
}

OpResult DoPhysicsRaycast(editor::EditorContext& ctx, const JsonValue& payload)
{
    if (ctx.runtime == nullptr || ctx.activeScene == nullptr) {
        return OpResult::Err("NO_PHYSICS", "Physics World or Scene is not set.");
    }
    math::Vector3 origin;
    math::Vector3 direction;
    if (!ReadVec3(payload, "origin", origin) || !ReadVec3(payload, "direction", direction)) {
        return OpResult::Err("BAD_ARG", "origin / direction are required.");
    }
    if (direction.LengthSq() <= 0.00000001f) {
        return OpResult::Err("BAD_ARG", "direction cannot be a zero vector.");
    }
    const JsonValue* distanceValue = payload.Find("maxDistance");
    const float maxDistance = distanceValue != nullptr && distanceValue->IsNumber()
        ? static_cast<float>(distanceValue->AsNumber()) : 0.0f;
    if (maxDistance <= 0.0f) {
        return OpResult::Err("BAD_ARG", "maxDistance must be a positive number.");
    }

    physics::RaycastHit hit{};
    const JsonValue* radiusValue = payload.Find("sphereRadius");
    const bool useSphere = radiusValue != nullptr && radiusValue->IsNumber();
    const bool didHit = useSphere
        ? ctx.runtime->GetPhysicsWorld().Query().SphereCast(origin, static_cast<float>(radiusValue->AsNumber()), direction.Normalized(), maxDistance, hit)
        : ctx.runtime->GetPhysicsWorld().Query().Raycast(origin, direction.Normalized(), maxDistance, hit);
    JsonValue result = JsonValue::MakeObject();
    result.Set("hit", JsonValue(didHit));
    if (didHit) {
        result.Set("result", PhysicsHitToJson(*ctx.activeScene, hit));
    }
    return OkJson(std::move(result));
}

OpResult DoPhysicsOverlapSphere(editor::EditorContext& ctx, const JsonValue& payload)
{
    if (ctx.runtime == nullptr || ctx.activeScene == nullptr) {
        return OpResult::Err("NO_PHYSICS", "Physics World or Scene is not set.");
    }
    math::Vector3 center;
    if (!ReadVec3(payload, "center", center)) {
        return OpResult::Err("BAD_ARG", "center is required.");
    }
    const JsonValue* radiusValue = payload.Find("radius");
    const float radius = radiusValue != nullptr && radiusValue->IsNumber()
        ? static_cast<float>(radiusValue->AsNumber()) : 0.0f;
    if (radius <= 0.0f) {
        return OpResult::Err("BAD_ARG", "radius must be a positive number.");
    }

    JsonValue matches = JsonValue::MakeArray();
    std::vector<std::string> emittedIds;
    for (const physics::ColliderInstance* instance : ctx.runtime->GetPhysicsWorld().Query().OverlapSphere(center, radius)) {
        if (instance == nullptr) {
            continue;
        }
        GameObject* owner = FindColliderOwner(*ctx.activeScene, instance->collider);
        if (owner == nullptr || std::find(emittedIds.begin(), emittedIds.end(), owner->instanceId) != emittedIds.end()) {
            continue;
        }
        emittedIds.push_back(owner->instanceId);
        JsonValue match = JsonValue::MakeObject();
        match.Set("id", JsonValue(owner->instanceId));
        match.Set("name", JsonValue(owner->name));
        match.Set("isTrigger", JsonValue(instance->isTrigger));
        match.Set("layer", JsonValue(instance->layer));
        matches.Push(std::move(match));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("matches", std::move(matches));
    result.Set("count", JsonValue(static_cast<int>(emittedIds.size())));
    return OkJson(std::move(result));
}

JsonValue CollisionEventToJson(scene::Scene& activeScene, const physics::CollisionEvent& event)
{
    JsonValue result = JsonValue::MakeObject();
    result.Set("point", VectorToJson(event.point));
    result.Set("normal", VectorToJson(event.normal));
    result.Set("depth", JsonValue(event.depth));
    result.Set("trigger", JsonValue(event.isTrigger));
    if (GameObject* ownerA = FindColliderOwner(activeScene, event.colliderA)) {
        result.Set("a", JsonValue(ownerA->instanceId));
        result.Set("aName", JsonValue(ownerA->name));
    }
    if (GameObject* ownerB = FindColliderOwner(activeScene, event.colliderB)) {
        result.Set("b", JsonValue(ownerB->instanceId));
        result.Set("bName", JsonValue(ownerB->name));
    }
    return result;
}

OpResult DoPhysicsEvents(editor::EditorContext& ctx)
{
    if (ctx.runtime == nullptr || ctx.activeScene == nullptr) {
        return OpResult::Err("NO_PHYSICS", "Physics World or Scene is not set.");
    }
    const physics::World& world = ctx.runtime->GetPhysicsWorld();
    JsonValue enter = JsonValue::MakeArray();
    JsonValue stay = JsonValue::MakeArray();
    JsonValue exit = JsonValue::MakeArray();
    for (const auto& event : world.GetEnterEvents()) {
        enter.Push(CollisionEventToJson(*ctx.activeScene, event));
    }
    for (const auto& event : world.GetStayEvents()) {
        stay.Push(CollisionEventToJson(*ctx.activeScene, event));
    }
    for (const auto& event : world.GetExitEvents()) {
        exit.Push(CollisionEventToJson(*ctx.activeScene, event));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("enter", std::move(enter));
    result.Set("stay", std::move(stay));
    result.Set("exit", std::move(exit));
    return OkJson(std::move(result));
}

OpResult DoMaterialInspect(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* sourceScene = ctx.activeScene;
    if (!sourceScene) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    const uint64_t sourceGeneration = sourceScene->GetRenderSceneGeneration();
    const std::string id = StringField(payload, "id");
    GameObject* go = sourceScene->FindByGuid(id);
    if (!go) {
        return OpResult::Err("NODE_NOT_FOUND", "NodeId not found: " + id);
    }
    auto* material = go->GetComponent<scene::MaterialComponent>();
    if (!material) {
        return OpResult::Err("NOT_PRESENT", "MaterialComponent is not attached.");
    }
    const auto sourceAuthoring = material->ReadAuthoring();
    (void)material->SyncMaterialAsset();
    if (ctx.activeScene != sourceScene || sourceScene->GetRenderSceneGeneration() != sourceGeneration) {
        return OpResult::Err("CONFLICT", "Material source scene changed while resolving its asset");
    }
    go = sourceScene->FindByGuid(id);
    material = go ? go->GetComponent<scene::MaterialComponent>() : nullptr;
    if (!material || material->ReadAuthoring() != sourceAuthoring) {
        return OpResult::Err("CONFLICT", "Material authoring owner changed while resolving its asset");
    }
    const auto materialHandle = material->GetMaterialAsset();
    const bool enabled = material->enabled;
    const auto assetSnapshot = asset::ReadMaterialAuthoring(materialHandle);
    const std::string shaderPath = assetSnapshot ? assetSnapshot->Data().shaderPath : std::string{};
    if (ctx.activeScene != sourceScene || sourceScene->GetRenderSceneGeneration() != sourceGeneration) {
        return OpResult::Err("CONFLICT", "Material source scene changed while reading its asset");
    }
    go = sourceScene->FindByGuid(id);
    material = go ? go->GetComponent<scene::MaterialComponent>() : nullptr;
    if (!material || material->ReadAuthoring() != sourceAuthoring || material->GetMaterialAsset() != materialHandle) {
        return OpResult::Err("CONFLICT", "Material authoring owner changed while reading its asset");
    }
    JsonValue overrides = JsonValue::MakeObject();
    for (const auto& [name, values] : sourceAuthoring->Data().paramOverrides) {
        JsonValue value = JsonValue::MakeArray();
        for (float element : values) {
            value.Push(JsonValue(element));
        }
        overrides.Set(name, std::move(value));
    }
    for (const auto& [name, values] : sourceAuthoring->Data().integerParamOverrides) {
        JsonValue value = JsonValue::MakeArray();
        for (const int64_t element : values) {
            value.Push(JsonValue(static_cast<double>(element)));
        }
        overrides.Set(name, std::move(value));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("id", JsonValue(id));
    result.Set("materialPath", JsonValue(sourceAuthoring->Data().materialPath));
    result.Set("shaderPath", JsonValue(shaderPath));
    result.Set("enabled", JsonValue(enabled));
    result.Set("overrides", std::move(overrides));
    return OkJson(std::move(result));
}

void AddValidationIssue(JsonValue& issues, const char* severity, const char* code,
                        const GameObject& go, std::string message)
{
    JsonValue issue = JsonValue::MakeObject();
    issue.Set("severity", JsonValue(severity));
    issue.Set("code", JsonValue(code));
    issue.Set("id", JsonValue(go.instanceId));
    issue.Set("name", JsonValue(go.name));
    issue.Set("message", JsonValue(std::move(message)));
    issues.Push(std::move(issue));
}

OpResult DoSceneValidate(editor::EditorContext& ctx)
{
    namespace fs = std::filesystem;
    if (ctx.activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    JsonValue issues = JsonValue::MakeArray();
    std::unordered_map<std::string, std::vector<GameObject*>> names;
    std::unordered_set<std::string> guids;
    int errors = 0;
    int warnings = 0;
    for (GameObject& go : ctx.activeScene->GameObjects()) {
        names[util::StringUtils::ToLowerCopy(go.name)].push_back(&go);
        if (go.instanceId.empty() || !guids.insert(go.instanceId).second) {
            AddValidationIssue(issues, "error", "DUPLICATE_OR_EMPTY_ID", go, "NodeId is empty or duplicated.");
            ++errors;
        }
        if (!math::IsFinite(go.transform.position) || !math::IsFinite(go.transform.rotation)
            || !math::IsFinite(go.transform.scale) || !math::IsFinite(go.transform.worldPosition)) {
            AddValidationIssue(issues, "error", "NON_FINITE_TRANSFORM", go, "Transform contains NaN or Infinity.");
            ++errors;
        }
        if (std::abs(go.transform.scale.x) < 0.000001f || std::abs(go.transform.scale.y) < 0.000001f
            || std::abs(go.transform.scale.z) < 0.000001f) {
            AddValidationIssue(issues, "warning", "ZERO_SCALE", go, "Transform scale contains 0.");
            ++warnings;
        }
        if (!go.prefabAssetPath.empty()) {
            fs::path prefabPath;
            std::string relative;
            const std::string resolvedPrefab = scene::ResolvePrefabAssetPath(go.prefabAssetPath, ctx.projectRoot);
            if (resolvedPrefab.empty() || !ResolveProjectFile(ctx, resolvedPrefab, prefabPath, relative)
                || !fs::is_regular_file(prefabPath)) {
                AddValidationIssue(issues, "error", "BROKEN_PREFAB", go, "Prefab reference not found: " + go.prefabAssetPath);
                ++errors;
            }
        }
        if (auto* material = go.GetComponent<scene::MaterialComponent>(); material != nullptr && !material->GetMaterialPath().empty()) {
            const auto materialPath = asset::AssetManager::ResolveAssetPath(material->GetMaterialPath());
            std::error_code ec;
            if (materialPath.empty() || !fs::is_regular_file(util::path_util::FromUtf8(materialPath), ec)) {
                AddValidationIssue(issues, "error", "BROKEN_MATERIAL", go, "Material reference not found: " + material->GetMaterialPath());
                ++errors;
            }
        }
        if (auto* animator = go.GetComponent<scene::AnimatorComponent>(); animator != nullptr && !animator->controllerPath.empty()) {
            fs::path controllerPath;
            std::string relative;
            if (!ResolveProjectFile(ctx, animator->controllerPath, controllerPath, relative) || !fs::is_regular_file(controllerPath)) {
                AddValidationIssue(issues, "error", "BROKEN_ANIMATOR_CONTROLLER", go, "Animator Controller not found: " + animator->controllerPath);
                ++errors;
            }
        }
    }
    for (const auto& [name, objects] : names) {
        if (name.empty() || objects.size() < 2) {
            continue;
        }
        for (const GameObject* go : objects) {
            AddValidationIssue(issues, "warning", "DUPLICATE_NAME", *go, "There are multiple identical hierarchy names: " + go->name);
            ++warnings;
        }
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("issues", std::move(issues));
    result.Set("errors", JsonValue(errors));
    result.Set("warnings", JsonValue(warnings));
    result.Set("valid", JsonValue(errors == 0));
    return OkJson(std::move(result));
}

/// @note mutating Command は `ICommand` へ変換してから Undo に載せる (ここでは実行しない)。失敗時は nullptr + err。
/// @note createdSink は生成系 Command が代表ルートの instanceId を書き込む先。detailSink は改名や budget 引き上げなど
/// @note 「適用の副作用」を応答へ伝える先で、黙って起きる変更は必ずここへ載せる。

/// @name ワールドオーサリング (Scene 入出力 / Terrain / NavMesh / Environment / Audio / UI / Build)
/// @note 地形・NavMesh・空と光の設定はブラシとベイクでしか変えられず component.set では読めないため、ここに集約する。

/// @brief projectRoot 配下を走査して `.scene` を列挙する。
/// @note AI は「今開いているシーン」以外を知る手段が無いため列挙する。Library/Baked は生成物として除外 (asset.list と同じ方針)。
OpResult DoSceneList(editor::EditorContext& ctx)
{
    namespace fs = std::filesystem;
    if (ctx.projectRoot.empty()) {
        return OpResult::Err("NO_PROJECT", "projectRoot is not set.");
    }
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(fs::path(ctx.projectRoot), ec);
    if (ec) {
        return OpResult::Err("BAD_PATH", "Failed to resolve projectRoot.");
    }

    const fs::path currentPath = ctx.currentScenePath.empty()
        ? fs::path{} : fs::weakly_canonical(fs::path(ctx.currentScenePath), ec);
    ec.clear();

    JsonValue scenes = JsonValue::MakeArray();
    std::string currentRelative;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        const fs::path& path = it->path();
        if (it->is_directory(ec)) {
            // 生成物・VCS ディレクトリへは降りない (走査時間と応答量を無駄にする)。
            const std::string name = path.filename().string();
            if (name == "Library" || name == "Baked" || name == ".git" || name == "node_modules") {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (asset::ClassifyAssetExtension(util::path_util::ToUtf8(path.extension())) != asset::AssetKind::Scene) {
            continue;
        }
        const fs::path relative = fs::relative(path, root, ec);
        if (ec) {
            ec.clear();
            continue;
        }
        const bool isCurrent = !currentPath.empty() && path == currentPath;
        if (isCurrent) {
            currentRelative = relative.generic_string();
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("path", JsonValue(relative.generic_string()));
        entry.Set("name", JsonValue(path.stem().string()));
        entry.Set("sizeBytes", JsonValue(static_cast<int>(fs::file_size(path, ec))));
        ec.clear();
        if (isCurrent) {
            entry.Set("isCurrent", JsonValue(true));
        }
        scenes.Push(std::move(entry));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("count", JsonValue(static_cast<int>(scenes.AsArray().size())));
    result.Set("current", JsonValue(currentRelative));
    // dirty のときは scene.open が拒否される。先に知れないと 1 往復無駄になる。
    result.Set("dirty", JsonValue(ctx.sceneDirty));
    result.Set("prefabEditMode", JsonValue(ctx.InPrefabEditMode()));
    result.Set("scenes", std::move(scenes));
    return OkJson(std::move(result));
}

/// @name Add Object プリセット

/// @brief Hierarchy の Add Object メニューと同じ登録表を返す。
/// @note 自力で組み立てさせると毎回中身が変わり、人が置いた Cube と AI が置いた Cube が別物になる。
OpResult DoPresetCatalog(const JsonValue& payload)
{
    const std::string category = util::StringUtils::ToLowerCopy(StringField(payload, "category"));
    JsonValue presets = JsonValue::MakeArray();
    for (const editor::ObjectPreset& preset : editor::ObjectPresetCatalog()) {
        if (!category.empty() && util::StringUtils::ToLowerCopy(std::string(preset.category)) != category) {
            continue;
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("id", JsonValue(std::string(preset.id)));
        entry.Set("category", JsonValue(std::string(preset.category)));
        entry.Set("label", JsonValue(std::string(preset.label)));
        entry.Set("description", JsonValue(std::string(preset.description)));
        presets.Push(std::move(entry));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("count", JsonValue(static_cast<int>(presets.AsArray().size())));
    result.Set("presets", std::move(presets));
    return OkJson(std::move(result));
}

OpResult DoSceneTreeQuery(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    OpResult outcome = OpResult::Err("UNKNOWN", "Unsupported request.");
    if (activeScene == nullptr) {
        outcome = OpResult::Err("NO_SCENE", "No active scene.");
    } else {
        // includeGenerated: 実行時に作られた GO (VFX ノード実体、Water splash) をツリーへ含めるか。既定は含めない。
        // 生成物は編集しても保存されないため、混ぜると context を無駄に消費するだけの編集を誘発する。
        const JsonValue* includeValue = payload.Find("includeGenerated");
        const bool includeGenerated = includeValue != nullptr && includeValue->AsBool();
        struct Builder {
            static JsonValue Node(GameObject* go, bool includeGenerated) {
                JsonValue node = JsonValue::MakeObject();
                node.Set("id", JsonValue(go->instanceId));
                node.Set("name", JsonValue(go->name));
                node.Set("tag", JsonValue(go->tag));
                node.Set("active", JsonValue(go->activeSelf()));
                node.Set("activeInHierarchy", JsonValue(go->activeInHierarchy()));
                node.Set("layer", JsonValue(go->layer));
                // 生成物を含める指定のときだけ印を付ける。既定応答では常に false になるため出さず冗長さを避ける。
                if (includeGenerated && go->IsRuntimeGenerated()) {
                    node.Set("runtimeGenerated", JsonValue(true));
                }
                JsonValue children = JsonValue::MakeArray();
                int hiddenGenerated = 0;
                for (int i = 0; i < go->GetChildCount(); ++i) {
                    GameObject* child = go->GetChild(i);
                    if (child == nullptr) {
                        continue;
                    }
                    if (!includeGenerated && child->IsRuntimeGenerated()) {
                        ++hiddenGenerated;
                        continue;
                    }
                    children.Push(Node(child, includeGenerated));
                }
                node.Set("children", std::move(children));
                // 「出ていない = 存在しない」と読ませないための件数。
                if (hiddenGenerated > 0) {
                    node.Set("hiddenGeneratedChildren", JsonValue(hiddenGenerated));
                }
                return node;
            }
        };
        JsonValue roots = JsonValue::MakeArray();
        for (GameObject* go : activeScene->GetRootGameObjects()) {
            if (go == nullptr) {
                continue;
            }
            if (!includeGenerated && go->IsRuntimeGenerated()) {
                continue;
            }
            roots.Push(Builder::Node(go, includeGenerated));
        }
        JsonValue result = JsonValue::MakeObject();
        result.Set("roots", std::move(roots));
        result.Set("includeGenerated", JsonValue(includeGenerated));
        outcome = OkJson(std::move(result));
    }
    return outcome;
}

OpResult DoNodeComponentsQuery(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    OpResult outcome = OpResult::Err("UNKNOWN", "Unsupported request.");
    const std::string nodeId = StringField(payload, "id");
    GameObject* go = (activeScene != nullptr) ? activeScene->FindByGuid(nodeId) : nullptr;
    if (go == nullptr) {
        outcome = OpResult::Err("NODE_NOT_FOUND", "NodeId not found: " + nodeId);
    } else {
        JsonValue result = JsonValue::MakeObject();
        result.Set("id", JsonValue(nodeId));
        result.Set("name", JsonValue(go->name));
        result.Set("tag", JsonValue(go->tag));
        result.Set("active", JsonValue(go->activeSelf()));
        result.Set("activeInHierarchy", JsonValue(go->activeInHierarchy()));
        result.Set("layer", JsonValue(go->layer));
        result.Set("components", component_reflection::Snapshot(*go, true));
        result.Set("scripts", InspectScriptList(*go));
        outcome = OkJson(std::move(result));
    }
    return outcome;
}
} // namespace

namespace {

/// @name Operator への対応表
/// 編集の実体と検証は Operator が持つ。ここは payload のキーを Operator の引数名へ写す行だけを並べる。
/// @{

constexpr OperatorArgBinding RENAME_ARGUMENTS[] = { {"id", "node"}, {"name", "name"} };
constexpr OperatorArgBinding SET_ACTIVE_ARGUMENTS[] = { {"id", "node"}, {"active", "active"} };
constexpr OperatorArgBinding SET_TAG_ARGUMENTS[] = { {"id", "node"}, {"tag", "tag"} };
constexpr OperatorArgBinding SET_LAYER_ARGUMENTS[] = { {"id", "node"}, {"layer", "layer"} };
/// @brief payload の文字列を引数へ写す。無い・文字列でない値は空文字列として写す (バスの StringField と同じ寛容さ)。
/// @note 存在や形式の検証と失敗の文言は Operator の exec が持つ。ここで弾くと応答コードが変わってしまう。
void CopyStrings(const JsonValue& payload, OpArgs& args, std::initializer_list<OperatorArgBinding> keys)
{
    for (const OperatorArgBinding& key : keys) {
        CopyString(payload, key.payloadKey, args, key.parameter);
    }
}

bool ReadNodeOnlyArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"id", "node"} });
    return true;
}

bool ReadDuplicateArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"id", "node"}, {"parent", "parent"}, {"name", "name"} });
    return true;
}

bool ReadReparentArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"id", "node"}, {"parent", "parent"} });
    CopyInt(payload, "index", args, "index");
    return true;
}

/// @brief pos / rot / scale は長さ 3 の数値配列だけを写す。
/// @note あるのに読めないキーは BAD_ARG だが、対象の検証 (NO_SCENE → NODE_NOT_FOUND) より後に返すため、ここで同じ順に確かめてから返す。
bool ReadTransformArguments(const editor::EditorContext& ctx, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult& err)
{
    CopyStrings(payload, args, { {"id", "node"} });
    bool malformed = false;
    for (const char* key : { "pos", "rot", "scale" }) {
        math::Vector3 value;
        if (ReadVec3(payload, key, value)) {
            args.Set(key, value);
        } else if (payload.Find(key) != nullptr) {
            malformed = true;
        }
    }
    if (!malformed) {
        return true;
    }
    if (ctx.activeScene == nullptr) {
        err = OpResult::Err("NO_SCENE", "No active scene.");
    } else if (const std::string id = StringField(payload, "id"); ctx.activeScene->FindByGuid(id) == nullptr) {
        err = OpResult::Err("NODE_NOT_FOUND", "NodeId not found: " + id);
    } else {
        err = OpResult::Err("BAD_ARG", "pos/rot/scale must be numeric arrays of length 3.");
    }
    return false;
}

bool ReadComponentNameArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"id", "node"}, {"comp", "comp"} });
    return true;
}

bool ReadComponentSetArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"id", "node"}, {"comp", "comp"}, {"field", "field"} });
    CopyData(payload, "value", args, "value");
    return true;
}

bool ReadMaterialAssignArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"id", "node"}, {"path", "path"} });
    return true;
}

bool ReadMaterialOverrideArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"id", "node"}, {"parameter", "parameter"} });
    CopyData(payload, "value", args, "value");
    return true;
}

bool ReadMaterialShaderArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"path", "path"}, {"shaderPath", "shaderPath"} });
    return true;
}

/// @brief ids は配列のときだけ写す (配列でなければ現在の選択を使う)。
bool ReadPrefabCreateArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"path", "path"} });
    if (const JsonValue* ids = payload.Find("ids"); ids != nullptr && ids->IsArray()) {
        args.Set("ids", JsonToOpData(*ids));
    }
    return true;
}

bool ReadPrefabInstantiateArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyStrings(payload, args, { {"path", "path"}, {"parent", "parent"} });
    return true;
}

/// @brief node.create / preset.create に共通の引数。親の存在は Operator が診断する。バスの生成はルートでも注視点へ置かない。
bool ReadCreateCommon(const editor::EditorContext& ctx, const JsonValue& payload, OpArgs& args, OpResult& err)
{
    if (ctx.activeScene == nullptr) {
        err = OpResult::Err("NO_SCENE", "No active scene.");
        return false;
    }
    CopyString(payload, "parent", args, "parent");
    CopyString(payload, "name", args, "name");
    args.Set("placeInView", false);
    return true;
}

bool ReadNodeCreateArguments(const editor::EditorContext& ctx, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult& err)
{
    return ReadCreateCommon(ctx, payload, args, err);
}

bool ReadPresetCreateArguments(const editor::EditorContext& ctx, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult& err)
{
    if (!ReadCreateCommon(ctx, payload, args, err)) {
        return false;
    }
    CopyString(payload, "preset", args, "preset");
    CopyVec3(payload, "position", args, "position");
    return true;
}

/// @brief scene.open / scene.save の引数。バスは常にダイアログを開かない直接実行を求める。
bool ReadSceneFileArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload, OpArgs& args, OpResult&)
{
    CopyString(payload, "path", args, "path");
    CopyBoolIfPresent(payload, "discardUnsaved", args, "discardUnsaved");
    args.Set("immediate", true);
    return true;
}

constexpr OperatorBinding NODE_PROPERTY_BINDINGS[] = {
    {"node.rename",    "node.rename",     RENAME_ARGUMENTS,     &RegisterNodeRenameOperator,     "The name does not change: ", "name"},
    {"node.setActive", "node.set_active", SET_ACTIVE_ARGUMENTS, &RegisterNodePropertyOperators},
    {"node.setTag",    "node.set_tag",    SET_TAG_ARGUMENTS,    &RegisterNodePropertyOperators},
    {"node.setLayer",  "node.set_layer",  SET_LAYER_ARGUMENTS,  &RegisterNodePropertyOperators},
};

/// @brief GameObject・コンポーネント・マテリアル・Prefab の編集。登録関数は Operator 側の配置 (RegisterNodeOperators / RegisterInspectorOperators) に合わせる。
constexpr OperatorBinding SCENE_EDIT_BINDINGS[] = {
    {"node.delete",               "node.delete",               {}, &RegisterNodeOperators,      nullptr, nullptr, &ReadNodeOnlyArguments},
    {"node.duplicate",            "node.duplicate",            {}, &RegisterNodeOperators,      nullptr, nullptr, &ReadDuplicateArguments,          true},
    {"node.reparent",             "node.reparent",             {}, &RegisterNodeOperators,      nullptr, nullptr, &ReadReparentArguments},
    {"transform.set",             "transform.set",             {}, &RegisterNodeOperators,      nullptr, nullptr, &ReadTransformArguments},
    {"prefab.create",             "prefab.create",             {}, &RegisterNodeOperators,      nullptr, nullptr, &ReadPrefabCreateArguments,       true},
    {"prefab.apply",              "prefab.apply",              {}, &RegisterNodeOperators,      nullptr, nullptr, &ReadNodeOnlyArguments},
    {"prefab.revert",             "prefab.revert",             {}, &RegisterNodeOperators,      nullptr, nullptr, &ReadNodeOnlyArguments},
    {"prefab.instantiate",        "prefab.instantiate_asset",  {}, &RegisterNodeOperators,      nullptr, nullptr, &ReadPrefabInstantiateArguments,  true},
    {"component.add",             "component.add",             {}, &RegisterInspectorOperators, nullptr, nullptr, &ReadComponentNameArguments},
    {"component.remove",          "component.remove",          {}, &RegisterInspectorOperators, nullptr, nullptr, &ReadComponentNameArguments},
    {"component.set",             "component.set_field",       {}, &RegisterInspectorOperators, nullptr, nullptr, &ReadComponentSetArguments},
    {"material.assign",           "material.assign",           {}, &RegisterInspectorOperators, nullptr, nullptr, &ReadMaterialAssignArguments},
    {"material.override",         "material.set_override",     {}, &RegisterInspectorOperators, nullptr, nullptr, &ReadMaterialOverrideArguments},
    {"material.asset.setShader",  "material.asset.set_shader", {}, &RegisterInspectorOperators, nullptr, nullptr, &ReadMaterialShaderArguments},
};

/// @brief Create メニューと同じ生成 Operator (node.create_empty / node.create_preset) を呼ぶ型。
constexpr OperatorBinding CREATE_BINDINGS[] = {
    {"node.create",   "node.create_empty",  {}, &RegisterNodeOperators, nullptr, nullptr, &ReadNodeCreateArguments,   true},
    {"preset.create", "node.create_preset", {}, &RegisterNodeOperators, nullptr, nullptr, &ReadPresetCreateArguments, true},
};

constexpr OperatorBinding SCENE_FILE_BINDINGS[] = {
    {"scene.open", "scene.open", {}, &RegisterSceneFileOperators, nullptr, nullptr, &ReadSceneFileArguments},
    {"scene.save", "scene.save", {}, &RegisterSceneFileOperators, nullptr, nullptr, &ReadSceneFileArguments},
};

/// @}

} // namespace

void RegisterSceneHandlers(BusHandlerTable& table)
{
    table.AddQuery("scene.tree", [](BusCall& call) { return DoSceneTreeQuery(call.ctx, call.payload); });
    table.AddQuery("scene.find", [](BusCall& call) {
        if (call.ctx.activeScene == nullptr) {
            return OpResult::Err("NO_SCENE", "No active scene.");
        }
        return FindSceneNodes(*call.ctx.activeScene, call.payload);
    });
    table.AddQuery("scene.snapshot", [](BusCall& call) {
        if (call.ctx.activeScene == nullptr) {
            return OpResult::Err("NO_SCENE", "No active scene.");
        }
        return OkJson(BuildSceneSnapshot(*call.ctx.activeScene));
    });
    table.AddQuery("scene.validate", [](BusCall& call) { return DoSceneValidate(call.ctx); });
    table.AddQuery("scene.list", [](BusCall& call) { return DoSceneList(call.ctx); });
    table.AddQuery("node.components", [](BusCall& call) { return DoNodeComponentsQuery(call.ctx, call.payload); });
    table.AddQuery("material.inspect", [](BusCall& call) { return DoMaterialInspect(call.ctx, call.payload); });
    table.AddQuery("physics.raycast", [](BusCall& call) { return DoPhysicsRaycast(call.ctx, call.payload); });
    table.AddQuery("physics.overlapSphere", [](BusCall& call) { return DoPhysicsOverlapSphere(call.ctx, call.payload); });
    table.AddQuery("physics.events", [](BusCall& call) { return DoPhysicsEvents(call.ctx); });
    table.AddQuery("preset.catalog", [](BusCall& call) { return DoPresetCatalog(call.payload); });

    // シーンの入出力は Undo でシーンが閉じる方が事故になるため UndoStack へ載せない (直接実行)。
    AddOperatorCommands(table, SCENE_FILE_BINDINGS);
    AddOperatorBuilders(table, NODE_PROPERTY_BINDINGS);
    AddOperatorBuilders(table, SCENE_EDIT_BINDINGS);
    AddOperatorBuilders(table, CREATE_BINDINGS);
}

} // namespace fbzz::editor::ai::bus
