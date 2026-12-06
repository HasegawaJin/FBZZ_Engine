/// @file    SceneSerializer.cpp
/// @brief   TOML ベースの Scene 保存・復元。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note GameObject 階層と登録済み Component を .fbzz へ書き出す。
/// @note ロード時は既存 Scene をクリアしてから復元する。
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include "SceneLoadWork.hpp"
#include "SceneAnimationCodec.hpp"
#include "SceneCodecSupport.hpp"
#include "SceneScriptCodec.hpp"
#include "SceneRigCodec.hpp"
#include "SceneTerrainWaterCodec.hpp"
#include "SceneVisualCodec.hpp"
#include "SceneFlowFieldCodec.hpp"
#include "SceneNavigationCodec.hpp"
#include "ScenePhysicsCodec.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Engine/Core/Memory/Allocators/MakeUnique.hpp>
#include <Engine/Scene/Serialization/TomlReflector.hpp>
#include <cstddef>
#include <vector>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Prefab/PrefabInstantiate.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>
#include <Engine/Scene/Environment/SceneEnvironment.hpp>
#include <Engine/Scene/Fields/FlowField.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Rendering/PostProcessVolumeComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/Physics/VolumeComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Environment/SunMoonRenderer.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Physics/CharacterControllerComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Animation/IKTargetReferences.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSensorComponent.hpp>
#include <Engine/Scene/Terrain/TerrainAssetSerializer.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceGeometry.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Input/KeyCode.hpp>
#include <Engine/Core/Diagnostics/Logger.hpp>
#include <Engine/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/Geometry/PrimitiveMesh.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterAssetCodec.hpp>
#include <Engine/Util/Files/FileSystem.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include "../../Util/Files/TomlFloatNormalization.hpp"
#include <toml++/toml.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <cctype>
#include <cassert>

namespace fbzz::scene {

namespace {

std::size_t CountSceneObjects(const toml::array& objects, bool skipRuntimeNames)
{
    std::size_t count = 0;
    for (const auto& item : objects) {
        const auto* object = item.as_table();
        if (!object) {
            continue;
        }
        const std::string name = (*object)["name"].value_or(std::string{"GameObject"});
        if (skipRuntimeNames && name.starts_with("__")) {
            continue;
        }
        ++count;
    }
    return count;
}

/// @note Prefab の GUID と適用済み定義は編集の正本なので、コンポーネント用のパス復号から外す。
/// @note C# 設定は managed codec が GUID 値を所有するため、native のアセットパス変換を適用しない。
/// @see Docs/design/prefab-safety.md
/// @see Docs/design/csharp-authoring.md 型付きアセット参照。
template<typename Fn>
void TransformSceneAssetRefs(toml::table& document, const Fn& transform)
{
    struct PrefabMetadata {
        toml::table* object;
        std::optional<std::string> assetPath;
        std::optional<std::string> sourceSnapshot;
    };
    std::vector<PrefabMetadata> metadata;
    std::vector<std::pair<toml::table*, toml::table>> managedSettings;
    if (auto* objects = document["gameobjects"].as_array()) {
        for (auto& item : *objects) {
            auto* object = item.as_table();
            if (!object) {
                continue;
            }
            const auto detach = [object](const char* key) -> std::optional<std::string> {
                auto* value = (*object)[key].as_string();
                if (!value) {
                    return std::nullopt;
                }
                std::string text = std::move(value->get());
                object->erase(key);
                return text;
            };
            const auto* assetPath = (*object)["prefabAssetPath"].as_string();
            auto path = assetPath && !assetPath->get().empty() ? detach("prefabAssetPath") : std::nullopt;
            auto snapshot = detach("prefabSourceSnapshot");
            if (path || snapshot) {
                metadata.push_back({object, std::move(path), std::move(snapshot)});
            }
            if (auto* scripts = (*object)["ScriptComponents"].as_array()) {
                for (auto& entry : *scripts) {
                    auto* script = entry.as_table();
                    if (!script) {
                        continue;
                    }
                    const auto type = (*script)["type"].value<std::string>();
                    if (!type || (!type->starts_with("cs:") && !type->starts_with("cs-internal:"))) {
                        continue;
                    }
                    if (auto* settings = (*script)["fields"].as_table()) {
                        managedSettings.emplace_back(script, std::move(*settings));
                        script->erase("fields");
                    }
                }
            }
        }
    }
    transform(document);
    std::unordered_map<std::string, std::string> canonicalPaths;
    for (auto& [object, path, snapshot] : metadata) {
        if (path) {
            if (asset::AssetDatabase::IsGuidRef(*path)) {
                object->insert("prefabAssetPath", std::move(*path));
            }
            else {
                auto [entry, inserted] = canonicalPaths.try_emplace(*path);
                if (inserted) {
                    entry->second = CanonicalPrefabAssetRef(*path);
                }
                object->insert("prefabAssetPath", entry->second);
            }
        }
        if (snapshot) {
            object->insert("prefabSourceSnapshot", std::move(*snapshot));
        }
    }
    for (auto& [script, fields] : managedSettings) {
        script->insert("fields", std::move(fields));
    }
}

/// @note 値型 ⇔ TOML 配列の変換は util 共通版を使う (Engine/Scene/Serialization/TomlReflector.hpp)。
using util::ArrToQuat;
using util::ArrToVec2;
using util::ArrToVec3;
using util::ArrToVec4;
using util::QuatToArr;
using util::Vec2ToArr;
using util::Vec3ToArr;
using util::Vec4ToArr;

using scene_codec::EntityRefResolveReflector;
using scene_codec::GuidIndex;
using scene_codec::PlayTerrainSnapshots;
using scene_codec::ResolveAssetDiskPathForScene;
using scene_codec::ResolveMesh;
using scene_codec::ResolveReflectedComponentReferences;
using scene_codec::ScriptRestoreOptions;
using scene_codec::ScriptSaveSnapshots;
using scene_codec::SceneReadReflector;
using scene_codec::SceneWriteReflector;
using scene_codec::TomlTableFromString;
using scene_codec::TomlTableToString;

/// @note Registry で Automatic 指定された標準コンポーネントを Reflect() だけで保存する。
/// @note 新型追加時に SceneSerializer へ型別 if ブロックを増やさず、単純データを共通経路へ流す。
void WriteAutomaticComponents(GameObject& go, toml::table& gameObjectTable, const Scene* scene)
{
    ForEachRegisteredComponent([&]<typename T, typename Registration>() {
        if constexpr (Registration::serializationMode == ComponentSerializationMode::Automatic
                      && requires(T& component, IReflector& reflector) { component.Reflect(reflector); }) {
            if (T* component = go.GetComponent<T>()) {
                toml::table componentTable;
                SceneWriteReflector reflector(componentTable, scene);
                component->Reflect(reflector);
                gameObjectTable.insert(Registration::serializedName, std::move(componentTable));
            }
        }
    });
}

/// @note RegistryでAutomatic指定された標準コンポーネントを既定値へReflect()で復元する。
void ReadAutomaticComponents(GameObject& go, const toml::table& gameObjectTable)
{
    ForEachRegisteredComponent([&]<typename T, typename Registration>() {
        if constexpr (Registration::serializationMode == ComponentSerializationMode::Automatic
                      && requires(T& component, IReflector& reflector) { component.Reflect(reflector); }) {
            if (const toml::table* componentTable =
                    gameObjectTable[Registration::serializedName].as_table()) {
                T component{};
                SceneReadReflector reflector(*componentTable);
                component.Reflect(reflector);
                go.AddComponent<T>(std::move(component));
            }
        }
    });
}

/// @note 全 GameObject 生成後に呼ぶ。コンポーネントとスクリプトの GameObject 参照を
/// @note instanceId から EntityID へ解決する。
void ResolveEntityReferences(GameObject& go,
                             const toml::table& gameObjectTable,
                             const GuidIndex& guids)
{
    ForEachRegisteredComponent([&]<typename T, typename Registration>() {
        if constexpr (Registration::serializationMode == ComponentSerializationMode::Automatic
                      && requires(T& component, IReflector& reflector) { component.Reflect(reflector); }) {
            if (const toml::table* componentTable =
                    gameObjectTable[Registration::serializedName].as_table()) {
                if (T* component = go.GetComponent<T>()) {
                    EntityRefResolveReflector reflector(*componentTable, &guids);
                    component->Reflect(reflector);
                }
            }
        }
    });

    ResolveReflectedComponentReferences<WaterComponent>(go, gameObjectTable, guids, "WaterComponent");
    ResolveReflectedComponentReferences<LODGroupComponent>(go, gameObjectTable, guids, "LODGroupComponent");
    ResolveReflectedComponentReferences<NavMeshAgentComponent>(
        go, gameObjectTable, guids, "NavMeshAgentComponent");
    ResolveReflectedComponentReferences<NavMeshOffMeshLinkComponent>(
        go, gameObjectTable, guids, "NavMeshOffMeshLinkComponent");
    ResolveReflectedComponentReferences<NavMeshPatrolComponent>(
        go, gameObjectTable, guids, "NavMeshPatrolComponent");

    if (const toml::table* ikTable = gameObjectTable["IKSolverComponent"].as_table()) {
        if (IKSolverComponent* solver = go.GetComponent<IKSolverComponent>()) {
            if (const auto* chains = (*ikTable)["chains"].as_array()) {
                const std::size_t count = (std::min)(chains->size(), solver->chains.size());
                for (std::size_t index = 0; index < count; ++index) {
                    const toml::table* chainTable = (*chains)[index].as_table();
                    if (!chainTable) {
                        continue;
                    }
                    EntityRefResolveReflector reflector(*chainTable, &guids);
                    reflector.ObjectReferenceField(
                        "targetReference", solver->chains[index].targetReference);
                    reflector.ObjectReferenceField(
                        "poleReference", solver->chains[index].poleReference);
                }
            }
        }
    }

    auto* sc = go.GetComponent<ScriptComponent>();
    const auto* scriptsArr = gameObjectTable["ScriptComponents"].as_array();
    if (!sc || !scriptsArr) {
        return;
    }

    // 読み込み時と同じ規則で歩幅を合わせる。readScriptEntry は type が空の項目を
    // 読み飛ばすため、単純な添字対応にすると 1 つずれた Script へ書き込む。
    size_t scriptIndex = 0;
    for (const auto& item : *scriptsArr) {
        const auto* scTbl = item.as_table();
        if (!scTbl) {
            continue;
        }
        if ((*scTbl)["type"].value_or(std::string{}).empty()) {
            continue;
        }
        if (scriptIndex >= sc->scripts.size()) {
            break;
        }

        Script* script = sc->scripts[scriptIndex++].script.get();
        // DLL 未登録。fieldsToml のまま保持され、保存時に戻る
        if (!script) {
            continue;
        }
        if (const toml::table* fieldsTbl = (*scTbl)["fields"].as_table()) {
            EntityRefResolveReflector reflector(*fieldsTbl, &guids);
            script->Reflect(reflector);
        }
    }
}

/// @note 共有 SDK の材質は参照として保存し、シーンの保存から上書きしない。
std::string ResolveTerrainLayerWritePath(const std::string& scenePath, const std::string& reference)
{
    const auto path = asset::AssetDatabase::IsGuidRef(reference)
        ? asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(reference))
        : ResolveAssetDiskPathForScene(scenePath, reference);
    if (path.empty()) {
        return {};
    }
    const auto disk = util::FileSystem::PathFromUtf8(path);
    std::error_code error;
    if (!std::filesystem::is_regular_file(disk, error) || error) {
        return {};
    }
    const auto assetsRoot = asset::AssetDatabase::AssetsRoot();
    if (!assetsRoot.empty()) {
        const auto relative = std::filesystem::relative(disk, util::FileSystem::PathFromUtf8(assetsRoot), error);
        if (error || relative.empty() || *relative.begin() == "..") {
            return {};
        }
    }
    return path;
}

}

bool SceneSerializer::Save(Scene& scene, const std::string& path)
{
    const std::string text = SaveToText(scene, path);
    if (text.empty()) {
        return false;
    }
    util::FileSystem::EnsureDirectory(util::FileSystem::GetDirectory(path));
    return util::FileSystem::WriteTextAtomic(path, text);
}

std::string SceneSerializer::SaveToText(Scene& scene, const std::string& scenePath)
{
    std::string diagnostic;
    return SaveToText(scene, scenePath, diagnostic);
}

namespace {

struct SceneDocumentOptions {
    bool passiveClone = false; ///< 編集元のスクリプトを実行せず、保存用キャッシュも更新せずに採取する。
    std::function<bool()>* writeAssets = nullptr; ///< @note 外部地形・材質を後で保存する処理の受け渡し先。
    const std::vector<EntityID>* subtree = nullptr; ///< 指定時は、この順番の個体だけを文書に含める。
    PlayTerrainSnapshots* playTerrains = nullptr; ///< Play 用に、未保存の地形配列を文書内の個体番号に対応付けて渡す。
    bool validatePlay = false; ///< 複製後の Play シーンで、保存設定を検証する呼び出しか。
};

std::unique_ptr<Scene> LoadSceneFromText(const std::string& tomlText, renderer::ResourceManager* resources,
    const std::string& sourcePath, bool passiveScripts, PlayTerrainSnapshots* playTerrains = nullptr);

std::unique_ptr<Scene> RestoreSceneDocument(toml::parse_result result, renderer::ResourceManager* resources,
    const std::string& sourcePath, bool passiveScripts, PlayTerrainSnapshots* playTerrains, void (*pump)());

/// @brief 保存中に集める、TOML の外へ書き出す地形と材質。
struct InlineTerrain {
    size_t objectIndex; ///< 文書内の個体番号。
    TerrainComponent data; ///< 埋め込む地形。
};
struct ExternalTerrain {
    TerrainComponent data; ///< 外部ファイルへ書く地形。
    std::filesystem::file_time_type writeTime; ///< 集めた時点のファイル更新時刻。
};
struct ExternalMaterial {
    asset::MaterialAsset::AuthoringSnapshotPtr data; ///< 外部ファイルへ書く材質。
    std::filesystem::file_time_type writeTime; ///< 集めた時点のファイル更新時刻。
};
struct TerrainSaveSink {
    std::vector<InlineTerrain> inlineTerrains; ///< 文書を文字列にするときに差し込む埋め込み地形。
    std::unordered_map<std::string, ExternalTerrain> externalTerrains; ///< ディスクパスから引く外部地形。
    std::unordered_map<std::string, ExternalMaterial> externalMaterials; ///< ディスクパスから引く外部材質。
    std::unordered_set<std::string> resolvedLayerMaterials; ///< 処理済みの層の材質参照。同じ参照は 1 回だけ集める。
};

/// @brief 1 個体分の TerrainComponent を goTbl へ書き、TOML の外へ出す配列や資産を sink へ集める。
/// @param[in] objectIndex 文書内の個体番号。Play 用の表や、後から差し込む埋め込み地形の位置に使う。
/// @return 地形の表面形状が不正で保存できないとき false。理由は diagnostic へ書く。TerrainComponent がなければ何もせず true。
bool WriteTerrainComponent(GameObject& go, toml::table& goTbl, size_t objectIndex, const std::string& path,
    PlayTerrainSnapshots* playTerrains, bool validatePlay, std::function<bool()>* writeAssets,
    TerrainSaveSink& sink, std::string& diagnostic)
{
    if (auto* tc = go.GetComponent<TerrainComponent>()) {
        toml::table terrainTbl;
        terrainTbl.insert("enabled",          tc->enabled);
        terrainTbl.insert("terrainAssetPath", tc->terrainAssetPath);
        if (std::isfinite(tc->farLodDistance) && tc->farLodDistance > 0.0f) {
            terrainTbl.insert("farLodDistance", tc->farLodDistance);
        }

        if ((playTerrains || validatePlay) && !IsValidTerrainSurfaceGeometry(tc->surfacePositions, tc->surfaceIndices)) {
            diagnostic = "Invalid terrain surface geometry on " + go.name;
            return false;
        }
        if (playTerrains) {
            // TOML にはアセット参照を残し、編集時点の地形配列は別途 Play 用に渡す。
            terrainTbl.insert("surfaceMaterial", tc->surfaceMaterial);
            playTerrains->emplace(objectIndex, *tc);
        } else if (!validatePlay && (tc->terrainAssetPath.empty() || path.empty())) {
            sink.inlineTerrains.push_back({objectIndex, *tc});
        } else if (writeAssets) {
            const auto diskPath = ResolveAssetDiskPathForScene(path, tc->terrainAssetPath);
            const auto found = sink.externalTerrains.find(diskPath);
            if (found != sink.externalTerrains.end()) {
                found->second.data = *tc;
            }
            else sink.externalTerrains.emplace(diskPath, ExternalTerrain{*tc,
                util::FileSystem::LastWriteTime(util::FileSystem::PathFromUtf8(diskPath))});
        }
        toml::array layerMatArr;
        for (const std::string& layerMaterial : tc->layerMaterials) {
            layerMatArr.push_back(layerMaterial);
            if (writeAssets && !path.empty() && !layerMaterial.empty() && sink.resolvedLayerMaterials.insert(layerMaterial).second) {
                const auto matDiskPath = ResolveTerrainLayerWritePath(path, layerMaterial);
                if (matDiskPath.empty() || sink.externalMaterials.contains(matDiskPath)) {
                    continue;
                }
                auto matHandle = asset::AssetManager::Load<asset::MaterialAsset>(layerMaterial);
                if (auto snapshot = asset::ReadMaterialAuthoring(matHandle)) {
                    sink.externalMaterials.emplace(matDiskPath, ExternalMaterial{std::move(snapshot),
                        util::FileSystem::LastWriteTime(util::FileSystem::PathFromUtf8(matDiskPath))});
                }
            }
        }
        terrainTbl.insert("layerMaterials", std::move(layerMatArr));

        goTbl.insert("TerrainComponent", std::move(terrainTbl));
    }
    return true;
}

/// @brief 外部の地形ファイルと材質ファイルを保存先へ書く処理を作る。書く直前に、集めた時点から変更されていないか確かめる。
std::function<bool()> MakeAssetWriter(std::unordered_map<std::string, ExternalTerrain> externalTerrains,
    std::unordered_map<std::string, ExternalMaterial> externalMaterials)
{
    return [terrains = std::move(externalTerrains), materials = std::move(externalMaterials)] {
        const auto unchanged = [](const std::string& path, std::filesystem::file_time_type expected) {
            if (util::FileSystem::LastWriteTime(util::FileSystem::PathFromUtf8(path)) == expected) {
                return true;
            }
            FBZZ_LOG_WARN("SceneSerializer: asset changed during save: %s", path.c_str());
            return false;
        };
        for (const auto& [path, terrain] : terrains) {
            std::string text;
            if (!TerrainAssetSerializer::Serialize(terrain.data, text)) {
                return false;
            }
            std::string existing;
            const bool same = util::FileSystem::ReadText(path, existing) && existing == text;
            if (!unchanged(path, terrain.writeTime)) {
                return false;
            }
            if (!same && !util::FileSystem::WriteTextAtomic(path, text)) {
                return false;
            }
        }
        for (const auto& [path, material] : materials)
            if (!unchanged(path, material.writeTime) || !asset::SaveMaterialAssetToFile(path, material.data->Data())) {
                return false;
            }
        return true;
    };
}

/// @brief 集めた TOML 文書を、埋め込み地形の差し込みと整形をして文字列にする処理を作る。
std::function<std::string()> MakeSceneFormatter(toml::table doc, std::vector<InlineTerrain> inlineTerrains)
{
    return [doc = std::move(doc), terrains = std::move(inlineTerrains)]() mutable {
        auto& objects = *doc["gameobjects"].as_array();
        for (const auto& terrain : terrains) {
            std::string text;
            if (!TerrainAssetSerializer::Serialize(terrain.data, text)) {
                return std::string{};
            }
            auto data = toml::parse(text);
            auto* inlineData = data ? data.table()["terrain"].as_table() : nullptr;
            if (!inlineData) {
                return std::string{};
            }
            auto& object = *objects[terrain.objectIndex].as_table();
            object["TerrainComponent"].as_table()->insert("inlineData", std::move(*inlineData));
        }

        util::NormalizeTomlFloats(doc);
        TransformSceneAssetRefs(doc, asset::EncodeGuidRefs);
        std::ostringstream stream;
        stream << doc;
        return std::move(stream).str();
    };
}

std::function<std::string()> PrepareSceneDocument(Scene& scene, const std::string& path,
    std::string& diagnostic, const SceneDocumentOptions& options)
{
    const auto [passiveClone, writeAssets, subtree, playTerrains, validatePlay] = options;
    diagnostic.clear();
    std::vector<EntityID> sceneObjects;
    if (!subtree) {
        sceneObjects.reserve(scene.GameObjectCount());
        for (auto& object : scene.GameObjects())
            if (!object.IsRuntimeGenerated()) {
                sceneObjects.push_back(object.GetID());
            }
    }
    const auto& objects = subtree ? *subtree : sceneObjects;
    // Script の全取得を外部 Terrain 等の書き出しより前に終え、途中失敗で旧設定やディスクを変更しない。
    ScriptSaveSnapshots scriptSnapshots(scene, objects, subtree != nullptr);
    if (!scriptSnapshots.Collect(diagnostic) || !scriptSnapshots.Capture(passiveClone, diagnostic)) {
        return {};
    }
    TerrainSaveSink terrainSink;
    std::optional<GuidIndex> ikReferenceGuids;
    toml::table doc;

    toml::table sceneTbl;
    // 2 = GameObject 参照を EntityID の並び順番号ではなく instanceId で保存する形式。
    // 読み込み側は分岐しない (旧形式は移行済み)。読む人向けの目印として上げておく。
    sceneTbl.insert("format_version", 2);
    doc.insert("scene", std::move(sceneTbl));

    // 環境流はシーン設定。重力が ProjectSettings にあるのと同じ位置づけで、
    // GameObject の並び順に依らないところへ置く。
    {
        SceneEnvironment environment = scene.Environment();
        doc.insert("environment", SerializeReflected(environment));
    }

    toml::array goArr;

    goArr.reserve(objects.size());
    for (EntityID id : objects) {
        auto& go = *scene.GetGameObject(id);

        toml::table goTbl;
        goTbl.insert("name",            go.name);
        goTbl.insert("instanceId",      go.instanceId);
        goTbl.insert("tag",             go.tag);
        goTbl.insert("layer",           (int64_t)go.layer);
        goTbl.insert("active",          go.activeSelf());
        goTbl.insert("prefabAssetPath", go.prefabAssetPath);
        goTbl.insert("prefabSourceId",  go.prefabSourceId);
        if (!go.prefabSourceSnapshot.empty()) {
            goTbl.insert("prefabSourceSnapshot", go.prefabSourceSnapshot);
        }
        if (auto* parent = go.GetParent()) {
            goTbl.insert("parent", parent->name);
            goTbl.insert("parentInstanceId", parent->instanceId);
        } else {
            goTbl.insert("parent", std::string{});
            goTbl.insert("parentInstanceId", std::string{});
        }

        {
            auto& t = go.transform;
            toml::table tfTbl;
            tfTbl.insert("position", Vec3ToArr(t.position));
            tfTbl.insert("rotation", QuatToArr(t.rotation));
            tfTbl.insert("scale",    Vec3ToArr(t.scale));
            goTbl.insert("transform", std::move(tfTbl));
        }

        scene_codec::WriteVisualComponents(go, goTbl, scene);

        scene_codec::WritePhysicsComponents(go, goTbl);

        scene_codec::WriteSkyComponents(go, goTbl);

        scene_codec::WriteSkeletonAndAnimator(go, goTbl, scene);

        scene_codec::WriteRigComponents(go, goTbl, scene, ikReferenceGuids);

        if (!WriteTerrainComponent(go, goTbl, goArr.size(), path, playTerrains, validatePlay, writeAssets,
                                   terrainSink, diagnostic)) {
            return {};
        }

        scene_codec::WriteTerrainGridComponent(go, goTbl, scene);

        scene_codec::WriteWaterComponent(go, goTbl, scene);

        scene_codec::WriteNavigationComponents(go, goTbl, scene);

        WriteAutomaticComponents(go, goTbl, &scene);

        if (!scriptSnapshots.WriteScriptComponents(go, goTbl, diagnostic)) {
            return {};
        }

        goArr.push_back(std::move(goTbl));
    }

    doc.insert("gameobjects", std::move(goArr));

    if (!scriptSnapshots.Commit(passiveClone, diagnostic)) {
        return {};
    }
    if (writeAssets && (!terrainSink.externalTerrains.empty() || !terrainSink.externalMaterials.empty())) {
        *writeAssets = MakeAssetWriter(std::move(terrainSink.externalTerrains), std::move(terrainSink.externalMaterials));
    }

    return MakeSceneFormatter(std::move(doc), std::move(terrainSink.inlineTerrains));
}

}

PreparedSceneSave SceneSerializer::PrepareSave(Scene& scene, const std::string& scenePath, std::string& diagnostic)
{
    PreparedSceneSave save;
    save.formatScene = PrepareSceneDocument(scene, scenePath, diagnostic, {.writeAssets = &save.writeAssets});
    return save;
}

std::string SceneSerializer::SaveToText(Scene& scene, const std::string& scenePath, std::string& diagnostic)
{
    auto save = PrepareSave(scene, scenePath, diagnostic);
    if (!save.formatScene) {
        return {};
    }
    auto text = save.formatScene();
    if (text.empty()) {
        diagnostic = "Could not format the captured scene.";
    }
    else if (save.writeAssets && !save.writeAssets()) {
        diagnostic = "Could not write the scene's Terrain or Material assets.";
        return {};
    }
    return text;
}

std::string SceneSerializer::CapturePassiveClone(Scene& scene, std::string& diagnostic)
{
    auto format = PrepareSceneDocument(scene, {}, diagnostic, {.passiveClone = true});
    return format ? format() : std::string{};
}

std::function<std::unique_ptr<Scene>()> SceneSerializer::PreparePlayClone(Scene& scene,
    renderer::ResourceManager* resources, const std::string& sourcePath, std::string& diagnostic)
{
    FBZZ_PROFILE_SCOPE("PlayClone::Capture");
    PlayTerrainSnapshots terrains;
    auto format = PrepareSceneDocument(scene, {}, diagnostic, {.passiveClone = true, .playTerrains = &terrains});
    if (!format) {
        return {};
    }
    return [text = format(), terrains = std::move(terrains), resources, sourcePath]() mutable {
        FBZZ_PROFILE_SCOPE("PlayClone::Restore");
        if (text.empty()) {
            return std::unique_ptr<Scene>{};
        }
        auto capturedTerrains = std::move(terrains);
        return LoadSceneFromText(std::exchange(text, {}), resources, sourcePath, false, &capturedTerrains);
    };
}

bool SceneSerializer::ValidatePlayClone(Scene& scene, std::string& diagnostic)
{
    FBZZ_PROFILE_SCOPE("PlayClone::Validate");
    return static_cast<bool>(PrepareSceneDocument(scene, {}, diagnostic, {.validatePlay = true}));
}

std::string SceneSerializer::CaptureSaveComparison(Scene& scene, const std::string& scenePath)
{
    std::string diagnostic;
    auto format = PrepareSceneDocument(scene, scenePath, diagnostic, {.passiveClone = true});
    return format ? format() : std::string{};
}

std::string SceneSerializer::CapturePassiveSubtree(Scene& scene, EntityID root)
{
    if (!scene.GetGameObject(root)) {
        return {};
    }
    std::vector<EntityID> pending{root};
    std::vector<EntityID> objects;
    while (!pending.empty()) {
        const EntityID id = pending.back();
        pending.pop_back();
        auto* object = scene.GetGameObject(id);
        if (!object) {
            continue;
        }
        if (!object->IsRuntimeGenerated()) {
            objects.push_back(id);
        }
        for (int childIndex = object->GetChildCount() - 1; childIndex >= 0; --childIndex)
            if (auto* child = object->GetChild(childIndex)) {
                pending.push_back(child->GetID());
            }
    }
    scene.SortEntitiesBySceneOrder(objects);
    std::string diagnostic;
    auto format = PrepareSceneDocument(scene, {}, diagnostic, {.passiveClone = true, .subtree = &objects});
    return format ? format() : std::string{};
}

std::unique_ptr<Scene> SceneSerializer::Load(
    const std::string& path, renderer::ResourceManager* resources)
{
    return LoadWithProgress(path, resources, nullptr);
}

std::unique_ptr<Scene> SceneSerializer::LoadWithProgress(
    const std::string& path, renderer::ResourceManager* resources, void (*pump)())
{
    auto parsed = detail::RunSceneLoadWork([&path]() -> std::optional<toml::parse_result> {
        std::string text;
        if (!util::FileSystem::ReadText(path, text)) {
            return std::nullopt;
        }
        return toml::parse(text);
    }, pump);
    if (!parsed) {
        FBZZ_LOG_ERROR("SceneSerializer: scene file not found [%s]", path.c_str());
        return nullptr;
    }
    return RestoreSceneDocument(std::move(*parsed), resources, path, false, nullptr, pump);
}

std::unique_ptr<Scene> SceneSerializer::LoadFromText(
    const std::string& tomlText, renderer::ResourceManager* resources,
    const std::string& sourcePath)
{
    return LoadSceneFromText(tomlText, resources, sourcePath, false);
}

std::unique_ptr<Scene> SceneSerializer::LoadPassiveDataFromText(
    const std::string& tomlText, const std::string& sourcePath)
{
    return LoadSceneFromText(tomlText, nullptr, sourcePath, true);
}

namespace {

std::unique_ptr<Scene> LoadSceneFromText(
    const std::string& tomlText, renderer::ResourceManager* resources,
    const std::string& sourcePath, bool passiveScripts, PlayTerrainSnapshots* playTerrains)
{
    return RestoreSceneDocument(toml::parse(tomlText), resources, sourcePath, passiveScripts, playTerrains, nullptr);
}

void RestoreParentLinks(const toml::array& objects, const GuidIndex& guids, void (*pump)())
{
    // 親が子より後に保存される場合もあるため、全個体が揃った索引を使う。
    for (auto& item : objects) {
        if (pump) {
            pump();
        }
        auto* goTbl = item.as_table();
        if (!goTbl) {
            continue;
        }

        std::string parentGuid = (*goTbl)["parentInstanceId"].value_or(std::string{});
        if (parentGuid.empty()) {
            continue;
        }

        std::string childGuid = (*goTbl)["instanceId"].value_or(std::string{});
        if (childGuid.empty()) {
            continue;
        }

        auto* child = guids.Find(childGuid);
        auto* parent = guids.Find(parentGuid);
        if (child && parent) {
            child->SetParent(*parent);
        }
    }
}

void RestoreComponentLinks(Scene& scene, const toml::array& objects, const GuidIndex& guids, void (*pump)())
{
    // EntityID は実行ごとに変わるので識別子で保存し、全 GameObject を揃えてから解決する。

    // Reflect() を通る全コンポーネント / スクリプトの GameObject 参照。
    for (auto& item : objects) {
        if (pump) {
            pump();
        }
        const auto* goTbl = item.as_table();
        if (!goTbl) {
            continue;
        }
        const std::string guid = (*goTbl)["instanceId"].value_or(std::string{});
        if (guid.empty()) {
            continue;
        }
        if (GameObject* go = guids.Find(guid)) {
            ResolveEntityReferences(*go, *goTbl, guids);
        }
    }

    // IK の参照先には他のコンポーネントも使えるので、全員の参照を結んだ後で初期化する。
    for (GameObject& go : scene.GameObjects())
        if (IKSolverComponent* solver = go.GetComponent<IKSolverComponent>()) {
            InitializeIKTargetReferences(scene, *solver);
        }

    // nodeEntities は Animator が nodeIndex から再構築するため、ここではボーンの所有先だけを復元する。
    scene_codec::ResolveBoneOwners(scene, objects, guids);

    // 起点のボーンは Pass 1 では未生成のことがあるので、全 GO を揃えてから変換する。
    // 解決できていれば AnimatorSystem は子孫を探さずに共有スケルトンへ束縛できる。
    for (size_t i = 0; i < objects.size(); ++i) {
        auto* goTbl = objects[i].as_table();
        if (!goTbl) {
            continue;
        }
        auto* smrTbl = (*goTbl)["SkinnedMeshRenderer"].as_table();
        if (!smrTbl) {
            continue;
        }
        const std::string rootGuid = (*smrTbl)["skeletonRootGuid"].value_or(std::string{});
        const std::string rootName = (*smrTbl)["skeletonRootName"].value_or(std::string{});
        if (rootGuid.empty() && rootName.empty()) {
            continue;
        }
        const std::string ownerGuid = (*goTbl)["instanceId"].value_or(std::string{});
        GameObject* ownerGo = ownerGuid.empty() ? nullptr : guids.Find(ownerGuid);
        if (!ownerGo) {
            ownerGo = scene.Find((*goTbl)["name"].value_or(std::string{}));
        }
        if (!ownerGo) {
            continue;
        }
        auto* smr = ownerGo->GetComponent<SkinnedMeshRenderer>();
        if (!smr) {
            continue;
        }
        GameObject* skeletonRoot = nullptr;
        if (!rootGuid.empty()) {
            skeletonRoot = guids.Find(rootGuid);
        }
        if (!skeletonRoot && !rootName.empty()) {
            skeletonRoot = scene.Find(rootName);
        }
        if (skeletonRoot) {
            smr->skeletonRootEntity = skeletonRoot->GetID();
        }
    }

    // TerrainGridComponent の cellInstanceIds → cells を全 GO ロード後に解決する。Grid が
    // 参照する Terrain GO はシリアライズ順で後に来る可能性があるため、全 GO を追加してから
    // GUID → EntityID の変換を行う。
    for (auto& go : scene.GameObjects()) {
        if (auto* tgc = go.GetComponent<TerrainGridComponent>()) {
            tgc->ResolveCellReferences([&guids](const std::string& guid) {
                const auto* object = guids.Find(guid);
                return object ? object->GetID() : EntityID::INVALID;
            });
        }
    }
}

std::unique_ptr<Scene> RestoreSceneDocument(toml::parse_result result, renderer::ResourceManager* resources,
    const std::string& sourcePath, bool passiveScripts, PlayTerrainSnapshots* playTerrains, void (*pump)())
{
    // アセット参照を復号し、全 GO と Component を生成してから、階層・保存参照・Script の順に復元する。
    if (!result) {
        // 行と列まで出す。壊れたシーンは目視で原因を探すのが難しい。
        const auto& err = result.error();
        FBZZ_LOG_ERROR("SceneSerializer: TOML parse error in [%s]\n  line %u, column %u: %s",
                       sourcePath.c_str(),
                       static_cast<unsigned>(err.source().begin.line),
                       static_cast<unsigned>(err.source().begin.column),
                       std::string(err.description()).c_str());
        return nullptr;
    }
    auto& doc = result.table();

    // guid: 参照を "Assets/..." パスへ戻す。以降の全コンポーネント読み込みはパス前提で動く。
    TransformSceneAssetRefs(doc, asset::DecodeGuidRefs);

    auto scene = std::make_unique<Scene>();
    scene->SetResourceManager(resources);

    // 環境流。無ければ «半径なしの Uniform (+ Curl)» を環境風と読んでいた旧シーンなので、
    // ReadFlowFieldComponent のあとで MigrateAmbientFlowFields が拾い上げる。
    const bool hasEnvironmentTable = doc.contains("environment");
    if (const auto* environmentTbl = doc["environment"].as_table()) {
        DeserializeReflected(*environmentTbl, scene->Environment());
    }

    auto* savedObjects = doc["gameobjects"].as_array();
    if (!savedObjects) {
        return scene;
    }
    if (!scene_codec::ValidateSavedScriptIds(*savedObjects)) {
        return nullptr;
    }
    if (!scene->CanCreateGameObjects(CountSceneObjects(*savedObjects, true))) {
        FBZZ_LOG_ERROR("SceneSerializer: entity capacity exceeded in [%s]", sourcePath.c_str());
        return nullptr;
    }
    std::vector<Script*> pendingDeserializedScripts;
    // ファクトリに居なかったスクリプト型。読み終わりに 1 度だけまとめて告げる。
    std::vector<std::string> unresolvedScriptTypes;

    // まず保存値から全個体を作る。ここで親や骨を検索すると、ファイルの後ろにある個体を取りこぼす。
    for (size_t objectIndex = 0; objectIndex < savedObjects->size(); ++objectIndex) {
        if (pump) {
            pump();
        }
        auto* savedObject = (*savedObjects)[objectIndex].as_table();
        if (!savedObject) {
            continue;
        }

        std::string name   = (*savedObject)["name"].value_or(std::string{"GameObject"});
        // 古いシーンファイルにランタイム専用 GO が保存されていた場合もスキップする。
        if (name.size() >= 2 && name[0] == '_' && name[1] == '_') {
            continue;
        }
        std::string tag    = (*savedObject)["tag"].value_or(std::string{"Untagged"});
        bool        active = (*savedObject)["active"].value_or(true);

        auto* created = scene->TryCreateGameObject(name);
        if (!created) {
            return nullptr;
        }
        auto& go = *created;
        go.tag   = tag;
        go.layer = (int)(*savedObject)["layer"].value_or((int64_t)0);
        go.SetActive(active);
        // instanceId: ファイルに保存された UUID を復元する。
        // 古いシーンファイルには instanceId がないため、その場合は CreateGameObject が
        // 生成した UUID をそのまま使う (後方互換)。
        {
            std::string id = (*savedObject)["instanceId"].value_or(std::string{});
            if (!id.empty()) {
                go.instanceId = std::move(id);
            }
        }
        go.prefabAssetPath = (*savedObject)["prefabAssetPath"].value_or(std::string{});
        go.prefabSourceId  = (*savedObject)["prefabSourceId"].value_or(std::string{});
        go.prefabSourceSnapshot = (*savedObject)["prefabSourceSnapshot"].value_or(std::string{});

        scene_codec::ReadVisualComponents(go, *savedObject, *scene, resources);
        scene_codec::ReadPhysicsComponents(go, *savedObject);
        ReadComponentReflected<SkyRenderer>(go, *savedObject, "SkyRenderer");

        ReadComponentReflected<SunMoonRenderer>(go, *savedObject, "SunMoonRenderer");

        ReadComponentReflected<VolumetricCloudComponent>(go, *savedObject, "VolumetricCloudComponent");

        scene_codec::ReadSkeletonComponents(go, *savedObject, passiveScripts);
        scene_codec::ReadAnimatorComponent(go, *savedObject);
        scene_codec::ReadRigComponents(go, *savedObject);
        if (!scene_codec::ReadTerrainAndWaterComponents(go, *savedObject, sourcePath, passiveScripts, playTerrains, objectIndex, pump)) {
            return nullptr;
        }
        scene_codec::ReadNavigationComponents(go, *savedObject);
        ReadAutomaticComponents(go, *savedObject);

        scene_codec::ReadSavedScriptComponents(*scene, go, *savedObject, pendingDeserializedScripts,
            { .logSource = "SceneSerializer", .passive = passiveScripts, .unresolvedTypes = &unresolvedScriptTypes });
    }

    // 以降の解決パスはすべてこの索引を引く。全 GameObject 生成後に一度だけ作る。
    const GuidIndex guids(*scene);

    RestoreParentLinks(*savedObjects, guids, pump);
    RestoreComponentLinks(*scene, *savedObjects, guids, pump);

    // [environment] を持たないシーンは «半径 0 の Uniform» を環境風と読んでいた頃のもの。
    if (!passiveScripts && !hasEnvironmentTable) {
        scene_codec::MigrateAmbientFlowFields(*scene);
    }
    // GameObject 配列の最終位置へ Script を接続してから、保存参照とコールバックを処理する。
    scene_codec::RebindScriptContexts(*scene);
    scene_codec::FinalizeDeserializedScripts(pendingDeserializedScripts, pump);

    // 未登録の型は保存値を保ったまま型名をまとめて報告する。登録が空ならスクリプトの初回読み込みを待つ。
    if (!unresolvedScriptTypes.empty()) {
        std::string joined;
        for (const std::string& type : unresolvedScriptTypes) {
            if (!joined.empty()) {
                joined += ", ";
            }
            joined += type;
        }
        if (ScriptFactory::RegisteredTypeNames().empty()) {
            FBZZ_LOG_INFO("SceneSerializer: no script types are registered yet; %zu type(s) kept as "
                          "serialized data and restored when the scripts load: %s",
                          unresolvedScriptTypes.size(), joined.c_str());
        } else {
            FBZZ_LOG_WARN("SceneSerializer: %zu script type(s) are not registered in the loaded scripts "
                          "and stay dormant (data kept): %s "
                          "(rebuild the C# project and check the script catalog)",
                          unresolvedScriptTypes.size(), joined.c_str());
        }
    }

    return scene;
}

}

/// @note 既存 Scene への読み込み
int SceneSerializer::ResolveMeshes(Scene& scene, renderer::ResourceManager& resources)
{
    // LoadData で復元した Scene を «描けるようにする» ための後段。
    // 既に mesh を持つものは触らない ─ 二重に載せると同じ頂点バッファが 2 本になる。
    int resolved = 0;
    for (auto& gameObject : scene.GameObjects()) {
        auto* mr = gameObject.GetComponent<MeshRenderer>();
        if (mr == nullptr || mr->mesh != nullptr || mr->meshPath.empty()) {
            continue;
        }

        mr->mesh = ResolveMesh(mr->meshPath, &resources);
        if (mr->mesh) {
            ++resolved;
        }
        else FBZZ_LOG_WARN("SceneSerializer: failed to resolve mesh '%s'", mr->meshPath.c_str());
    }
    return resolved;
}

bool SceneSerializer::LoadInPlace(
    Scene& scene, const std::string& path, renderer::ResourceManager& resources)
{
    auto newScene = Load(path, &resources);
    if (!newScene) {
        return false;
    }
    scene = std::move(*newScene);
    // Load がコールバックまで済ませている。移動で変わった Scene の参照だけを接続し直す。
    scene_codec::RebindScriptContexts(scene);
    return true;
}

/// @note AppendObjects — シーンを破棄せず新規 GO の追記だけを行う。
/// @note OnUpdate 内の Instantiate() でシーン全体を再構築すると呼び出し元 Script が
/// @note 解放されて use-after-free になる。
bool SceneSerializer::AppendObjects(
    Scene& scene, const std::string& tomlText,
    renderer::ResourceManager* resources,
    std::vector<EntityID>& outRoots)
{
    // 追加分の GO と Component を揃え、階層と参照を解決してから Script とルート一覧を公開する。
    outRoots.clear();
    if (tomlText.empty()) {
        return false;
    }

    auto result = toml::parse(tomlText);
    if (!result) {
        return false;
    }
    auto& doc = result.table();

    // Prefab 等の TOML 断片にも guid: 参照が含まれるため Load と同じくデコードする。
    TransformSceneAssetRefs(doc, asset::DecodeGuidRefs);

    auto* goArr = doc["gameobjects"].as_array();
    if (!goArr || goArr->empty()) {
        return false;
    }
    if (!scene_codec::ValidateSavedScriptIds(*goArr)) {
        return false;
    }
    const std::size_t objectCount = CountSceneObjects(*goArr, false);
    if (!scene.CanCreateGameObjects(objectCount)) {
        FBZZ_LOG_WARN("AppendObjects: insufficient entity capacity");
        return false;
    }
    std::vector<EntityID> createdEntities;
    createdEntities.reserve(objectCount);
    std::vector<Script*> pendingDeserializedScripts;

    // Pass 1: GameObject 生成 + Component アタッチ
    for (auto& item : *goArr) {
        auto* goTbl = item.as_table();
        if (!goTbl) {
            continue;
        }

        std::string name   = (*goTbl)["name"].value_or(std::string{"GameObject"});
        std::string tag    = (*goTbl)["tag"].value_or(std::string{"Untagged"});
        bool        active = (*goTbl)["active"].value_or(true);

        auto* created = scene.TryCreateGameObject(name);
        if (!created) {
            for (const EntityID id : createdEntities) {
                scene.DestroyGameObject(id);
            }
            return false;
        }
        auto& go = *created;
        createdEntities.push_back(go.GetID());
        go.tag   = tag;
        go.layer = (int)(*goTbl)["layer"].value_or((int64_t)0);
        go.SetActive(active);
        {
            std::string id = (*goTbl)["instanceId"].value_or(std::string{});
            if (!id.empty()) {
                go.instanceId = std::move(id);
            }
        }
        go.prefabAssetPath = (*goTbl)["prefabAssetPath"].value_or(std::string{});
        go.prefabSourceId  = (*goTbl)["prefabSourceId"].value_or(std::string{});
        go.prefabSourceSnapshot = (*goTbl)["prefabSourceSnapshot"].value_or(std::string{});

        if (auto* tfTbl = (*goTbl)["transform"].as_table()) {
            auto& t = go.transform;
            t.position = ArrToVec3(((*tfTbl)["position"].as_array()
                              ? (*tfTbl)["position"].as_array()
                              : (*tfTbl)["localPosition"].as_array()));
            t.rotation = ArrToQuat(((*tfTbl)["rotation"].as_array()
                              ? (*tfTbl)["rotation"].as_array()
                              : (*tfTbl)["localRotation"].as_array()));
            t.scale     = ArrToVec3(((*tfTbl)["scale"].as_array() ? (*tfTbl)["scale"].as_array() : (*tfTbl)["localScale"].as_array()), { 1.0f, 1.0f, 1.0f });
        }

        if (auto* mrTbl = (*goTbl)["MeshRenderer"].as_table()) {
            MeshRenderer mr{};
            mr.meshPath = (*mrTbl)["mesh"].value_or(std::string{});
            mr.enabled  = (*mrTbl)["enabled"].value_or(true);
            mr.castShadows = (*mrTbl)["castShadows"].value_or(true);
            mr.bakeStaticShadow = (*mrTbl)["bakeStaticShadow"].value_or(false);
            mr.directLightmap = (*mrTbl)["directLightmap"].value_or(std::string{});
            if (!mr.meshPath.empty()) {
                mr.mesh = ResolveMesh(mr.meshPath, resources);
                if (!mr.mesh)
                    FBZZ_LOG_WARN("AppendObjects: failed to resolve mesh '%s'", mr.meshPath.c_str());
            }
            go.AddComponent<MeshRenderer>(std::move(mr));
        }

        if (auto* matTbl = (*goTbl)["MaterialComponent"].as_table()) {
            go.AddComponent<MaterialComponent>(scene_codec::ReadMaterialComponent(*matTbl));
        }

        scene_codec::ReadLightComponent(go, *goTbl);

        ReadComponentReflected<EnvironmentLightComponent>(go, *goTbl, "EnvironmentLightComponent");

        ReadComponentReflected<ReflectionProbeComponent>(go, *goTbl, "ReflectionProbeComponent");

        ReadComponentReflected<PostProcessVolumeComponent>(go, *goTbl, "PostProcessVolumeComponent");

        scene_codec::ReadParticleEmitter(go, *goTbl);

        // 追記 (Prefab / クリップボード) では環境流を書き換えない。
        // «部品を 1 つ足しただけでシーン全体の風が変わる» のは事故になる。
        SceneEnvironment discardedEnvironment;
        scene_codec::ReadFlowFieldComponent(go, *goTbl, discardedEnvironment);

        scene_codec::ReadColliders(go, *goTbl);

        if (const auto* waterTbl = (*goTbl)["WaterComponent"].as_table()) {
            go.AddComponent<WaterComponent>(scene_codec::ReadWaterComponent(*waterTbl));
        }

        ReadComponentReflected<NavMeshAgentComponent>(go, *goTbl, "NavMeshAgentComponent");
        if (const auto* lodTable = (*goTbl)["LODGroupComponent"].as_table()) {
            go.AddComponent<LODGroupComponent>(scene_codec::ReadLODGroupComponent(*lodTable));
        }
        if (const auto* ikTable = (*goTbl)["IKSolverComponent"].as_table()) {
            go.AddComponent<IKSolverComponent>(scene_codec::ReadIKSolverComponent(*ikTable));
        }
        if (const auto* patrolTable = (*goTbl)["NavMeshPatrolComponent"].as_table()) {
            go.AddComponent<NavMeshPatrolComponent>(scene_codec::ReadNavMeshPatrolComponent(*patrolTable));
        }

        scene_codec::ReadRigidBody(go, *goTbl);

        ReadComponentReflected<NavMeshOffMeshLinkComponent>(go, *goTbl, "NavMeshOffMeshLinkComponent");

        ReadAutomaticComponents(go, *goTbl);

        scene_codec::ReadSavedScriptComponents(scene, go, *goTbl, pendingDeserializedScripts, { .logSource = "AppendObjects" });
    }

    // 以降の解決パスはすべてこの索引を引く。全 GameObject 生成後に一度だけ作る。
    const GuidIndex guids(scene);

    // Pass 2: 親子関係の解決
    for (auto& item : *goArr) {
        auto* goTbl = item.as_table();
        if (!goTbl) {
            continue;
        }
        std::string parentGuid = (*goTbl)["parentInstanceId"].value_or(std::string{});
        if (parentGuid.empty()) {
            continue;
        }

        std::string childGuid = (*goTbl)["instanceId"].value_or(std::string{});
        if (childGuid.empty()) {
            continue;
        }

        auto* child = guids.Find(childGuid);
        auto* parent = guids.Find(parentGuid);
        if (child && parent) {
            child->SetParent(*parent);
        }
    }

    // Pass 3: EntityID 参照の解決
    for (auto& item : *goArr) {
        const auto* goTbl = item.as_table();
        if (!goTbl) {
            continue;
        }
        const std::string guid = (*goTbl)["instanceId"].value_or(std::string{});
        if (guid.empty()) {
            continue;
        }
        if (GameObject* go = guids.Find(guid)) {
            ResolveEntityReferences(*go, *goTbl, guids);
        }
    }

    // 追加したオブジェクトの IK は、参照先をすべて解決してから初期化する。
    for (const auto& item : *goArr) {
        const auto* goTable = item.as_table();
        if (!goTable) {
            continue;
        }
        const std::string guid = (*goTable)["instanceId"].value_or(std::string{});
        GameObject* go = guid.empty() ? nullptr : guids.Find(guid);
        IKSolverComponent* solver = go ? go->GetComponent<IKSolverComponent>() : nullptr;
        if (solver) {
            InitializeIKTargetReferences(scene, *solver);
        }
    }

    scene_codec::ResolveBoneOwners(scene, *goArr, guids);
    scene_codec::FinalizeDeserializedScripts(pendingDeserializedScripts);

    // root 収集。guid を正とし、フォールバックだけ名前引きにする。
    // Find(name) だと同名ルートが並んだとき常に先頭の 1 体しか拾えない。
    for (const auto& item : *goArr) {
        const auto* tbl = item.as_table();
        if (!tbl) {
            continue;
        }
        if (!(*tbl)["parent"].value_or(std::string{}).empty()) {
            continue;
        }
        const std::string guid = (*tbl)["instanceId"].value_or(std::string{});
        GameObject* go = !guid.empty() ? guids.Find(guid) : nullptr;
        if (!go) {
            go = scene.Find((*tbl)["name"].value_or(std::string{}));
        }
        if (go) {
            outRoots.push_back(go->GetID());
        }
    }
    return !outRoots.empty();
}

}
