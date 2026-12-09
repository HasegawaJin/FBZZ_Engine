/// @file    ControlPointOwnerAdapter.hpp
/// @brief   Water・Spline・Line・Patrol・Off-Mesh Link・LOD 中心の点の持ち方を、入力元モードを隠した形で読む共通アダプター。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Scene/ControlPoints/ControlPointModes.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace fbzz::scene {

class GameObject;
class Scene;
struct LODGroupComponent;
struct LineRendererComponent;
struct NavMeshOffMeshLinkComponent;
struct NavMeshPatrolComponent;
struct ObjectReference;
struct SplineComponent;
struct WaterComponent;

/// @brief 点を持つコンポーネントの種別。3 系統 (ControlPoint・AdditionalControlPoint・TargetPointReference) を同じ型で扱う。
enum class ControlPointOwnerKind : std::uint8_t {
    WATER,
    SPLINE,
    LINE,
    PATROL,
    OFF_MESH_LINK,
    LOD_CENTER,
};

/// @brief ControlPointSourceMode を読むための性質。消費側は列挙値を比較せず、この値だけを見る。
/// @note 不正な保存値 (0xff など) は known=false、inlineNumeric=false、targetObjects=false になる。
struct ControlPointSourceTraits {
    bool known = false; ///< INLINE か POINT_OBJECTS のどちらかか。
    bool inlineNumeric = false; ///< 数値点を所有者自身が持つか。
    bool targetObjects = false; ///< TargetPoint への参照行で点を指定するか。

    /// @brief 保存されている入力元モードから性質を作る。
    [[nodiscard]] FBZZ_ENGINE_API static ControlPointSourceTraits From(ControlPointSourceMode mode);

    /// @brief 編集操作が書き込む入力元モードを選ぶ。
    /// @param[in] objects true なら POINT_OBJECTS、false なら INLINE。
    [[nodiscard]] FBZZ_ENGINE_API static ControlPointSourceMode ModeFor(bool objects);
};

/// @brief 参照指定のときの 1 行。参照先は借用で、所有者コンポーネントが生きている間だけ有効。
struct ControlPointRowRef {
    std::uint32_t stableId = 0; ///< 並び順と独立した点の識別子。Off-Mesh Link は始点 1・終点 2、LOD 中心は 0。
    const ObjectReference* target = nullptr; ///< 参照行の対象への借用。数値指定の行は持たないので使わない。
};

/// @brief 1 つの所有者コンポーネントが点をどう持っているかの記述。
/// @note 呼び出しごとに作り直す値型で、コンポーネントの変更後は使わない。
struct ControlPointSourceView {
    ControlPointOwnerKind kind = ControlPointOwnerKind::WATER; ///< 記述したコンポーネントの種別。
    ControlPointSourceTraits traits; ///< 入力元モードの性質。
    bool hasRuntimeMode = false; ///< runtimeMode を持つコンポーネントか。Off-Mesh Link と LOD 中心は持たない。
    ControlPointRuntimeMode runtimeMode = ControlPointRuntimeMode::LIVE; ///< 現在の値を追うか、ベイクを使うか。
    std::size_t pointCount = 0; ///< 参照指定なら参照行の数、それ以外は数値点の数。Off-Mesh Link は常に 2、LOD 中心は参照指定のとき 1。
    std::vector<ControlPointRowRef> rows; ///< 参照指定のときだけ入る、順序付きの参照行。

    /// @brief 入力元が既知で、1 点以上を持つか。
    [[nodiscard]] FBZZ_ENGINE_API bool HasPoints() const;

    /// @brief 参照行のどれかが指定 GUID を指しているか。
    /// @param[in] guid 調べる TargetPoint の GUID。
    [[nodiscard]] FBZZ_ENGINE_API bool ReferencesGuid(std::string_view guid) const;
};

/// @brief 点の持ち方を記述する。
/// @param[in] component 記述するコンポーネント。
/// @return rows は参照指定のときだけ埋まる。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceView DescribeControlPointSource(const WaterComponent& component);
/// @brief スプラインの点の持ち方を記述する。
/// @param[in] component 記述するコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceView DescribeControlPointSource(const SplineComponent& component);
/// @brief ライン描画の点の持ち方を記述する。
/// @param[in] component 記述するコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceView DescribeControlPointSource(const LineRendererComponent& component);
/// @brief ナビメッシュ巡回の点の持ち方を記述する。
/// @param[in] component 記述するコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceView DescribeControlPointSource(const NavMeshPatrolComponent& component);
/// @brief ナビメッシュのオフメッシュリンクの点の持ち方を記述する。
/// @param[in] component 記述するコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceView DescribeControlPointSource(const NavMeshOffMeshLinkComponent& component);
/// @brief LOD グループの点の持ち方を記述する。
/// @param[in] component 記述するコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceView DescribeControlPointSource(const LODGroupComponent& component);

/// @brief 入力元モードだけが要る呼び出し向けの短縮。参照行は作らない。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceTraits ControlPointTraitsOf(const WaterComponent& component);
/// @brief スプラインの入力元モードを返す。参照行は作らない。
/// @param[in] component 対象のコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceTraits ControlPointTraitsOf(const SplineComponent& component);
/// @brief ライン描画の入力元モードを返す。参照行は作らない。
/// @param[in] component 対象のコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceTraits ControlPointTraitsOf(const LineRendererComponent& component);
/// @brief ナビメッシュ巡回の入力元モードを返す。参照行は作らない。
/// @param[in] component 対象のコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceTraits ControlPointTraitsOf(const NavMeshPatrolComponent& component);
/// @brief オフメッシュリンクの入力元モードを返す。参照行は作らない。
/// @param[in] component 対象のコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceTraits ControlPointTraitsOf(const NavMeshOffMeshLinkComponent& component);
/// @brief LOD グループの入力元モードを返す。参照行は作らない。
/// @param[in] component 対象のコンポーネント。
[[nodiscard]] FBZZ_ENGINE_API ControlPointSourceTraits ControlPointTraitsOf(const LODGroupComponent& component);

/// @brief 点列の座標がどの空間か。
enum class ControlPointPositionSpace : std::uint8_t {
    OWNER_LOCAL, ///< 所有者ローカル [m]。
    WORLD, ///< ワールド [m]。
};

/// @brief どの読み取り境界で解決するか。
enum class ControlPointResolveIntent : std::uint8_t {
    AUTHORING_INPUT, ///< コンポーネントの実行モードにかかわらず制作時の入力を解決する。署名はコンポーネントの現在の実行モードで採る。
    AUTHORING_READ, ///< 制作時の読み取り。参照を解決し、ベイクの鮮度も確かめる。
    RUNTIME_READ, ///< 実行時の読み取り。BAKED_STATIC は検証済みの数値ベイクだけを読む。
};

/// @brief 解決済みの 1 点。
struct OwnerControlPoint {
    std::uint32_t stableId = 0; ///< 元の行と同じ安定識別子。
    math::Vector3 position = math::Vector3::ZERO; ///< 点の位置 [m]。空間は OwnerControlPointList::space。
    const ObjectReference* target = nullptr; ///< 参照指定のとき、この点の元になった参照行への借用。数値指定は nullptr。
};

/// @brief 3 系統のどの入力元でも同じ形で返す、解決済みの点列。
/// @note 一度の読み取りのために作る値で、フレームをまたいで保持しない。
struct OwnerControlPointList {
    ControlPointOwnerKind kind = ControlPointOwnerKind::WATER; ///< 解決したコンポーネントの種別。
    ControlPointSourceTraits traits; ///< 解決時点の入力元モードの性質。
    ControlPointPositionSpace space = ControlPointPositionSpace::OWNER_LOCAL; ///< points の座標空間。
    std::vector<OwnerControlPoint> points; ///< 元の行の順序のまま並べた点。失敗時は空。
    bool valid = false; ///< 全点が解決でき、数値制約を満たすか。
    bool stale = false; ///< 静的ベイクが現在の入力と食い違っているか。
    std::uint64_t inputSignature = 0; ///< 変更検出用の署名。
};

/// @brief 点の解決を行う。Scene の所有者・参照先のワールド変換が同期済みであること。
/// @note 解決はこの呼び出しの境界ごとに行う。フレーム全体のキャッシュは持たない。
///       Resolver は参照先の Scene 内キャッシュを更新し、変更署名は参照先の姿勢に依存するため、
///       同じフレームでも編集や Transform 同期の前後で結果が変わるからである。
/// @param[in,out] scene 所有者と参照先を探す Scene。参照のキャッシュを更新する。
/// @param[in] ownerId 点を持つ GameObject。
/// @param[in,out] component 解決するコンポーネント。参照行の Scene 内キャッシュを更新する。
/// @param[in] intent 読み取り境界。
/// @return 失敗は valid=false。points は空。
[[nodiscard]] FBZZ_ENGINE_API OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    WaterComponent& component, ControlPointResolveIntent intent);
/// @brief スプラインの点を解決する。契約は水面の ResolveOwnerControlPoints と同じ。
/// @param[in,out] scene 所有者と参照先を探す Scene。
/// @param[in] ownerId 点を持つ GameObject。
/// @param[in,out] component 解決するコンポーネント。
/// @param[in] intent 読み取り境界。
[[nodiscard]] FBZZ_ENGINE_API OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    SplineComponent& component, ControlPointResolveIntent intent);
/// @brief ライン描画の点を解決する。契約は水面の ResolveOwnerControlPoints と同じ。
/// @param[in,out] scene 所有者と参照先を探す Scene。
/// @param[in] ownerId 点を持つ GameObject。
/// @param[in,out] component 解決するコンポーネント。
/// @param[in] intent 読み取り境界。
[[nodiscard]] FBZZ_ENGINE_API OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    LineRendererComponent& component, ControlPointResolveIntent intent);
/// @brief ナビメッシュ巡回の点を解決する。契約は水面の ResolveOwnerControlPoints と同じ。
/// @param[in,out] scene 所有者と参照先を探す Scene。
/// @param[in] ownerId 点を持つ GameObject。
/// @param[in] component 解決するコンポーネント。
/// @param[in] intent 読み取り境界。
[[nodiscard]] FBZZ_ENGINE_API OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    const NavMeshPatrolComponent& component, ControlPointResolveIntent intent);

/// @brief Off-Mesh Link の端点を解決する。points は始点・終点の 2 件で、座標はワールド。
/// @note RUNTIME_READ と AUTHORING_READ に差はない。実行モードを持たず、常に現在の値を読む。
[[nodiscard]] FBZZ_ENGINE_API OwnerControlPointList ResolveOwnerControlPoints(Scene& scene, EntityID ownerId,
    const NavMeshOffMeshLinkComponent& component, ControlPointResolveIntent intent);

/// @brief LOD 距離判定の中心を解決する。
/// @note 数値指定 (INLINE) は所有者の原点、参照指定は TargetPoint のワールド位置。参照が欠落・非アクティブ・非有限なら valid=false。
///       参照のキャッシュ (id・sceneGeneration) を更新する。
/// @param[in,out] scene 参照先を探す Scene。
/// @param[in] owner LOD を持つ GameObject。
/// @param[in,out] group 解決する LOD グループ。
/// @param[out] center 成功時のワールド位置 [m]。失敗時は所有者の原点。
/// @return 中心が有効なら true。
[[nodiscard]] FBZZ_ENGINE_API bool ResolveLODGroupCenter(Scene& scene, const GameObject& owner,
    LODGroupComponent& group, math::Vector3& center);

} // namespace fbzz::scene
