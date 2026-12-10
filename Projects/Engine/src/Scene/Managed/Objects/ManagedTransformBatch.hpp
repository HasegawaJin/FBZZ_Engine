/// @file    ManagedTransformBatch.hpp
/// @brief   一括 Transform 操作の検証と入力順の姿勢計算。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#pragma once
#include <Engine/Api.hpp>

#include "Engine/Scene/ManagedBridgeAbi.hpp"
#include "Engine/Scene/Hierarchy/Transform.hpp"
#include <cstdint>
#include <vector>
#include <span>

namespace fbzz::scene {
class Scene;
class GameObject;

namespace managed_detail {

/// @note main thread の同期呼び出し専用。ID resolver と GameObject は非所有で、候補計算は Scene を変更しない。
/// @see Docs/design/csharp-authoring.md 大量対象の入力順・欠損・失敗時の契約。
class ManagedTransformBatch {
public:
    using ObjectResolver = ManagedBridgeStatus (*)(void*, uint64_t, GameObject*&);

    /// @return 全体失敗では Scene と output は未変更。容量不足は reply.outputBytes に必要長を返す。
    FBZZ_ENGINE_API ManagedBridgeStatus Run(Scene& scene, const ManagedBridgeRequest& request,
        ManagedBridgeReply& reply, ObjectResolver resolver, void* resolverState);
    /// 一括操作が参照する Scene と ID 解決関数 (どちらも非所有)。
    struct AggregateEnv {
        Scene& scene;
        ObjectResolver resolver;
        void* resolverState;
    };
    /// @note caller-sized aggregate の候補用。wire の uint32 byte 数から切り離し、全体検証後に一度だけ変更する。
    FBZZ_ENGINE_API ManagedBridgeStatus RunAggregate(const AggregateEnv& env, const ManagedBridgeRequest& request,
        std::span<const char> input, std::span<char> output, ManagedBridgeReply& reply, bool publish = true);

    /// @note 位置の設定とローカル移動では、祖先や子孫を書き換える前に計算した全姿勢を検証する。
    FBZZ_ENGINE_API ManagedBridgeStatus RunPosition(GameObject& target, const ManagedBridgeRequest& request);

    /// @note 回転・拡縮の単体操作。読み取りは描画 world キャッシュを保ち、書き込み失敗は祖先・子孫も未変更。
    FBZZ_ENGINE_API ManagedBridgeStatus RunPose(GameObject& target, const ManagedBridgeRequest& request,
        ManagedBridgeReply& reply);

private:
    struct Entry {
        GameObject* object = nullptr;
        ManagedObjectStatus status = ManagedObjectStatus::UNSET;
        math::Vector3 position = math::Vector3::ZERO;
        bool apply = false;
    };

    /// 集約操作の種類と行の大きさ。入力の形の検証で決まる。
    struct AggregateShape {
        bool read = false;
        bool set = false;
        bool translate = false;
        uint32_t inputStride = 0;
        uint32_t outputStride = 0;
        math::Vector3 displacement = math::Vector3::ZERO;
    };

    static ManagedBridgeStatus CheckAggregateRequest(const ManagedBridgeRequest& request, bool hasResolver, size_t inputSize,
        AggregateShape& shape);
    ManagedBridgeStatus LoadAggregateEntry(const AggregateEnv& env, const AggregateShape& shape, const ManagedBridgeRequest& request,
        const char* row, Entry& entry);
    bool StageAggregateWrites(Scene& scene, const AggregateShape& shape, bool publish);
    void WriteAggregateOutput(const AggregateShape& shape, uint32_t count, std::span<char> output) const;
    bool StageRotation(GameObject& target, Transform& transform, const ManagedBridgeRequest& request);
    bool StagePoseWrite(GameObject& target, Transform& transform, const ManagedBridgeRequest& request);

    FBZZ_ENGINE_API Transform* Shadow(GameObject& object);
    FBZZ_ENGINE_API bool Synchronize(GameObject& root, bool shadow);
    bool SynchronizeAncestors(GameObject& root, bool shadow);
    bool SynchronizeSubtree(GameObject& root, bool shadow);
    FBZZ_ENGINE_API bool Update(GameObject& object, bool shadow);
    FBZZ_ENGINE_API bool PrepareWrite(Entry& entry, bool translate, const math::Vector3& displacement);
    FBZZ_ENGINE_API void ApplyWrite(const Entry& entry);
    /// @note 子なしルートが重複しない場合だけ dense 作業配列へ進む。親子・重複は入力順の shadow を使う。
    FBZZ_ENGINE_API bool CanStageIndependentRoots(const Scene& scene);
    FBZZ_ENGINE_API bool StageIndependentRoots(bool translate, const math::Vector3& displacement);
    FBZZ_ENGINE_API void CommitIndependentRoots();
    FBZZ_ENGINE_API void BeginEpoch(const Scene& scene);
    FBZZ_ENGINE_API void BeginShadow(const Scene& scene);
    FBZZ_ENGINE_API void CommitShadow();

    std::vector<Entry> m_entries;
    std::vector<Transform> m_rootShadow;
    std::vector<Transform> m_shadow;
    std::vector<uint32_t> m_cloneEpoch;
    std::vector<GameObject*> m_ancestors;
    std::vector<GameObject*> m_queue;
    uint32_t m_epoch = 0;
};

}
}
