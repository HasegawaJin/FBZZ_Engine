/// @file    PrefabPool.hpp
/// @brief   プレファブインスタンスの使い回し (オブジェクトプール)。
/// @author  Hasegawa Jin
/// @date    2026-08-16

/// @note 非アクティブな階層を再利用し、プレファブの解析・コンポーネント生成を戦闘中に繰り返さない。
/// @note Scene ごとの待機列はプレファブの GUID で識別し、改名・移動後も共有する。
/// @warning Despawn した階層はシーンに残るため、Play 中の生成物を編集シーンへ保存しないこと。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Reflection/References/Entity.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>
#include <string>

namespace fbzz::scene {

class Scene;
class GameObject;

/// @brief プレファブインスタンスの使い回し (オブジェクトプール)。
class PrefabPool {
public:
    /// @brief プールから 1 つ取り出す。空なら Instantiate して補充する。
    /// @return 失敗時 nullptr。取り出したインスタンスは activeSelf = true に戻り、指定の位置・回転に置かれる。
    /// @note 再利用インスタンスの子孫までワールド座標を同期してから有効化する。
    FBZZ_ENGINE_API static GameObject* Spawn(Scene& scene,
                             const std::string& prefabPath,
                             math::Vector3 position,
                             math::Quaternion rotation);

    /// @brief プールへ返す。非アクティブ化して待機列へ積む。
    /// @return prefabAssetPath が空 (プレファブ由来でない) 場合は false。呼び出し側は通常の Destroy にフォールバックすること。
    FBZZ_ENGINE_API static bool Despawn(Scene& scene, GameObject& gameObject);

    /// @brief 事前生成。ロード画面など負荷を許容できるタイミングで呼び、戦闘中に Instantiate が走らないようにする。
    /// @return 実際に生成できた数。
    FBZZ_ENGINE_API static int Prewarm(Scene& scene, const std::string& prefabPath, int count);

    /// @brief 待機中インスタンス数 (デバッグ・チューニング用)。
    [[nodiscard]] FBZZ_ENGINE_API static size_t AvailableCount(const Scene& scene, const std::string& prefabPath);

    /// @note Scene の Clear・破棄がその寿命世代の列を破棄する。GameObject 自体は Scene が所有する。
    FBZZ_ENGINE_API static void Clear(const Scene& scene);
};

} // namespace fbzz::scene
