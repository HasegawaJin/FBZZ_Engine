/// @file    compare.ts
/// @brief   実行群の集計、変化率、判定 (benchmark-report.md §3)。
/// @author  Hasegawa Jin
/// @date    2026-09-18

import type { BenchEnvironment, BenchRun, BenchSettings, ResultKind } from './schema.ts';

/// @brief 変化なしとみなす幅。実測した実行ごとのばらつき (約 2%) を上回るように決めた。
export const NEUTRAL_BAND = 0.03;
/// @brief これ以上遅くなったら «悪化»。NEUTRAL_BAND との間は «注意»。
export const REGRESSION_THRESHOLD = 0.05;
/// @brief 基準・候補とも この値未満なら «その場面では何もしていない» とみなして表から外す。
export const IDLE_THRESHOLD = 0.05;

export type Verdict = 'improved' | 'neutral' | 'caution' | 'regressed';

export interface Side {
    /// @brief 各実行の中央値の中央値。
    value: number;
    /// @brief 各実行の中央値 (実行順)。
    runs: number[];
    /// @brief (最大 − 最小) / value。実行間のばらつき。
    spread: number;
}

export interface Row {
    kind: ResultKind;
    name: string;
    phase: string;
    unit: string;
    baseline: Side;
    candidate: Side;
    /// @brief (候補 − 基準) / 基準。負なら速くなった。
    change: number;
    verdict: Verdict;
    /// @brief 変化の大きさが実行間のばらつきより小さい。
    withinNoise: boolean;
}

export interface Group {
    label: string;
    runs: BenchRun[];
    environment: BenchEnvironment;
    settings: BenchSettings;
}

export interface Comparison {
    baseline: Group;
    candidate: Group;
    rows: Row[];
    /// @brief 種類ごとの変化率の幾何平均 (比の幾何平均 − 1)。
    summary: Record<ResultKind, { change: number; count: number } | null>;
    counts: Record<Verdict, number>;
    /// @brief 基準と候補で測定条件が食い違う項目。空でなければ比較の前提が崩れている。
    mismatches: string[];
}

export function Median(values: number[]): number {
    const sorted = [...values].sort((a, b) => a - b);
    const middle = Math.floor(sorted.length / 2);
    return sorted.length % 2 === 1 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2;
}

export function Classify(change: number): Verdict {
    if (change <= -NEUTRAL_BAND) return 'improved';
    if (change < NEUTRAL_BAND) return 'neutral';
    if (change < REGRESSION_THRESHOLD) return 'caution';
    return 'regressed';
}

function Key(kind: string, name: string, phase: string): string {
    return `${kind}\u0000${name}\u0000${phase}`;
}

function MakeSide(runs: number[]): Side {
    const value = Median(runs);
    const spread = value > 0 ? (Math.max(...runs) - Math.min(...runs)) / value : 0;
    return { value, runs, spread };
}

/// @brief ラベルごとに実行をまとめる。並びは最初に現れた順。
export function GroupByLabel(runs: BenchRun[]): Group[] {
    const groups = new Map<string, BenchRun[]>();
    for (const run of runs) {
        const list = groups.get(run.label) ?? [];
        list.push(run);
        groups.set(run.label, list);
    }
    return [...groups].map(([label, list]) => ({
        label,
        runs: list,
        environment: list[0].environment,
        settings: list[0].settings,
    }));
}

function FindMismatches(baseline: Group, candidate: Group): string[] {
    const mismatches: string[] = [];
    const all = [...baseline.runs, ...candidate.runs];
    const fields: [string, (run: BenchRun) => string | number][] = [
        ['CPU', (run) => run.environment.cpu],
        ['configuration', (run) => run.environment.config],
        ['steps', (run) => run.settings.steps],
        ['warmup', (run) => run.settings.warmup],
        ['repeats', (run) => run.settings.repeats],
        ['ops', (run) => run.settings.ops],
    ];
    for (const [name, read] of fields) {
        const values = new Set(all.map(read));
        if (values.size > 1) mismatches.push(`${name}: ${[...values].join(' / ')}`);
    }
    return mismatches;
}

export function Compare(baseline: Group, candidate: Group): Comparison {
    const collect = (group: Group) => {
        const byKey = new Map<string, { kind: ResultKind; name: string; phase: string; unit: string; runs: number[] }>();
        for (const run of group.runs) {
            for (const result of run.results) {
                const key = Key(result.kind, result.name, result.phase);
                const entry = byKey.get(key) ?? { kind: result.kind, name: result.name, phase: result.phase, unit: result.unit, runs: [] };
                entry.runs.push(result.median);
                byKey.set(key, entry);
            }
        }
        return byKey;
    };
    // 同じ種類・名前・フェーズを持つ測定だけを、基準と候補の間で対応付ける。
    const baselineResults = collect(baseline);
    const candidateResults = collect(candidate);

    const rows: Row[] = [];
    for (const [key, baselineResult] of baselineResults) {
        const candidateResult = candidateResults.get(key);
        if (!candidateResult) {
            continue;
        }

        // 両方とも実質的に休止している項目は変化率がノイズに支配される。
        const baselineSide = MakeSide(baselineResult.runs);
        const candidateSide = MakeSide(candidateResult.runs);
        const bothIdle = baselineSide.value < IDLE_THRESHOLD && candidateSide.value < IDLE_THRESHOLD;
        if (bothIdle) {
            continue;
        }

        const change = baselineSide.value > 0 ? (candidateSide.value - baselineSide.value) / baselineSide.value : 0;
        rows.push({
            kind: baselineResult.kind, name: baselineResult.name, phase: baselineResult.phase, unit: baselineResult.unit,
            baseline: baselineSide, candidate: candidateSide, change,
            verdict: Classify(change),
            withinNoise: Math.abs(change) < Math.max(baselineSide.spread, candidateSide.spread),
        });
    }

    // 所要時間の比を種類ごとに幾何平均する。基準が 0 の項目は比を定義できない。
    const summary: Comparison['summary'] = { scene: null, micro: null, water: null };
    for (const kind of ['scene', 'micro', 'water'] as const) {
        const ratios = rows
            .filter((row) => row.kind === kind && row.baseline.value > 0)
            .map((row) => row.candidate.value / row.baseline.value);
        if (ratios.length > 0) {
            const logMean = ratios.reduce((sum, ratio) => sum + Math.log(ratio), 0) / ratios.length;
            summary[kind] = { change: Math.exp(logMean) - 1, count: ratios.length };
        }
    }

    const counts: Record<Verdict, number> = { improved: 0, neutral: 0, caution: 0, regressed: 0 };
    for (const row of rows) counts[row.verdict]++;

    return { baseline, candidate, rows, summary, counts, mismatches: FindMismatches(baseline, candidate) };
}

export const VERDICT_TEXT: Record<Verdict, string> = {
    improved: 'Improved',
    neutral: 'Unchanged',
    caution: 'Caution',
    regressed: 'Regressed',
};

export function FormatChange(change: number): string {
    const percent = change * 100;
    const magnitude = `${Math.abs(percent).toFixed(1)}%`;
    if (percent > 0) return `+${magnitude}`;
    if (percent < 0) return `−${magnitude}`;
    return `±${magnitude}`;
}

export function FormatValue(value: number): string {
    if (value >= 100) return value.toFixed(1);
    if (value >= 1) return value.toFixed(2);
    return value.toFixed(3);
}

export function PhaseText(kind: ResultKind, phase: string): string {
    if (kind === 'micro') return '1 op';
    if (kind === 'water') return phase;
    if (phase === 'simulate') return 'Simulate';
    if (phase === 'present') return 'Present';
    return phase;
}

export function DescribeCommit(environment: BenchEnvironment): string {
    const commit = environment.commit.length > 12 ? environment.commit.slice(0, 8) : environment.commit;
    return environment.dirty ? `${commit} + uncommitted changes` : commit;
}
