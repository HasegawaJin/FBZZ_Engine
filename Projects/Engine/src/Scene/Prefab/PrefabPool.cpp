/// @file    PrefabPool.cpp
/// @brief   プレファブインスタンスの使い回し実装。
/// @author  Hasegawa Jin
/// @date    2026-08-16
#include <Engine/Scene/Prefab/PrefabPool.hpp>

#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Prefab/PrefabInstantiate.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Core/Logger/Logger.hpp>

#include <cstddef>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {
namespace {

/// @note prefabAssetPath → 待機中インスタンス。
/// @note Scene の寿命世代で分離し、同じアドレスと EntityID が再利用されても別 Scene と識別する。
/// @note 待機列を共有すると片方の Scene の EntityID をもう片方で引いてしまう。
struct Bucket {
    std::vector<EntityID> idle; ///< 待機列。末尾から貸し出す (一番最近返ってきたものが一番キャッシュに乗っている)。
};
using Buckets = std::unordered_map<std::string, Bucket>;

bool s_poolsAlive = false;
struct PoolStorage {
    std::unordered_map<uint64_t, Buckets> scenes;
    PoolStorage() { s_poolsAlive = true; }
    ~PoolStorage() { s_poolsAlive = false; }
};
std::unordered_map<uint64_t, Buckets>& Pools()
{
    static PoolStorage storage;
    return storage.scenes;
}

/// @note GO とその子孫すべての Script を、貸し出しまたは返却に合わせて整える。
/// @note 弾のプレファブは «ルート = 挙動スクリプト、子 = エフェクト/コライダー» という構成が
/// @note 普通で、時間で動く仕事は子側にもある。
void RefreshPooledScripts(Scene& scene, GameObject& gameObject, bool spawned)
{
    if (auto* sc = gameObject.GetComponent<ScriptComponent>()) {
        for (auto& entry : sc->scripts) {
            Script* script = entry.script.get();
            if (!script) {
                continue;
            }
            // 再利用時は OnAwake / OnStart が再発火しないため、コンテキストだけ張り直す。
            script->SetContext(&scene, &gameObject);
            if (spawned) {
                continue;
            }
            // 待機中の «時間で起きる仕事» は前の一生のもの。枠は非アクティブになるだけで
            // Script は生き続け、Invoke もコルーチンも «一時停止» のまま残るため、畳まないと
            // 次に貸し出された実体で前の演出の続きが動き出す。
            // ResetLifecycleState は使わない。あちらは購読も畳むが、購読は OnAwake / OnStart
            // で張るのが普通で再利用では再発火しないため、外すとその実体は二度とイベントを
            // 受け取れなくなる。
            script->CancelInvoke();
            script->StopAllCoroutines();
        }
    }

    const int childCount = gameObject.GetChildCount();
    for (int i = 0; i < childCount; ++i) {
        if (GameObject* child = gameObject.GetChild(i)) {
            RefreshPooledScripts(scene, *child, spawned);
        }
    }
}

/// @note プレファブから 1 体作り、ルート GameObject を返す。
GameObject* InstantiateRoot(Scene& scene, const std::string& prefabPath)
{
    std::vector<EntityID> roots;
    if (!Script::InstantiatePrefab(scene, prefabPath, roots) || roots.empty()) {
        FBZZ_LOG_WARN("PrefabPool: instantiate failed -> %s", prefabPath.c_str());
        return nullptr;
    }
    return scene.GetGameObject(roots.front());
}

} // namespace

GameObject* PrefabPool::Spawn(Scene& scene,
                              const std::string& prefabPath,
                              math::Vector3 position,
                              math::Quaternion rotation)
{
    if (prefabPath.empty()) {
        return nullptr;
    }
    const std::string prefabKey = PrefabAssetKey(prefabPath);

    GameObject* instance = nullptr;

    auto& bucket = Pools()[scene.GetRenderSceneGeneration()][prefabKey];
    while (!bucket.idle.empty()) {
        const EntityID id = bucket.idle.back();
        bucket.idle.pop_back();
        // 待機中に別経路で破棄されていることがあるため、必ず生存確認してから使う。
        if (GameObject* pooled = scene.GetGameObject(id)) {
            instance = pooled;
            break;
        }
    }

    if (!instance) {
        instance = InstantiateRoot(scene, prefabPath);
        if (!instance) {
            return nullptr;
        }
        // Instantiate 経由なら prefabAssetPath は書かれているはずだが、
        // Despawn の鍵になる値なので念のため保証しておく。
        if (instance->prefabAssetPath.empty()) {
            instance->prefabAssetPath = CanonicalPrefabAssetRef(prefabPath);
        }
    }

    instance->transform.position = position;
    instance->transform.rotation = rotation;
    FlushWorldTransforms(*instance);
    instance->SetActive(true);
    RefreshPooledScripts(scene, *instance, true);
    return instance;
}

bool PrefabPool::Despawn(Scene& scene, GameObject& gameObject)
{
    if (gameObject.GetScene() != &scene) {
        return false;
    }
    const std::string prefabPath = PrefabAssetKey(gameObject.prefabAssetPath);
    if (prefabPath.empty()) {
        return false;
    }

    RefreshPooledScripts(scene, gameObject, false);
    gameObject.SetActive(false);

    auto& bucket = Pools()[scene.GetRenderSceneGeneration()][prefabPath];
    const EntityID id = gameObject.GetID();
    // 二重 Despawn で同じ実体が 2 回配られるのを防ぐ。
    for (const EntityID pooled : bucket.idle)
        if (pooled == id) {
            return true;
        }

    bucket.idle.push_back(id);
    return true;
}

int PrefabPool::Prewarm(Scene& scene, const std::string& prefabPath, int count)
{
    if (prefabPath.empty() || count <= 0) {
        return 0;
    }
    const std::string prefabKey = PrefabAssetKey(prefabPath);

    int created = 0;
    for (int i = 0; i < count; ++i) {
        GameObject* instance = InstantiateRoot(scene, prefabPath);
        if (!instance) {
            break;
        }
        if (instance->prefabAssetPath.empty()) {
            instance->prefabAssetPath = CanonicalPrefabAssetRef(prefabPath);
        }
        // 貸し出しを通さずに直接待機列へ入れる (まだ「出していない」ため)。
        instance->SetActive(false);
        Pools()[scene.GetRenderSceneGeneration()][prefabKey].idle.push_back(instance->GetID());
        ++created;
    }
    return created;
}

size_t PrefabPool::AvailableCount(const Scene& scene, const std::string& prefabPath)
{
    const auto sceneIt = Pools().find(scene.GetRenderSceneGeneration());
    if (sceneIt == Pools().end()) {
        return 0;
    }
    const auto bucketIt = sceneIt->second.find(PrefabAssetKey(prefabPath));
    return bucketIt == sceneIt->second.end() ? 0 : bucketIt->second.idle.size();
}

void PrefabPool::Clear(const Scene& scene)
{
    // 静的ホストの終了がプール台帳より遅い場合も、終了済みの台帳を再参照しない。
    if (s_poolsAlive) {
        Pools().erase(scene.GetRenderSceneGeneration());
    }
}

} // namespace fbzz::scene
