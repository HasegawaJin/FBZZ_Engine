/// @file    SceneReleaseNotifier.hpp
/// @brief   Scene の解放と Entity の GPU 資源解放を、購読する持ち主へ知らせるプロセス内の通知表。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note Scene は ResourceManager を知らないので、解放の入口 (Scene のデストラクター・Clear) はこの通知だけを呼ぶ。
/// @note GPU 資源の持ち主 (IGpuResourceOwner) が生成時に購読し、自分の ResourceManager の資源を返す。
/// @note ResourceManager が複数 (Editor のプレビューなど) あっても、全持ち主へ届く。
/// @note この型は Rendering を include しない。Scene → Rendering の依存を増やさないための置き場所。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <cstddef>
#include <cstdint>

namespace fbzz::scene {

/// @brief Entity 単位の解放通知で、どの種類の GPU 資源を返すかの区別。
enum class SceneGpuEntityKind : uint8_t {
    TERRAIN, ///< TerrainComponent が持つ描画キャッシュ
    WATER,   ///< WaterComponent が持つ描画キャッシュ
};

/// @brief Scene の解放を受け取る側。通知は資源管理スレッド (Scene を操作するスレッド) から呼ばれる。
class ISceneReleaseListener {
public:
    /// @brief 派生クラスを基底のポインターから破棄できるようにする。
    virtual ~ISceneReleaseListener() = default;

    /// @brief Scene が解放された (デストラクター・Clear)。その世代のキャッシュを捨てる。
    /// @param[in] sceneGeneration Scene::GetRenderSceneGeneration の値。
    virtual void OnSceneReleased(uint64_t sceneGeneration) = 0;

    /// @brief Entity の GPU 資源が不要になった。
    /// @param[in] sceneGeneration Scene::GetRenderSceneGeneration の値。
    /// @param[in] entity 解放する Entity。
    /// @param[in] kind 解放する資源の種類。
    virtual void OnEntityReleased(uint64_t sceneGeneration, EntityID entity, SceneGpuEntityKind kind) = 0;
};

/// @brief プロセス内に 1 つの購読表。購読は持ち主の生成から破棄までの間だけ有効にする。
class FBZZ_ENGINE_API SceneReleaseNotifier {
public:
    /// @brief 受け取る側を登録する。
    /// @param[in] listener 登録する側。Unsubscribe まで生存させる。非所有。
    /// @return Unsubscribe に渡す印。0 にはならない。
    static uint64_t Subscribe(ISceneReleaseListener& listener);

    /// @brief 登録を外す。未登録の印なら何もしない。
    /// @param[in] token Subscribe が返した印。
    static void Unsubscribe(uint64_t token);

    /// @brief Scene の解放を全員へ知らせる。
    /// @param[in] sceneGeneration Scene::GetRenderSceneGeneration の値。
    static void NotifySceneReleased(uint64_t sceneGeneration);

    /// @brief Entity の GPU 資源の解放を全員へ知らせる。
    /// @param[in] sceneGeneration Scene::GetRenderSceneGeneration の値。
    /// @param[in] entity 解放する Entity。
    /// @param[in] kind 解放する資源の種類。
    static void NotifyEntityReleased(uint64_t sceneGeneration, EntityID entity, SceneGpuEntityKind kind);

    /// @brief 現在の購読数。テスト用。
    [[nodiscard]] static size_t SubscriberCount();
};

/// @brief 購読の寿命を持つ値型。持ち主のメンバーに置く。
class SceneReleaseSubscription {
public:
    /// @param[in] listener 登録する側 (この購読を持つ持ち主自身)。
    explicit SceneReleaseSubscription(ISceneReleaseListener& listener) : m_token(SceneReleaseNotifier::Subscribe(listener)) {}
    /// @brief 購読を解除する。
    ~SceneReleaseSubscription() { SceneReleaseNotifier::Unsubscribe(m_token); }
    /// @brief コピーは禁止する。所有物が一意でなくなるため。
    SceneReleaseSubscription(const SceneReleaseSubscription&) = delete;
    /// @brief コピー代入は禁止する。所有物が一意でなくなるため。
    SceneReleaseSubscription& operator=(const SceneReleaseSubscription&) = delete;

private:
    uint64_t m_token = 0; ///< Subscribe が返した印。
};

} // namespace fbzz::scene
