/// @file    ManagedInstanceTable.hpp
/// @brief   生存する Adapter・所有者の接続記録・登録済み Object を持つ非公開状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <Engine/Scene/Scripting/Script.hpp>
#include "../Objects/ManagedObjectRegistry.hpp"
#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::scene {

class GameObject;
class ManagedScriptAdapter;
class Scene;

/// @brief 生存する managed 個体 (Adapter) と、その所有者に結び付く記録を持つ。
/// @note Adapter の生成・解放の手順 (CLR との同期) は ManagedScriptRuntime が行い、この表は登録と検索だけを持つ。
struct ManagedInstanceTable {
    /// @brief 成功した所有者接続の記録。
    struct OwnerBinding {
        uint64_t generation; ///< 接続した世代。
        uint64_t ownerId; ///< 所有者 ID。
        uint64_t sceneLifetime; ///< 接続時点の Scene の寿命。
        uint64_t objectId; ///< 接続先 Object の token。
        EntityID entity; ///< 接続先の Entity。
        std::string guid; ///< 接続先の GUID。
        std::string scriptBirth; ///< 接続した Script の生成印。
        uint32_t lifecycleCallbacks = 0; ///< 接続時点の lifecycle callback の mask。
    };

    /// @brief 所有者が Scene へ生成した Object の記録。
    struct OwnedObjects {
        Scene* scene; ///< 生成先の Scene。
        uint64_t lifetime; ///< 生成時点の Scene の寿命。
        std::vector<EntityID> entities; ///< 生成した Entity。
    };

    uint64_t nextOwner = 1; ///< 次に振る所有者 ID。
    std::unordered_map<uint64_t, ManagedScriptAdapter*> adapters; ///< 所有者 ID ごとの生存 Adapter。
    std::unordered_map<const Script*, ManagedScriptAdapter*> adapterLookup; ///< Script ポインターから Adapter を引く索引。adapters と同時に更新する。
    std::unordered_map<uint64_t, OwnerBinding> ownerBindings; ///< Host の個体 ID は世代をまたぐ単調 ID。成功した接続だけを記録し、CLR オブジェクトは保持しない。
    std::unordered_set<uint64_t> failedCallbackInstances; ///< Host だけが fault した個体も、新しい個体への交換まで保守 dispatch を保つ。
    ManagedScriptAdapter* preparation = nullptr; ///< 設定復元中の候補 Adapter。
    std::vector<ManagedScriptAdapter*> settingsPreparation; ///< Batch の設定復元で参照解決を許す Adapter。
    managed_detail::ManagedObjectRegistry objects; ///< Object と runtime token の対応。
    std::unordered_map<uint64_t, OwnedObjects> ownedObjects; ///< 所有者 ID ごとの生成 Object。

    uint64_t RegisterObject(Scene& scene, GameObject& object)
    {
        return objects.Register(scene, object);
    }

    GameObject* ResolveObject(Scene& scene, uint64_t token) const
    {
        return objects.Resolve(scene, token);
    }

    /// @brief Script ポインターに対応する Adapter を返す。
    /// @param[in] script 検索する Script。
    /// @return 登録されていなければ nullptr。
    [[nodiscard]] ManagedScriptAdapter* FindAdapter(const Script* script) const
    {
        const auto found = adapterLookup.find(script);
        return found == adapterLookup.end() ? nullptr : found->second;
    }

    /// @brief Adapter を所有者 ID と Script ポインターの両方の索引へ登録する。
    /// @param[in] ownerId 所有者 ID。
    /// @param[in] adapter 登録する Adapter。
    void AddAdapter(uint64_t ownerId, ManagedScriptAdapter* adapter);

    /// @brief 指定の世代の Adapter が 1 つでも生存しているか。
    /// @param[in] generation 調べる世代。
    [[nodiscard]] bool HasAdapterOfGeneration(uint64_t generation) const;
};

}
