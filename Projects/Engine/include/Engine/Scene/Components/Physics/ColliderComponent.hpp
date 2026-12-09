/// @file    ColliderComponent.hpp
/// @brief   GameObject Transform で駆動する Collider コンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-05-22

/// @note 形状設定を physics::Collider 生成へ渡し、Scene と physics の境界を保つ。
/// @note 実際の衝突判定は physics モジュールに委譲する。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/Shapes/AABBCollider.hpp>
#include <Physics/World/BodyHandle.hpp>
#include <Physics/Collision/Shapes/CapsuleCollider.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>
#include <Physics/Collision/Shapes/ConvexHullCollider.hpp>
#include <Physics/Collision/Shapes/CylinderCollider.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Dynamics/PhysicsMaterial.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>
#include <memory>
#include <algorithm>
#include <string>
#include <utility>

namespace fbzz::scene {

/// @brief コライダーの共通設定を持ち、物理コライダーの唯一の所有者になるコンポーネント。
struct ColliderComponent {
    std::unique_ptr<physics::Collider> collider; ///< ColliderComponent が Collider の唯一の所有者。World には Collider* (非所有) を渡す。
    physics::ColliderHandle colliderHandle; ///< 物理ワールドへ登録したコライダーの世代付きハンドル。

    /// @note 実効的な表面物性。physicsMaterialPath が設定されていれば、そこから解決した値の
    /// @note キャッシュになる (物理ソルバはこの値だけを見る)。空なら手打ちのインライン値。

    /// @note PhysicsSystem は毎フレーム &material を World へ渡す。アセット解決結果をこの
    /// @note フィールドへ同期する形にすることで、ソルバ側の経路は共有アセット化前後で変わらない。
    physics::PhysicsMaterial material = physics::PhysicsMaterial::Default; ///< ソルバーへ渡す実効表面物性。共有 .physmat を解決できなければ保持済みの値を使う。

    std::string physicsMaterialPath; ///< 共有 .physmat アセットへの参照 (Assets 起点の相対パス)。空 = インライン値を使う。

    math::Vector3 center = math::Vector3::ZERO; ///< コライダー中心の、所有オブジェクトのローカル原点からのオフセット。
    bool isTrigger = false; ///< 接触応答の代わりに重なりを検知するトリガーとして登録する。
    bool enabled = true; ///< 物理ワールドでこのコライダーを有効にする。

    /// @note このコライダーを «祖先の剛体» へ属させる。既定 false = 自分の GameObject に
    /// @note RigidBody が無ければ静的コライダー。

    /// @note 骨に生やした当たり (BossHitboxRigComponent) のように剛体は親に 1 つで形だけが
    /// @note 子に複数ぶら下がる場合、既定のままだと子は静的コライダーとして毎フレーム瞬間移動する
    /// @note 親の剛体を押してしまう。祖先の剛体へ属させると同一ボディのコライダー同士は
    /// @note PhysicsSolver で衝突除外され、自己衝突が起きない。既定 false は既存シーンの
    /// @note 「親が剛体・子が静的」構成の意味を変えないため。
    bool attachToParentBody = false; ///< 同じオブジェクトに剛体がないとき、最も近い祖先の剛体へこの形状を付ける。

    /// @brief 既定の値で作る。形状の実体は派生クラスが用意する。
    ColliderComponent() = default;
    /// @brief コライダーを破棄する。
    ~ColliderComponent() = default;
    /// @note collider は abstract 型のため clone 不可。派生クラスのコピーコンストラクタが
    /// @note 適切な型で再生成する。colliderHandle は runtime 状態のためリセットする。
    ColliderComponent(const ColliderComponent& o)
        : collider(nullptr)
        , colliderHandle{}
        , material(o.material)
        , physicsMaterialPath(o.physicsMaterialPath)
        , center(o.center)
        , isTrigger(o.isTrigger)
        , enabled(o.enabled)
        , attachToParentBody(o.attachToParentBody)
    {}
    /// @brief 設定値をコピーし、コライダーの実体とハンドルは破棄する。
    /// @param[in] o コピー元。
    /// @return 自身への参照。
    ColliderComponent& operator=(const ColliderComponent& o)
    {
        if (this != &o) {
            collider            = nullptr;
            colliderHandle      = {};
            material            = o.material;
            physicsMaterialPath = o.physicsMaterialPath;
            center              = o.center;
            isTrigger           = o.isTrigger;
            enabled             = o.enabled;
            attachToParentBody  = o.attachToParentBody;
        }
        return *this;
    }
    /// @brief 別のコンポーネントの内容を引き取る。
    ColliderComponent(ColliderComponent&&)            = default;
    /// @brief 別のコンポーネントの内容を引き取る。
    ColliderComponent& operator=(ColliderComponent&&) = default;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        // 表示名・刻み・範囲は Inspector が読む。保存キーと並びは変えない。
        SpecField(r, "center", center, FieldSpec{}.Label("Center").Step(0.01f).Range(-1000.0f, 1000.0f));
        SpecField(r, "isTrigger", isTrigger, FieldSpec{}.Label("Is Trigger"));
        // 親の剛体への追従は手書き Inspector でも出していなかった。保存と AI バスだけが扱う。
        SpecField(r, "attachToParentBody", attachToParentBody, FieldSpec{}.VisibleIf(false));
        SpecField(r, "physicsMaterial", physicsMaterialPath,
                  FieldSpec{}.Label("Physics Material").Files(".physmat"));
        // 共有アセット使用時もインライン値を保存し続ける。.physmat が見つからない場合に
        // 最後に解決できた値へフォールバックし、既定値への黙った復帰より穏やかに壊す。
        // 共有アセットを参照している間、Inspector はインライン値の代わりに解決済みの値を読み取り専用で見せる。
        const bool inlineMaterial = physicsMaterialPath.empty();
        SpecField(r, "restitution", material.restitution,
                  FieldSpec{}.Label("Restitution").Step(0.01f).Range(0.0f, 1.0f).VisibleIf(inlineMaterial));
        SpecField(r, "staticFriction", material.staticFriction,
                  FieldSpec{}.Label("Static Friction").Step(0.01f).Range(0.0f, 10.0f).VisibleIf(inlineMaterial));
        SpecField(r, "dynamicFriction", material.dynamicFriction,
                  FieldSpec{}.Label("Dynamic Friction").Step(0.01f).Range(0.0f, 10.0f).VisibleIf(inlineMaterial));
        SpecField(r, "density", material.density,
                  FieldSpec{}.Label("Density").Step(0.01f).Range(0.0f, 100000.0f).VisibleIf(inlineMaterial));
        // 合成規則。.scene には保存されていたのに Reflect に無く、AI バスと汎用
        // Inspector からだけ見えない状態だった («跳ね返りが噛み合わない» の原因を
        // 外から確かめられない)。
        int restitutionCombineValue = static_cast<int>(material.restitutionCombine);
        // 合成規則は手書き Inspector からは編集できなかった (.physmat の割り当てで差し替わる値)。
        SpecField(r, "restitutionCombine", restitutionCombineValue, FieldSpec{}.VisibleIf(false));
        // Average / GeometricMean / Minimum / Multiply / Maximum の 5 種。
        constexpr int kCombineMax = static_cast<int>(physics::PhysicsMaterialCombine::Maximum);
        material.restitutionCombine = static_cast<physics::PhysicsMaterialCombine>(
            std::clamp(restitutionCombineValue, 0, kCombineMax));
        int frictionCombineValue = static_cast<int>(material.frictionCombine);
        SpecField(r, "frictionCombine", frictionCombineValue, FieldSpec{}.VisibleIf(false));
        material.frictionCombine = static_cast<physics::PhysicsMaterialCombine>(
            std::clamp(frictionCombineValue, 0, kCombineMax));
    }

    /// @note Script / Editor から共通で使う安全なランタイム更新 API。
    /// @note Proxy 側で public フィールドを直接触ると、将来 Collider 再生成や dirty 管理が
    /// @note 必要になったとき呼び出し側全てを修正する必要がある。
    void SetEnabled(bool v) { enabled = v; }
    /// @brief トリガーかどうかを設定する。
    /// @param[in] v true ならトリガー。
    void SetTrigger(bool v) { isTrigger = v; }
    /// @brief 形状の中心オフセットを設定する。
    /// @param[in] v ローカル空間の中心 [m]。
    void SetCenter(const math::Vector3& v) { center = v; }
    /// @note 共有アセットの参照を切り、インライン値で上書きする。
    void SetMaterial(const physics::PhysicsMaterial& v)
    {
        physicsMaterialPath.clear();
        material = v;
    }
    /// @note 共有 .physmat を割り当てる。空文字で参照を外し、直前の解決値をインライン値として残す。
    void SetPhysicsMaterialPath(std::string path)
    {
        physicsMaterialPath = std::move(path);
        ResolvePhysicsMaterial();
    }
    /// @note physicsMaterialPath から material を解決する。参照が無ければ何もしない。
    /// @note 解決できたら true。PhysicsSystem が毎フレーム呼ぶため、.physmat を編集すると
    /// @note 参照している全コライダーへ即座に反映される。
    FBZZ_ENGINE_API bool ResolvePhysicsMaterial();
};

/// @brief 軸平行ボックスのコライダー。回転には追従しない。
struct AabbColliderComponent : public ColliderComponent {
    math::Vector3 size = math::Vector3::ONE; ///< 軸平行ボックスの各辺の全長（ローカル m）。

    /// @brief 既定の大きさで 軸平行ボックスのコライダーを作る。
    AabbColliderComponent() { collider = std::make_unique<physics::AABBCollider>(size * 0.5f); }
    /// @brief 設定を複製し、大きさから形状を作り直す。
    /// @param[in] o 複製元。
    AabbColliderComponent(const AabbColliderComponent& o) : ColliderComponent(o), size(o.size)
        { collider = std::make_unique<physics::AABBCollider>(size * 0.5f); }
    /// @brief 設定を複製し、大きさから形状を作り直す。
    /// @param[in] o 複製元。
    /// @return 自身への参照。
    AabbColliderComponent& operator=(const AabbColliderComponent& o)
    {
        ColliderComponent::operator=(o);
        size = o.size;
        collider = std::make_unique<physics::AABBCollider>(size * 0.5f);
        return *this;
    }
    /// @brief 別のコンポーネントの内容を引き取る。
    AabbColliderComponent(AabbColliderComponent&&)            = default;
    /// @brief 別のコンポーネントの内容を引き取る。
    AabbColliderComponent& operator=(AabbColliderComponent&&) = default;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "AABB Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        ColliderComponent::Reflect(r);
        SpecField(r, "size", size, FieldSpec{}.Label("Size").Step(0.01f).Range(0.001f, 1000.0f));
    }
    /// @brief 大きさを設定してコライダーを作り直す。
    /// @param[in] v 各辺の全長 [m]。
    void SetSize(const math::Vector3& v)
    {
        size = v;
        collider = std::make_unique<physics::AABBCollider>(size * 0.5f);
    }
};

/// @brief 所有者の回転に追従するボックスのコライダー。
struct BoxColliderComponent : public ColliderComponent {
    math::Vector3 size = math::Vector3::ONE; ///< オブジェクトの回転に追従するボックスの各辺の全長（ローカル m）。

    /// @brief 既定の大きさで ボックスのコライダーを作る。
    BoxColliderComponent() { collider = std::make_unique<physics::OBBCollider>(size * 0.5f); }
    /// @brief 設定を複製し、大きさから形状を作り直す。
    /// @param[in] o 複製元。
    BoxColliderComponent(const BoxColliderComponent& o) : ColliderComponent(o), size(o.size)
        { collider = std::make_unique<physics::OBBCollider>(size * 0.5f); }
    /// @brief 設定を複製し、大きさから形状を作り直す。
    /// @param[in] o 複製元。
    /// @return 自身への参照。
    BoxColliderComponent& operator=(const BoxColliderComponent& o)
    {
        ColliderComponent::operator=(o);
        size = o.size;
        collider = std::make_unique<physics::OBBCollider>(size * 0.5f);
        return *this;
    }
    /// @brief 別のコンポーネントの内容を引き取る。
    BoxColliderComponent(BoxColliderComponent&&)            = default;
    /// @brief 別のコンポーネントの内容を引き取る。
    BoxColliderComponent& operator=(BoxColliderComponent&&) = default;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Box Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        ColliderComponent::Reflect(r);
        SpecField(r, "size", size, FieldSpec{}.Label("Size").Step(0.01f).Range(0.001f, 1000.0f));
    }
    /// @brief 大きさを設定してコライダーを作り直す。
    /// @param[in] v 各辺の全長 [m]。
    void SetSize(const math::Vector3& v)
    {
        size = v;
        collider = std::make_unique<physics::OBBCollider>(size * 0.5f);
    }
};

/// @brief 球のコライダー。
struct SphereColliderComponent : public ColliderComponent {
    float radius = 0.5f; ///< 球コライダーのローカル半径（m）。

    /// @brief 既定の大きさで 球のコライダーを作る。
    SphereColliderComponent() { collider = std::make_unique<physics::SphereCollider>(radius); }
    /// @brief 設定を複製し、半径から形状を作り直す。
    /// @param[in] o 複製元。
    SphereColliderComponent(const SphereColliderComponent& o) : ColliderComponent(o), radius(o.radius)
        { collider = std::make_unique<physics::SphereCollider>(radius); }
    /// @brief 設定を複製し、半径から形状を作り直す。
    /// @param[in] o 複製元。
    /// @return 自身への参照。
    SphereColliderComponent& operator=(const SphereColliderComponent& o)
    {
        ColliderComponent::operator=(o);
        radius = o.radius;
        collider = std::make_unique<physics::SphereCollider>(radius);
        return *this;
    }
    /// @brief 別のコンポーネントの内容を引き取る。
    SphereColliderComponent(SphereColliderComponent&&)            = default;
    /// @brief 別のコンポーネントの内容を引き取る。
    SphereColliderComponent& operator=(SphereColliderComponent&&) = default;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Sphere Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        ColliderComponent::Reflect(r);
        SpecField(r, "radius", radius, FieldSpec{}.Label("Radius").Step(0.01f).Range(0.001f, 1000.0f));
    }
    /// @brief 半径を設定してコライダーを作り直す。
    /// @param[in] v 半径 [m]。
    void SetRadius(float v)
    {
        radius = v;
        collider = std::make_unique<physics::SphereCollider>(radius);
    }
};

/// @brief カプセルのコライダー。
struct CapsuleColliderComponent : public ColliderComponent {
    float radius     = 0.5f; ///< カプセルの端球と胴のローカル半径（m）。
    float halfHeight = 1.0f; ///< カプセルの中心から端球中心までの軸方向距離（ローカル m）。

    /// @brief 既定の大きさで カプセルのコライダーを作る。
    CapsuleColliderComponent() { collider = std::make_unique<physics::CapsuleCollider>(radius, halfHeight); }
    /// @brief 設定を複製し、寸法から形状を作り直す。
    /// @param[in] o 複製元。
    CapsuleColliderComponent(const CapsuleColliderComponent& o) : ColliderComponent(o), radius(o.radius), halfHeight(o.halfHeight)
        { collider = std::make_unique<physics::CapsuleCollider>(radius, halfHeight); }
    /// @brief 設定を複製し、寸法から形状を作り直す。
    /// @param[in] o 複製元。
    /// @return 自身への参照。
    CapsuleColliderComponent& operator=(const CapsuleColliderComponent& o)
    {
        ColliderComponent::operator=(o);
        radius = o.radius;
        halfHeight = o.halfHeight;
        collider = std::make_unique<physics::CapsuleCollider>(radius, halfHeight);
        return *this;
    }
    /// @brief 別のコンポーネントの内容を引き取る。
    CapsuleColliderComponent(CapsuleColliderComponent&&)            = default;
    /// @brief 別のコンポーネントの内容を引き取る。
    CapsuleColliderComponent& operator=(CapsuleColliderComponent&&) = default;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Capsule Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        ColliderComponent::Reflect(r);
        SpecField(r, "radius", radius, FieldSpec{}.Label("Radius").Step(0.01f).Range(0.001f, 1000.0f));
        SpecField(r, "halfHeight", halfHeight, FieldSpec{}.Label("Half Height").Step(0.01f).Range(0.001f, 1000.0f));
    }
    /// @brief 半径と円柱部の半長を設定してコライダーを作り直す。
    /// @param[in] newRadius 半径 [m]。
    /// @param[in] newHalfHeight 円柱部の半長 [m]。
    void SetCapsule(float newRadius, float newHalfHeight)
    {
        radius = newRadius;
        halfHeight = newHalfHeight;
        collider = std::make_unique<physics::CapsuleCollider>(radius, halfHeight);
    }
};

/// @note 天面と底面が平らな円柱。カプセルと違い縁が鋭いので、平面上に立てても倒れない。
struct CylinderColliderComponent : public ColliderComponent {
    float radius     = 0.5f; ///< 円柱の軸から側面までのローカル半径（m）。
    float halfHeight = 1.0f; ///< 円柱中心から上端または下端の平面までの距離（ローカル m）。

    /// @brief 既定の大きさで 円柱のコライダーを作る。
    CylinderColliderComponent() { collider = std::make_unique<physics::CylinderCollider>(radius, halfHeight); }
    /// @brief 設定を複製し、寸法から形状を作り直す。
    /// @param[in] o 複製元。
    CylinderColliderComponent(const CylinderColliderComponent& o) : ColliderComponent(o), radius(o.radius), halfHeight(o.halfHeight)
        { collider = std::make_unique<physics::CylinderCollider>(radius, halfHeight); }
    /// @brief 設定を複製し、寸法から形状を作り直す。
    /// @param[in] o 複製元。
    /// @return 自身への参照。
    CylinderColliderComponent& operator=(const CylinderColliderComponent& o)
    {
        ColliderComponent::operator=(o);
        radius = o.radius;
        halfHeight = o.halfHeight;
        collider = std::make_unique<physics::CylinderCollider>(radius, halfHeight);
        return *this;
    }
    /// @brief 別のコンポーネントの内容を引き取る。
    CylinderColliderComponent(CylinderColliderComponent&&)            = default;
    /// @brief 別のコンポーネントの内容を引き取る。
    CylinderColliderComponent& operator=(CylinderColliderComponent&&) = default;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Cylinder Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        ColliderComponent::Reflect(r);
        SpecField(r, "radius", radius, FieldSpec{}.Label("Radius").Step(0.01f).Range(0.001f, 1000.0f));
        SpecField(r, "halfHeight", halfHeight, FieldSpec{}.Label("Half Height").Step(0.01f).Range(0.001f, 1000.0f));
    }
    /// @brief 半径と円柱部の半長を設定してコライダーを作り直す。
    /// @param[in] newRadius 半径 [m]。
    /// @param[in] newHalfHeight 円柱部の半長 [m]。
    void SetCylinder(float newRadius, float newHalfHeight)
    {
        radius = newRadius;
        halfHeight = newHalfHeight;
        collider = std::make_unique<physics::CylinderCollider>(radius, halfHeight);
    }
};

/// @brief モデルアセットの三角形を使うコライダー。
struct MeshColliderComponent : public ColliderComponent {
    std::string meshPath; ///< 三角形の衝突形状を読み込むモデルアセットの参照。
    int  meshIndex         = 0; ///< 三角形の衝突形状に使うモデルのサブメッシュ添字。
    bool useTransformScale = true; ///< 当たり判定にオブジェクトの Transform のスケールを反映する。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Mesh Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        ColliderComponent::Reflect(r);
        SpecField(r, "meshPath", meshPath, FieldSpec{}.Label("Mesh Path").Files(".fbx,.fzmodel,.obj,.gltf,.glb"));
        SpecField(r, "meshIndex", meshIndex, FieldSpec{}.Label("Mesh Index").Range(0.0f, 1024.0f));
        SpecField(r, "useTransformScale", useTransformScale, FieldSpec{}.Label("Use Transform Scale"));
    }
    /// @brief 使うメッシュを設定して、コライダーを破棄する (次の同期で作り直す)。
    /// @param[in] path モデルアセットの参照。
    /// @param[in] index モデル内のメッシュの添字。
    void SetMesh(std::string path, int index)
    {
        meshPath = std::move(path);
        meshIndex = index;
        collider.reset();
    }
};

/// @brief モデルアセットの頂点から作る凸包のコライダー。
struct ConvexHullColliderComponent : public ColliderComponent {
    std::string meshPath; ///< 凸包の生成に使う頂点を読み込むモデルアセットの参照。
    int  meshIndex         = 0; ///< 凸包を生成する元のモデルのサブメッシュ添字。
    bool useTransformScale = true; ///< 凸包の寸法にオブジェクトの Transform のスケールを反映する。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Convex Hull Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        ColliderComponent::Reflect(r);
        SpecField(r, "meshPath", meshPath, FieldSpec{}.Label("Mesh Path").Files(".fbx,.fzmodel,.obj,.gltf,.glb"));
        SpecField(r, "meshIndex", meshIndex, FieldSpec{}.Label("Mesh Index").Range(0.0f, 1024.0f));
        SpecField(r, "useTransformScale", useTransformScale, FieldSpec{}.Label("Use Transform Scale"));
    }
    /// @brief 使うメッシュを設定して、コライダーを破棄する (次の同期で作り直す)。
    /// @param[in] path モデルアセットの参照。
    /// @param[in] index モデル内のメッシュの添字。
    void SetMesh(std::string path, int index)
    {
        meshPath = std::move(path);
        meshIndex = index;
        collider.reset();
    }
};

/// @brief TerrainComponent 専用の HeightField コライダー。
/// @note MeshColliderComponent と違い地形と無関係なフィールドを持たない。PhysicsSystem が
/// @note 同一 GO の TerrainComponent から heightData を読んで HeightFieldCollider を自動構築する。
struct TerrainColliderComponent : public ColliderComponent {
    /// @brief 既定の値で作る。
    TerrainColliderComponent() = default;
    /// @brief 設定を複製する。高さフィールドの実体は複製しない。
    /// @param[in] o 複製元。
    TerrainColliderComponent(const TerrainColliderComponent& o) : ColliderComponent(o) {}
    /// @brief 設定を複製する。高さフィールドの実体は複製しない。
    /// @param[in] o 複製元。
    /// @return 自身への参照。
    TerrainColliderComponent& operator=(const TerrainColliderComponent& o)
    {
        ColliderComponent::operator=(o);
        return *this;
    }
    /// @brief 別のコンポーネントの内容を引き取る。
    TerrainColliderComponent(TerrainColliderComponent&&)            = default;
    /// @brief 別のコンポーネントの内容を引き取る。
    TerrainColliderComponent& operator=(TerrainColliderComponent&&) = default;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Terrain Collider"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r) { ColliderComponent::Reflect(r); }
};

}
