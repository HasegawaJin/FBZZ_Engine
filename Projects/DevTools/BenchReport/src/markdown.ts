/// @file    markdown.ts
/// @brief   Markdown 比較レポートの描画。
/// @author  Hasegawa Jin
/// @date    2026-09-18

import {
    DescribeCommit, FormatChange, FormatValue, NEUTRAL_BAND, PhaseText, REGRESSION_THRESHOLD, VERDICT_TEXT,
    type Comparison, type Row,
} from './compare.ts';
import type { ResultKind } from './schema.ts';
import { EscapeMarkdownCell } from './text.ts';

export interface ReportMeta {
    title: string;
    /// @brief レポートを作った日 (YYYY-MM-DD)。
    date: string;
    /// @brief 出力先から Docs/design/benchmark-report.md への相対パス (/ 区切り)。
    designLink: string;
}

const KIND_TITLE: Record<ResultKind, string> = {
    scene: 'Physics scenes (per step)',
    micro: 'Math operations (per operation)',
    water: 'Water TargetPoint workset',
};

function Table(rows: Row[]): string[] {
    const lines = [
        '| Item | Measurement | Baseline | Candidate | Change | Verdict | Spread |',
        '|---|---|---:|---:|---:|---|---:|',
    ];
    for (const row of rows) {
        const spread = Math.max(row.baseline.spread, row.candidate.spread);
        const verdict = VERDICT_TEXT[row.verdict] + (row.withinNoise && row.verdict !== 'neutral' ? ' (within noise)' : '');
        lines.push(`| ${EscapeMarkdownCell(row.name)} | ${PhaseText(row.kind, row.phase)} | ${FormatValue(row.baseline.value)} ${row.unit} | ` +
            `${FormatValue(row.candidate.value)} ${row.unit} | **${FormatChange(row.change)}** | ${verdict} | ${(spread * 100).toFixed(1)}% |`);
    }
    return lines;
}

export function RenderMarkdown(comparison: Comparison, meta: ReportMeta, chartFile = 'chart.svg'): string {
    const { baseline, candidate } = comparison;
    const env = candidate.environment;
    const settings = candidate.settings;
    const lines: string[] = [];

    lines.push(`# ${meta.title}`, '');
    const headline: string[] = [];
    for (const kind of ['scene', 'micro', 'water'] as const) {
        const summary = comparison.summary[kind];
        if (summary) headline.push(`${KIND_TITLE[kind]}: **${FormatChange(summary.change)}** (geometric mean of ${summary.count} items)`);
    }
    if (headline.length > 0) lines.push(...headline.map((text) => `- ${text}`), '');
    lines.push(`Improved ${comparison.counts.improved} / Unchanged ${comparison.counts.neutral} / Caution ${comparison.counts.caution} / Regressed ${comparison.counts.regressed}`, '');
    lines.push(`![${EscapeMarkdownCell(candidate.label)} change](${chartFile})`, '');

    for (const kind of ['scene', 'micro', 'water'] as const) {
        const rows = comparison.rows.filter((row) => row.kind === kind);
        if (rows.length === 0) continue;
        lines.push(`## ${KIND_TITLE[kind]}`, '', ...Table(rows), '');
    }

    lines.push('## Measurement conditions', '');
    lines.push('| Item | Value |', '|---|---|');
    lines.push(`| Baseline (${EscapeMarkdownCell(baseline.label)}) | \`${DescribeCommit(baseline.environment)}\` × ${baseline.runs.length} runs |`);
    lines.push(`| Candidate (${EscapeMarkdownCell(candidate.label)}) | \`${DescribeCommit(env)}\` × ${candidate.runs.length} runs |`);
    lines.push(`| CPU | ${EscapeMarkdownCell(env.cpu)} (${env.logicalCores} logical cores. The measuring thread is pinned to 1 core) |`);
    lines.push(`| Build | ${EscapeMarkdownCell(env.compiler)} / ${EscapeMarkdownCell(env.config)} |`);
    lines.push(`| Scenes | Median of ${settings.repeats} runs of warmup ${settings.warmup} steps -> ${settings.steps} steps (fixed step ${(settings.fixedStep * 1000).toFixed(2)} ms) |`);
    lines.push(`| Operations | Median of ${settings.repeats} runs of ${settings.ops.toLocaleString('en-US')} operations |`);
    lines.push(`| Created | ${meta.date} |`, '');

    if (comparison.mismatches.length > 0) {
        lines.push('> [!WARNING]', '> The baseline and candidate were measured under different conditions. Treat this comparison as a reference only.', ...comparison.mismatches.map((text) => `> - ${EscapeMarkdownCell(text)}`), '');
    }

    lines.push('## Verdict criteria', '');
    lines.push(`- Change = (candidate - baseline) / baseline. Values are the median of the per-run medians, measured by running baseline and candidate alternately`);
    lines.push(`- Improved: -${NEUTRAL_BAND * 100}% or less / Unchanged: within ±${NEUTRAL_BAND * 100}% / Caution: +${NEUTRAL_BAND * 100}% to ${REGRESSION_THRESHOLD * 100}% / Regressed: +${REGRESSION_THRESHOLD * 100}% or more`);
    lines.push('- Spread = (max - min) of the per-run medians / representative value. Changes smaller than this are marked "within noise"');
    lines.push(`- Method details: [Docs/design/benchmark-report.md](${meta.designLink})`, '');
    return lines.join('\n');
}
