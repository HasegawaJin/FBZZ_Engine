/// @file    CrowdSimulation.hpp
/// @brief   呼び出し側のスナップショットを使う、処理量を制限した 3D 群衆の判断と連続的な操舵。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#pragma once
#include <Engine/Api.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::ai {

/// @brief 個体が判断で選ぶ行動の意図。
enum class CrowdIntent : std::uint32_t { WANDER, SEEK, ARRIVE, PURSUE, FLEE, HOLD, EXTERNAL };
/// @brief 意図から決まる操舵の行動モード。
enum class CrowdMode : std::uint32_t { CRUISE, FLEE, PURSUE, ARRIVE, HOLD };
/// @brief CrowdAgent::flags のビット。
namespace CrowdFlags {
inline constexpr std::uint32_t ACTIVE = 1;
inline constexpr std::uint32_t REQUEST_DECISION = 2;
inline constexpr std::uint32_t OVERRIDE_STEERING = 4;
}
/// @brief CrowdAgent::events のビット。ステップ中の出来事を示す。
namespace CrowdEvents {
inline constexpr std::uint32_t MODE_CHANGED = 1;
inline constexpr std::uint32_t THREAT_ENTERED = 2;
inline constexpr std::uint32_t THREAT_LEFT = 4;
inline constexpr std::uint32_t ARRIVED = 8;
inline constexpr std::uint32_t CONSTRAINED = 16;
inline constexpr std::uint32_t RECOVERED = 32;
}

/// @note 距離はワールド空間の [m]、間隔と記憶時間は [s]。1 シミュレーションで 1 生息域を扱う。
struct CrowdSettings {
    math::Vector3 minimum{-50, -20, -50}; ///< 生息域の最小角 (ワールド空間 [m])。
    math::Vector3 maximum{50, 0, 50}; ///< 生息域の最大角 (ワールド空間 [m])。
    math::Vector3 observer{}; ///< 観測者のワールド座標 [m]。判断間隔の距離段階を決める。
    float nearDistance = 25; ///< 観測者からこの距離 [m] 以内を近距離段階とする。
    float midDistance = 85; ///< 観測者からこの距離 [m] 以内を中距離段階とする。nearDistance 以上であること。
    float nearInterval = 0.1f; ///< 近距離段階の判断間隔 [s]。
    float midInterval = 0.25f; ///< 中距離段階の判断間隔 [s]。
    float farInterval = 1; ///< 遠距離段階の判断間隔 [s]。
    float maximumDelta = 0.1f; ///< 1 ステップで進める時間の上限 [s]。(0, 1] の範囲。
    float deltaSeconds = 0; ///< このステップで経過した時間 [s]。判断タイマーや恐怖の減衰に使う。
    std::uint32_t maximumDecisions = 256; ///< 1 ステップで行える判断回数の上限。
    std::uint32_t candidateLimit = 36; ///< 近傍探索で検査する候補数の上限。
    std::uint32_t neighborLimit = 12; ///< 近傍として採用する個体数の上限。candidateLimit 以下であること。
    std::uint32_t decisionCursor = 0; ///< 判断を始める個体の開始位置。前回の統計の値を渡すと公平に巡回する。
    float fearDecay = 0.5f; ///< 恐怖の減衰速度 [1/s]。
    float threatMemory = 1.5f; ///< 近傍の恐怖を受け取った個体が脅威を覚えておく時間 [s]。
    float avoidanceLookahead = 0.5f; ///< 障害物回避で現在速度から先読みする時間 [s]。
    std::uint32_t reserved = 0; ///< 予約。0 であること。
};

/// @note グループ化は個体単位。プロファイルは魚固有の処理を持たず、種別や移動方針を定義する。
struct CrowdProfile {
    float neighborRadius = 2; ///< 近傍とみなす半径 [m]。
    float separationRadius = 0.6f; ///< この距離 [m] 以内の個体から離れる分離半径。
    float cohesion = 0.4f; ///< 近傍の重心へ寄る結合の重み。
    float alignment = 0.5f; ///< 近傍の向きに合わせる整列の重み。
    float separation = 1.2f; ///< 近傍から離れる分離の重み。
    float goalWeight = 1; ///< 目標方向へ向かう重み。
    float cruiseSpeed = 1; ///< 巡航時の速さ [m/s]。
    float fleeSpeed = 2; ///< 逃走時の速さ [m/s]。
    float maximumAcceleration = 3; ///< 加速度の上限 [m/s^2]。
    float maximumTurnRate = 2; ///< 旋回速度の上限 [rad/s]。
    float arrivalRadius = 0.2f; ///< 目標に到着したとみなす半径 [m]。
    float slowingRadius = 2; ///< 目標へ向かう際に減速を始める半径 [m]。
    float bodyRadius = 0.15f; ///< 障害物回避と床天井への余白に使う体半径 [m]。
    float floorOffset = 0.3f; ///< 床からの目標高さ [m]。
    float floorAttraction = 2; ///< 床へ引き寄せる強さ [1/s]。
    std::uint32_t followFloor = 0; ///< 1 のとき床の高さに追従する。0 か 1 であること。
};

/// @note 入力と出力のスナップショットは別々に保持する。乱数状態、判断、脅威の記憶は個体ごとに持つ。
/// @note 上下限は地形サンプルからキャッシュしたワールド Y の包絡。3D 経路探索は行わない。
struct CrowdAgent {
    math::Vector3 position{}; ///< 現在位置 (ワールド空間 [m])。
    math::Vector3 velocity{}; ///< 現在速度 (ワールド空間 [m/s])。
    math::Vector3 desiredVelocity{}; ///< 判断で決めた目標速度 [m/s]。操舵はこれへ近づける。
    math::Vector3 goal{}; ///< 移動先 (ワールド空間 [m])。
    math::Vector3 target{}; ///< 追跡や逃走の対象の位置 (ワールド空間 [m])。
    math::Vector3 targetVelocity{}; ///< 追跡対象の速度 [m/s]。移動先の予測に使う。
    math::Vector3 externalVelocity{}; ///< 外部から与える速度 [m/s]。EXTERNAL 意図のときに使う。
    math::Vector3 dangerPosition{}; ///< 直近の脅威の位置 (ワールド空間 [m])。逃走方向の基準。
    float floor = -20; ///< 移動できる下限のワールド Y [m]。
    float ceiling = 0; ///< 移動できる上限のワールド Y [m]。
    float fear = 0; ///< 恐怖の強さ。時間とともに減衰する。
    float decisionIn = 0; ///< 次の判断までの残り時間 [s]。
    float decisionAge = 0; ///< 直近の判断からの経過時間 [s]。
    float threatIn = 0; ///< 脅威の記憶が残る時間 [s]。正の間は脅威を受けているとみなす。
    float stuckSeconds = 0; ///< 拘束されて動けない連続時間 [s]。
    std::uint32_t seed = 1; ///< 個体ごとの乱数状態。
    std::uint32_t group = 0; ///< グループ番号。近傍の絞り込みに使う。
    std::uint32_t profile = 0; ///< CrowdProfile の添字。
    CrowdIntent intent = CrowdIntent::WANDER; ///< 現在の意図。
    std::uint32_t flags = CrowdFlags::ACTIVE; ///< CrowdFlags のビット和。
    std::uint32_t events = 0; ///< このステップで発生した CrowdEvents のビット和。
    CrowdMode mode = CrowdMode::CRUISE; ///< 現在の行動モード。
    std::uint32_t senseGroup = UINT32_MAX; ///< 近傍検知の対象グループ。UINT32_MAX なら全グループ。
    std::int32_t sensedIndex = -1; ///< 最近傍の個体の添字。見つからなければ -1。
    float sensedDistance = 0; ///< 最近傍の個体までの距離 [m]。
};

/// @brief 個体に恐怖を与える球状の脅威。
struct CrowdThreat {
    math::Vector3 position{}; ///< 脅威の中心 (ワールド空間 [m])。
    float radius = 5; ///< 脅威の影響半径 [m]。
    float strength = 1; ///< 脅威の強さ。
    float memory = 1.5f; ///< 影響を受けた個体が脅威を覚えておく時間 [s]。
    std::uint32_t group = UINT32_MAX; ///< 対象グループ。UINT32_MAX なら全グループ。
};
/// @brief 個体が避ける球状の障害物。
struct CrowdObstacle {
    math::Vector3 position{}; ///< 障害物球の中心 (ワールド空間 [m])。
    float radius = 1; ///< 障害物球の半径 [m]。
};
/// @brief 1 回の StepCrowd の処理量と運動の最大値。
struct CrowdStats {
    std::uint32_t decisions = 0; ///< 実行した判断の回数。
    std::uint32_t candidateTests = 0; ///< 近傍候補を検査した回数。
    std::uint32_t neighbors = 0; ///< 採用した近傍の数。
    std::uint32_t deferredDecisions = 0; ///< 予算超過で次回へ持ち越した判断の数。
    std::uint32_t constraints = 0; ///< 壁や障害物で拘束された回数。
    std::uint32_t recoveries = 0; ///< 拘束から復帰した回数。
    std::uint32_t threatReactions = 0; ///< 脅威に反応した回数。
    std::uint32_t occupiedCells = 0; ///< 占有された空間格子セルの数。
    std::uint32_t decisionCursor = 0; ///< 次回の判断開始位置。次の CrowdSettings::decisionCursor に渡す。
    float maximumAcceleration = 0; ///< このステップでの加速度の最大値 [m/s^2]。
    float maximumTurn = 0; ///< このステップでの旋回量の最大値 [rad/s]。
};

/// @brief バッチ間で一時領域の容量を再利用する。ワールドや個体の識別子は保持しない。
class CrowdWorkspace {
public:
    /// @brief 計測やリアルタイム処理を始める前に必要な容量を確保する。
    FBZZ_ENGINE_API void Reserve(std::size_t capacity);
private:
    /// @note 球はバッチごとに再構築する。候補は元入力の添字で、StepCrowd の外部へ渡さない。
    struct SpatialIndex {
        struct Bounds {
            double minimum[3]{}, maximum[3]{}; ///< 球の AABB の最小角と最大角 (丸め余白込み)。
        };
        struct Node {
            Bounds bounds; ///< 球を囲む AABB。
            std::uint16_t begin = 0, end = 0, left = 0, right = 0; ///< 子ノードと要素範囲の添字。begin/end は m_order、left/right は m_nodes を指す。
        };
        std::vector<Bounds> m_bounds; ///< 入力球ごとの AABB。
        std::vector<Node> m_nodes; ///< 二分木のノード列。
        std::vector<std::uint16_t> m_order; ///< 葉が参照する入力球の添字を並べ替えたもの。
        std::size_t m_count = 0; ///< 登録した球の数。
        std::size_t m_nodeCount = 0; ///< 構築済みノードの数。
        FBZZ_ENGINE_API void Reserve(std::size_t capacity);
        template<class Sphere> void Build(std::span<const Sphere> spheres);
        /// @note 問い合わせが安全に行えない場合や探索量が固定上限を超えた場合は、全添字を入力順で返す。
        FBZZ_ENGINE_API std::size_t Query(math::Vector3 position, float radius, std::span<std::uint16_t> candidates) const;
        FBZZ_ENGINE_API std::size_t All(std::span<std::uint16_t> candidates) const;
        /// @note オペランドの大きさに応じた浮動小数点の丸め余白を境界に加え、従来の球判定を最終判定に使う。
        FBZZ_ENGINE_API static Bounds MakeBounds(math::Vector3 position, float radius);
        FBZZ_ENGINE_API static bool Overlaps(const Bounds& left, const Bounds& right);
    };
    struct Cell {
        int x = 0, y = 0, z = 0, head = -1; ///< セルの整数座標 (x, y, z) と、このセルに属する個体の連結リスト先頭 (なければ -1)。
        std::uint32_t stamp = 0; ///< セルが現在のステップで使われているかを示す世代番号。
    };
    std::vector<Cell> m_cells; ///< 空間格子のセル。ハッシュで引く。
    std::vector<int> m_next; ///< 個体の連結リストで次の個体の添字。
    std::uint32_t m_stamp = 0; ///< セルの世代番号。ステップごとに進めて消去を省く。
    SpatialIndex m_threats, m_obstacles; ///< 脅威と障害物の空間索引。
    friend FBZZ_ENGINE_API bool StepCrowd(const CrowdSettings&, std::span<const CrowdProfile>, std::span<const CrowdAgent>,
                          std::span<const CrowdThreat>, std::span<const CrowdObstacle>, std::span<CrowdAgent>,
                          CrowdStats&, CrowdWorkspace&);
};

/// @brief 独立したスナップショットに対し、回数制限付きの判断と脅威回避を含む連続的な移動を 1 回行う。
/// @param[in] settings 生息域と観測者のワールド座標、更新間隔 [s]、判断予算。
/// @param[in] profiles 個体が添字で参照する操舵プロファイル。
/// @param[in] agents 更新前の個体をスロット順に並べたスナップショット。
/// @param[in] threats 位置・半径・強度と記憶時間を持つワールド空間の脅威。
/// @param[in] obstacles 回避対象とするワールド空間の障害物球。
/// @param[out] output 更新後の個体を先頭から入力順に格納する。書き込み範囲は agents と重ねない。
/// @param[out] stats この更新での処理件数、運動の最大値、次回の判断開始位置。
/// @param[in,out] workspace 呼び出し側が所有し、バッチをまたいで一時領域の容量を再利用する。
/// @return 不正な入力や同じ領域を参照する入出力では false を返し、出力と統計は変更しない。
/// @note 判断の上限は決定的な処理回数で指定する。脅威回避の操舵は上限の対象外。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/overview-of-mass-gameplay-in-unreal-engine Unreal Engine の MassGameplay 概要
/// @see https://www.red3d.com/cwr/boids/ Craig Reynolds, Boids
[[nodiscard]] FBZZ_ENGINE_API bool StepCrowd(const CrowdSettings& settings, std::span<const CrowdProfile> profiles,
                             std::span<const CrowdAgent> agents, std::span<const CrowdThreat> threats,
                             std::span<const CrowdObstacle> obstacles, std::span<CrowdAgent> output,
                             CrowdStats& stats, CrowdWorkspace& workspace);

static_assert(sizeof(CrowdSettings) == 96);
static_assert(sizeof(CrowdProfile) == 64);
static_assert(sizeof(CrowdAgent) == 164);
static_assert(sizeof(CrowdThreat) == 28);
static_assert(sizeof(CrowdObstacle) == 16);
static_assert(sizeof(CrowdStats) == 44);
}
