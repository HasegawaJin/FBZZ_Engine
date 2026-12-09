/// @file    NavMeshModifierComponent.hpp
/// @brief   オブジェクトのコライダーを NavMesh ベイクの障害物または歩行面として扱う。
/// @author  Hasegawa Jin
/// @date    2026-06-17
/// @note 既定値 NotWalkable は旧 NavMeshObstacleComponent と同じ障害物指定。
/// @note Terrain を伴わない室内床や足場のコライダーは Walkable で歩行面に加えられる。
#pragma once
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <cstdint>
#include <span>

namespace fbzz::scene {

enum class NavMeshModifierMode : uint8_t {
    NotWalkable,  ///< @note 障害物: Bake 時にこの GO の Collider を歩行不可領域として除外
    Walkable,     ///< @note 歩行可: Bake 時にこの GO の Collider を歩行可能面ソースとして追加
};

/// @brief ナビメッシュのベイク時に領域の種別や通行可否を上書きする領域。
struct NavMeshModifierComponent {
    NavMeshModifierMode mode    = NavMeshModifierMode::NotWalkable; ///< ベイクで歩行禁止領域または歩行可能面として扱うモード。
    /// @note Walkable モード専用: このコライダーが生成するポリゴンに割り当てるエリアタイプ ID (0〜31)。
    /// @note NavMeshSurfaceComponent::areaCosts[areaType] がパスコスト計算に使われる。
    int areaType = 0; ///< 歩行可能ポリゴンに割り当てるエリア識別番号。
    bool                enabled = true; ///< NavMesh のベイク対象にこの修飾を含めるかどうか。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "NavMesh Modifier"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        // 保存は従来どおり整数。ラベルは Inspector のコンボにだけ使われる。
        static constexpr const char* MODE_LABELS[] = { "Not Walkable", "Walkable" };
        SpecEnum(r, "mode", mode, std::span<const char* const>(MODE_LABELS), FieldSpec{}.Label("Mode"));
        const bool walkable = mode == NavMeshModifierMode::Walkable;
        if (walkable) {
            r.Remark("Adds this GameObject's Collider as a walkable surface source.");
        } else {
            r.Remark("Carves a hole in the NavMesh using this GameObject's Collider.");
        }
        SpecField(r, "areaType", areaType, FieldSpec{}.Label("Area Type").Range(0.0f, 31.0f).VisibleIf(walkable));
        if (walkable) {
            r.Remark("Re-bake NavMesh after changing Area Type.");
        }
    }
};

}
