/// @file    AiDensityField.cs
/// @brief   Bounded 3D energy density, conservative flow and single-owner feeding reservoirs.
/// @author  Hasegawa Jin
/// @date    2026-10-11
using System;

namespace Fbzz.AI;

/// @brief AiDensityField の格子の設定を保存した見出し。呼び出し側は、これと対になる double の密度配列を一緒に保存する。スキーマ 1 はワールドの [m] と energy/m^3 を使う。
/// @note Caller stores this header and the matching double density array together; schema 1 uses world meters and energy/m³.
public struct AiDensitySnapshot
{
    /// @brief スナップショットの形式のバージョン。
    public uint Version;
    /// @brief Minimum は格子の最小角 (ワールド座標) [m]。
    /// Maximum は格子の最大角 (ワールド座標) [m]。
    public Vector3 Minimum, Maximum;
    /// @brief 各軸のセル数。
    public int CellsX, CellsY, CellsZ;
    /// @brief 1 セルの密度の上限 [energy/m^3]。
    public float Capacity;
    /// @brief フィールドの経過時間 [s]。
    public double Time;
    /// @brief スナップショットの由来を表す決定的な乱数の種。
    public ulong Seed;
}

/// @brief 餌などの密度を格子に持つ、純 managed の密度場。単一の所有者が順に使う。描画用のパーティクルは密度の利用者であって、密度の保存先ではない。
/// @note Pure managed, single-owner sequential service. Rendering particles are consumers of density, never its storage.
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/overview-of-mass-gameplay-in-unreal-engine Separating data-oriented simulation from representation.
public sealed class AiDensityField
{
    /// @brief 各軸のセル数の上限 (X が 32、Y が 16、Z が 32)。
    public const int MAX_CELLS_X = 32, MAX_CELLS_Y = 16, MAX_CELLS_Z = 32;
    /// @brief 全セル数の上限と、1 回の問い合わせで調べるセル数の上限。
    public const int MAX_CELLS = 16384, MAX_QUERY_CELLS = 1024;
    /// @brief スナップショットの形式のバージョン。
    public const uint SNAPSHOT_VERSION = 1;
    readonly Vector3 m_minimum, m_maximum;
    readonly int m_cellsX, m_cellsY, m_cellsZ, m_plane;
    readonly float m_capacity;
    readonly double m_dx, m_dy, m_dz, m_cellVolume;
    readonly double[] m_density, m_growth, m_flow;
    readonly int[] m_heap, m_seen, m_consumptionCells;
    readonly double[] m_heapDistance, m_consumptionAfter;
    int m_heapCount, m_queryEpoch;
    double m_time;
    ulong m_seed;

    /// @brief 密度場を作る。格子の範囲と容量は作成後に変えられない。Step と餌やりは乱数を使わない。
    /// @param minimum 範囲の最小角 (ワールド座標) [m]。
    /// @param maximum 範囲の最大角 (ワールド座標) [m]。各軸で minimum より大きいこと。
    /// @param cellsX X 方向のセル数。1 から 32。
    /// @param cellsY Y 方向のセル数。1 から 16。
    /// @param cellsZ Z 方向のセル数。1 から 32。
    /// @param capacity 1 セルの密度の上限 [energy/m^3]。0 より大きい有限値。
    /// @param initialDensity 全セルの初期密度 [energy/m^3]。0 以上 capacity 以下。
    /// @param seed スナップショットに記録する決定的な種。
    /// 不正な引数は ArgumentOutOfRangeException になる。
    /// @note Grid bounds and capacity are immutable; seed is deterministic snapshot provenance. Step and feeding consume no random stream.
    [ApiContract(Call = "any", Purity = ApiPurity.MANAGED, Coordinate = "world",
        ParameterUnits = new[] { "minimum=m", "maximum=m", "capacity=energy_per_m3", "initialDensity=energy_per_m3" },
        Failure = "invalid_bounds_grid_capacity_or_initial_density_throws")]
    public AiDensityField(Vector3 minimum, Vector3 maximum, int cellsX, int cellsY, int cellsZ,
        float capacity, float initialDensity = 0, ulong seed = 1)
    {
        if (!minimum.IsFinite || !maximum.IsFinite || maximum.X <= minimum.X || maximum.Y <= minimum.Y || maximum.Z <= minimum.Z
            || cellsX < 1 || cellsX > MAX_CELLS_X || cellsY < 1 || cellsY > MAX_CELLS_Y || cellsZ < 1 || cellsZ > MAX_CELLS_Z
            || !float.IsFinite(capacity) || capacity <= 0 || !float.IsFinite(initialDensity) || initialDensity < 0 || initialDensity > capacity)
            throw new ArgumentOutOfRangeException(nameof(capacity), "Density requires finite ordered bounds, a bounded positive grid and 0 <= initialDensity <= capacity.");
        m_minimum = minimum; m_maximum = maximum; m_cellsX = cellsX; m_cellsY = cellsY; m_cellsZ = cellsZ;
        m_capacity = capacity; m_seed = seed; m_plane = cellsX * cellsY;
        m_dx = ((double)maximum.X - minimum.X) / cellsX;
        m_dy = ((double)maximum.Y - minimum.Y) / cellsY;
        m_dz = ((double)maximum.Z - minimum.Z) / cellsZ;
        m_cellVolume = m_dx * m_dy * m_dz;
        int count = m_plane * cellsZ;
        m_density = new double[count]; m_growth = new double[count]; m_flow = new double[count];
        m_heap = new int[count]; m_heapDistance = new double[count]; m_seen = new int[count];
        m_consumptionCells = new int[MAX_QUERY_CELLS]; m_consumptionAfter = new double[MAX_QUERY_CELLS];
        Array.Fill(m_density, initialDensity);
    }

    /// @brief 全セルの数。
    public int CellCount => m_density.Length;
    /// @brief 1 セルの密度の上限 [energy/m^3]。
    public float Capacity => m_capacity;
    /// @brief フィールドの経過時間 [s]。Step が成功するたびに進む。
    public double Time => m_time;
    /// @brief スナップショットに記録される決定的な乱数の種。
    public ulong Seed => m_seed;
    /// @brief 範囲の最小角 (ワールド座標) [m]。
    public Vector3 Minimum => m_minimum;
    /// @brief 範囲の最大角 (ワールド座標) [m]。
    public Vector3 Maximum => m_maximum;
    /// @brief X 方向のセル数。
    public int CellsX => m_cellsX;
    /// @brief Y 方向のセル数。
    public int CellsY => m_cellsY;
    /// @brief Z 方向のセル数。
    public int CellsZ => m_cellsZ;
    /// @brief 直近の問い合わせ (FindFeedingGoal / TryConsumeSphere) で調べたセルの数。
    public int LastQueryCellCount { get; private set; }

    /// @brief 全セルの密度の積分 (総エネルギー)。全セルを走査するので、個別の密度の読み取りより低い頻度で使う診断用。
    /// @note Diagnostic O(CellCount) integral; use less often than individual density reads.
    [ApiContract(Read = "any", Purity = ApiPurity.MANAGED, Units = "energy")]
    public double TotalEnergy
    {
        get {
            double sum = 0, compensation = 0;
            foreach (double density in m_density) {
                double term = density * m_cellVolume - compensation;
                double next = sum + term;
                compensation = (next - sum) - term;
                sum = next;
            }
            return sum;
        }
    }

    /// @brief 位置が含まれるセルの密度を返す。密度はセルごとに一定とみなす。
    /// @param position ワールド座標 [m]。
    /// @return 密度 [energy/m^3]。範囲外や非有限の位置では 0。
    /// @note Sample is piecewise constant per cell. Outside bounds or a nonfinite position returns zero.
    [ApiContract(Call = "any", Purity = ApiPurity.MANAGED, Coordinate = "world", Units = "energy_per_m3")]
    public float ReadDensity(Vector3 position) => TryCell(position, out int cell) ? (float)m_density[cell] : 0;

    /// @brief 位置が含まれるセルの密度を設定する。
    /// @param position ワールド座標 [m]。
    /// @param density 設定する密度 [energy/m^3]。0 以上 Capacity 以下の有限値。
    /// @return 設定できれば true。不正な位置や密度では何も変えずに false。
    [ApiContract(Call = "any", Purity = ApiPurity.MANAGED, Coordinate = "world", ParameterUnits = new[] { "density=energy_per_m3" })]
    public bool TrySetDensity(Vector3 position, float density)
    {
        if (!float.IsFinite(density) || density < 0 || density > m_capacity || !TryCell(position, out int cell)) return false;
        m_density[cell] = density;
        return true;
    }

    /// @brief 密度場を 1 ステップ進める。成長はロジスティック、回復は空いている容量を補充し、流れは移流で隣のセルへ運ぶ。
    /// @param deltaSeconds 経過時間 [s]。0 から 0.5 の有限値。0 なら何もせず true。
    /// @param growthPerSecond 成長の速さ [1/s]。0 以上の有限値。
    /// @param recoveryPerSecond 回復の速さ [1/s]。0 以上の有限値。
    /// @param flowVelocity 流れの速度 [m/s]。速すぎるときは向きを保ったまま CFL 条件に収まるよう丸められる。
    /// @return 進められれば true。不正な入力では密度と時間を変えずに false。
    /// @note One low-frequency step is limited to 0.5 seconds. Growth is logistic; recovery replenishes available capacity.
    /// @note Flow uses original per-step donors, no-flux boundaries, capacity-limited flux and sum(abs(velocity)*dt/cellWidth) &lt;= 1.
    /// @see https://www.clawpack.org/riemann_book/html/Advection.html Conservation of mass and advection flux; FBZZ additionally bounds explicit transport fractions.
    [ApiContract(Call = "any", Purity = ApiPurity.MANAGED,
        ParameterUnits = new[] { "deltaSeconds=s", "growthPerSecond=1_per_s", "recoveryPerSecond=1_per_s", "flowVelocity=m_per_s" })]
    public bool Step(float deltaSeconds, float growthPerSecond, float recoveryPerSecond, Vector3 flowVelocity)
    {
        double nextTime = m_time + deltaSeconds;
        if (!float.IsFinite(deltaSeconds) || deltaSeconds < 0 || deltaSeconds > 0.5f || !double.IsFinite(nextTime)
            || !float.IsFinite(growthPerSecond) || growthPerSecond < 0 || !float.IsFinite(recoveryPerSecond) || recoveryPerSecond < 0
            || !flowVelocity.IsFinite) return false;
        if (deltaSeconds == 0) return true;
        double growth = (double)growthPerSecond * deltaSeconds, recovery = (double)recoveryPerSecond * deltaSeconds;
        for (int cell = 0; cell < CellCount; cell++) {
            double density = m_density[cell];
            double next = Math.Min(m_capacity, density + growth * density * (1 - density / m_capacity) + recovery * (m_capacity - density));
            m_growth[cell] = next; m_flow[cell] = next;
        }
        double fx = Math.Abs((double)flowVelocity.X) * deltaSeconds / m_dx;
        double fy = Math.Abs((double)flowVelocity.Y) * deltaSeconds / m_dy;
        double fz = Math.Abs((double)flowVelocity.Z) * deltaSeconds / m_dz;
        double cfl = fx + fy + fz;
        if (cfl > 1) { fx /= cfl; fy /= cfl; fz = Math.Min(fz / cfl, Math.Max(0, 1 - fx - fy)); }
        int sx = flowVelocity.X >= 0 ? 1 : -1, sy = flowVelocity.Y >= 0 ? 1 : -1, sz = flowVelocity.Z >= 0 ? 1 : -1;
        for (int z = 0; z < m_cellsZ; z++)
            for (int y = 0; y < m_cellsY; y++)
                for (int x = 0; x < m_cellsX; x++) {
                    int cell = x + m_cellsX * y + m_plane * z;
                    if (fx > 0 && x + sx >= 0 && x + sx < m_cellsX) Transfer(cell, cell + sx, fx);
                    if (fy > 0 && y + sy >= 0 && y + sy < m_cellsY) Transfer(cell, cell + sy * m_cellsX, fy);
                    if (fz > 0 && z + sz >= 0 && z + sz < m_cellsZ) Transfer(cell, cell + sz * m_plane, fz);
                }
        m_flow.AsSpan().CopyTo(m_density);
        m_time = nextTime;
        return true;
    }

    void Transfer(int source, int target, double fraction)
    {
        double amount = Math.Min(m_growth[source] * fraction, Math.Min(m_flow[source], m_capacity - m_flow[target]));
        if (amount <= 0) return;
        m_flow[source] = Math.Max(0, m_flow[source] - amount);
        m_flow[target] = Math.Min(m_capacity, m_flow[target] + amount);
    }

    /// @brief 球に交わるセルの中から、位置に近い順に最大 maxCells 個を調べ、密度が minimumDensity を超える最初のセルの中心を餌場の目標として返す。予算で打ち切るため、遠くの条件に合う餌場を見逃すことがある。目標はセルの中心なので、半径の外にセルの対角線の半分まではみ出すことがある。密度は変わらない。
    /// @param position 探索の中心 (ワールド座標) [m]。
    /// @param radius 探索半径 [m]。0 以上の有限値。
    /// @param maxCells 調べるセル数の上限。1 から 1024。
    /// @param goal 見つけた目標 (ワールド座標) [m]。見つからなければ 0。
    /// @param minimumDensity 目標にする最小の密度 [energy/m^3]。0 以上 Capacity 以下。
    /// @return 見つかれば true。引数が不正、または調べた範囲に条件に合うセルが無いときは false。
    /// @note Tests at most maxCells nearest sphere-intersecting cells; a budget can hide a farther qualifying reservoir.
    /// @note Goal is the selected cell center, which can lie up to half a cell diagonal beyond the query radius.
    [ApiContract(Call = "any", Purity = ApiPurity.MANAGED, Coordinate = "world",
        ParameterUnits = new[] { "radius=m", "minimumDensity=energy_per_m3" })]
    public bool FindFeedingGoal(Vector3 position, float radius, int maxCells, out Vector3 goal, float minimumDensity = 0)
    {
        goal = default;
        if (!ValidQuery(position, radius, maxCells) || !float.IsFinite(minimumDensity) || minimumDensity < 0 || minimumDensity > m_capacity) return false;
        BeginQuery(position);
        double squared = (double)radius * radius;
        while (LastQueryCellCount < maxCells && PopQuery(position, squared, out int cell)) {
            if (m_density[cell] > minimumDensity) { goal = CellCenter(cell); return true; }
        }
        return false;
    }

    /// @brief 球に交わるセルから、近い順にエネルギーを取り出して減らす。取り出す量はセルの密度の実際の減少量を体積で積分したもので、足りなければ少ない量 (または 0) で成功する。セル全体の貯蔵量を対象にするので、見た目のパーティクルを数えたり消したりはしない。浮動小数点の分解能より小さい要求は 0 を取り出す。成功した結果は次の呼び出しから見える。
    /// @param center 球の中心 (ワールド座標) [m]。
    /// @param radius 球の半径 [m]。0 以上の有限値。
    /// @param requestedEnergy 要求するエネルギー。0 以上の有限値。
    /// @param actualEnergy 実際に取り出したエネルギー。失敗時は 0。
    /// @param maxCells 調べるセル数の上限。1 から 1024。
    /// @return 処理できれば true。引数が不正なときは何も変えずに false。
    /// @note Energy is the actual reservoir reduction integrated over cell volume; insufficient density succeeds with less or zero energy.
    /// @note Sphere intersection selects coarse whole-cell reservoirs, rather than counting or destroying visual particles.
    /// @note Requested energy below a reservoir's floating-point resolution consumes zero; no unmeasured depletion is published.
    [ApiContract(Call = "any", Purity = ApiPurity.MANAGED, Coordinate = "world",
        ParameterUnits = new[] { "radius=m", "requestedEnergy=energy", "actualEnergy=energy" })]
    public bool TryConsumeSphere(Vector3 center, float radius, double requestedEnergy, out double actualEnergy, int maxCells = 256)
    {
        actualEnergy = 0;
        if (!ValidQuery(center, radius, maxCells) || !double.IsFinite(requestedEnergy) || requestedEnergy < 0) return false;
        if (radius == 0 || requestedEnergy == 0) { LastQueryCellCount = 0; return true; }
        BeginQuery(center);
        int staged = 0;
        double squared = (double)radius * radius;
        while (LastQueryCellCount < maxCells && actualEnergy < requestedEnergy && PopQuery(center, squared, out int cell)) {
            double density = m_density[cell], remaining = requestedEnergy - actualEnergy;
            double amount = Math.Min(density * m_cellVolume, remaining);
            double after = Math.Max(0, density - amount / m_cellVolume);
            double removed = (density - after) * m_cellVolume;
            // 密度の最小刻みを引くと要求残量を超える場合は、質量を残す方向に丸める。
            for (int adjustment = 0; removed > remaining && adjustment < 4; adjustment++) {
                after = Math.BitIncrement(after);
                removed = (density - after) * m_cellVolume;
            }
            if (removed <= 0 || removed > remaining || after < 0 || after > density) continue;
            m_consumptionCells[staged] = cell; m_consumptionAfter[staged] = after; staged++;
            actualEnergy += removed;
        }
        for (int index = 0; index < staged; index++) m_density[m_consumptionCells[index]] = m_consumptionAfter[index];
        return true;
    }

    /// @brief 密度の配列と見出しを書き出す。見出しと先頭 CellCount 個の密度をセットで保存する。
    /// @param densities 出力先。CellCount 以上の長さが必要で、余った部分は変更されない。
    /// @param snapshot 見出し。失敗時は default。
    /// @return 書き出せれば true。出力先が短いときは何も書かずに false。
    /// @note Store the header and first CellCount density doubles together; caller tail is untouched.
    [ApiContract(Call = "any", Purity = ApiPurity.MANAGED, Failure = "insufficient_storage_returns_false_without_writes")]
    public bool TrySave(Span<double> densities, out AiDensitySnapshot snapshot)
    {
        snapshot = default;
        if (densities.Length < CellCount) return false;
        m_density.AsSpan().CopyTo(densities);
        snapshot = new() { Version = SNAPSHOT_VERSION, Minimum = m_minimum, Maximum = m_maximum,
            CellsX = m_cellsX, CellsY = m_cellsY, CellsZ = m_cellsZ, Capacity = m_capacity, Time = m_time, Seed = m_seed };
        return true;
    }

    /// @brief 保存した密度と見出しから状態を復元する。先に同じ範囲・セル数・容量の密度場を作っておく。データはコピーされ、呼び出し側の配列への参照は保持しない。バージョン・形状・時間・全密度を検証してから一度だけ書き換える。
    /// @param snapshot TrySave で得た見出し。
    /// @param densities TrySave で得た密度。CellCount 以上の長さが必要。
    /// @return 復元できれば true。不正なデータでは何も変えずに false。
    /// @note Construct matching geometry/capacity before restoring; this copies data and retains no caller array references.
    [ApiContract(Call = "any", Purity = ApiPurity.MANAGED, Failure = "invalid_snapshot_returns_false_without_field_changes")]
    public bool TryRestore(in AiDensitySnapshot snapshot, ReadOnlySpan<double> densities)
    {
        if (snapshot.Version != SNAPSHOT_VERSION || snapshot.CellsX != m_cellsX || snapshot.CellsY != m_cellsY || snapshot.CellsZ != m_cellsZ
            || !snapshot.Minimum.Equals(m_minimum) || !snapshot.Maximum.Equals(m_maximum) || snapshot.Capacity != m_capacity
            || !double.IsFinite(snapshot.Time) || snapshot.Time < 0 || densities.Length < CellCount) return false;
        for (int cell = 0; cell < CellCount; cell++)
            if (!double.IsFinite(densities[cell]) || densities[cell] < 0 || densities[cell] > m_capacity) return false;
        densities[..CellCount].CopyTo(m_density);
        m_time = snapshot.Time; m_seed = snapshot.Seed;
        LastQueryCellCount = 0;
        return true;
    }

    bool TryCell(Vector3 position, out int cell)
    {
        cell = 0;
        if (!position.IsFinite || position.X < m_minimum.X || position.Y < m_minimum.Y || position.Z < m_minimum.Z
            || position.X > m_maximum.X || position.Y > m_maximum.Y || position.Z > m_maximum.Z) return false;
        cell = ClosestCell(position);
        return true;
    }
    static int AxisCell(float position, float minimum, double width, int count)
    {
        double value = ((double)position - minimum) / width;
        return value <= 0 ? 0 : value >= count ? count - 1 : (int)value;
    }
    int ClosestCell(Vector3 position) => AxisCell(position.X, m_minimum.X, m_dx, m_cellsX)
        + m_cellsX * AxisCell(position.Y, m_minimum.Y, m_dy, m_cellsY)
        + m_plane * AxisCell(position.Z, m_minimum.Z, m_dz, m_cellsZ);
    static bool ValidQuery(Vector3 center, float radius, int maxCells) => center.IsFinite && float.IsFinite(radius)
        && radius >= 0 && maxCells >= 1 && maxCells <= MAX_QUERY_CELLS;

    void BeginQuery(Vector3 position)
    {
        LastQueryCellCount = 0; m_heapCount = 0;
        if (m_queryEpoch == int.MaxValue) { Array.Clear(m_seen); m_queryEpoch = 0; }
        m_queryEpoch++;
        Enqueue(ClosestCell(position), position);
    }
    bool PopQuery(Vector3 position, double radiusSquared, out int cell)
    {
        cell = 0;
        if (m_heapCount == 0 || m_heapDistance[0] > radiusSquared) return false;
        cell = m_heap[0];
        int last = --m_heapCount;
        if (last > 0) {
            int nextCell = m_heap[last]; double nextDistance = m_heapDistance[last]; int hole = 0;
            while (hole * 2 + 1 < last) {
                int child = hole * 2 + 1;
                if (child + 1 < last && Before(m_heapDistance[child + 1], m_heap[child + 1], m_heapDistance[child], m_heap[child])) child++;
                if (!Before(m_heapDistance[child], m_heap[child], nextDistance, nextCell)) break;
                m_heap[hole] = m_heap[child]; m_heapDistance[hole] = m_heapDistance[child]; hole = child;
            }
            m_heap[hole] = nextCell; m_heapDistance[hole] = nextDistance;
        }
        LastQueryCellCount++;
        int x = cell % m_cellsX, y = cell / m_cellsX % m_cellsY, z = cell / m_plane;
        if (x > 0) Enqueue(cell - 1, position);
        if (x + 1 < m_cellsX) Enqueue(cell + 1, position);
        if (y > 0) Enqueue(cell - m_cellsX, position);
        if (y + 1 < m_cellsY) Enqueue(cell + m_cellsX, position);
        if (z > 0) Enqueue(cell - m_plane, position);
        if (z + 1 < m_cellsZ) Enqueue(cell + m_plane, position);
        return true;
    }
    static bool Before(double aDistance, int aCell, double bDistance, int bCell) => aDistance < bDistance || aDistance == bDistance && aCell < bCell;
    void Enqueue(int cell, Vector3 position)
    {
        if (m_seen[cell] == m_queryEpoch) return;
        m_seen[cell] = m_queryEpoch;
        double distance = CellDistanceSquared(cell, position);
        int hole = m_heapCount++;
        while (hole > 0) {
            int parent = (hole - 1) / 2;
            if (!Before(distance, cell, m_heapDistance[parent], m_heap[parent])) break;
            m_heap[hole] = m_heap[parent]; m_heapDistance[hole] = m_heapDistance[parent]; hole = parent;
        }
        m_heap[hole] = cell; m_heapDistance[hole] = distance;
    }
    double CellDistanceSquared(int cell, Vector3 position)
    {
        int x = cell % m_cellsX, y = cell / m_cellsX % m_cellsY, z = cell / m_plane;
        double dx = AxisDistance(position.X, m_minimum.X + x * m_dx, m_dx);
        double dy = AxisDistance(position.Y, m_minimum.Y + y * m_dy, m_dy);
        double dz = AxisDistance(position.Z, m_minimum.Z + z * m_dz, m_dz);
        return dx * dx + dy * dy + dz * dz;
    }
    static double AxisDistance(double position, double minimum, double width) => position < minimum ? minimum - position : position > minimum + width ? position - minimum - width : 0;
    Vector3 CellCenter(int cell) => new((float)(m_minimum.X + (cell % m_cellsX + 0.5) * m_dx),
        (float)(m_minimum.Y + (cell / m_cellsX % m_cellsY + 0.5) * m_dy), (float)(m_minimum.Z + (cell / m_plane + 0.5) * m_dz));
}
