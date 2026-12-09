/// @file    html.ts
/// @brief   単一 HTML ファイルの比較レポート描画。
/// @author  Hasegawa Jin
/// @date    2026-09-18

import {
    DescribeCommit, FormatChange, FormatValue, NEUTRAL_BAND, PhaseText, REGRESSION_THRESHOLD, VERDICT_TEXT,
    type Comparison, type Row,
} from './compare.ts';
import type { ReportMeta } from './markdown.ts';
import type { ResultKind } from './schema.ts';
import { CHART_STYLE, RenderChart } from './svg.ts';
import { EscapeXml } from './text.ts';

const KIND_TITLE: Record<ResultKind, string> = {
    scene: 'Physics scenes',
    micro: 'Math operations',
    water: 'Water TargetPoint workset',
};

const KIND_NOTE: Record<ResultKind, string> = {
    scene: 'Time per step when each TestBench scene is advanced with a fixed step',
    micro: 'Time per operation when repeatedly processing an input of 1024 elements',
    water: 'CPU workset that times Transform sync, reference resolution, and water surface / Zone snapshots individually without the GPU or UI',
};

const PAGE_STYLE = `
:root {
  color-scheme: light dark;
  --bg: #f6f8fa; --surface: #ffffff; --ink: #1f2328; --muted: #59636e; --line: #d1d9e0; --soft: #eef1f4;
  --improved: #1a7f37; --neutral: #6e7781; --caution: #9a6700; --regressed: #cf222e;
  --improved-bg: #dafbe1; --neutral-bg: #eff2f5; --caution-bg: #fff8c5; --regressed-bg: #ffebe9;
}
@media (prefers-color-scheme: dark) {
  :root {
    --bg: #0d1117; --surface: #151b23; --ink: #e6edf3; --muted: #9198a1; --line: #3d444d; --soft: #212830;
    --improved: #3fb950; --neutral: #9198a1; --caution: #d29922; --regressed: #f85149;
    --improved-bg: #12261e; --neutral-bg: #212830; --caution-bg: #272115; --regressed-bg: #2d1619;
  }
}
* { box-sizing: border-box; }
body { margin: 0; background: var(--bg); color: var(--ink);
  font: 15px/1.65 system-ui, -apple-system, "Segoe UI", "Yu Gothic UI", "Hiragino Sans", "Noto Sans JP", sans-serif; }
main { max-width: 980px; margin: 0 auto; padding: 40px 16px 64px; }
header .eyebrow { color: var(--muted); font-size: 13px; letter-spacing: .04em; margin: 0 0 6px; }
h1 { font-size: clamp(22px, 4vw, 30px); line-height: 1.3; margin: 0 0 8px; }
h2 { font-size: 18px; margin: 40px 0 4px; }
.lede { color: var(--muted); margin: 0; }
.note { color: var(--muted); font-size: 13px; margin: 0 0 12px; }
code { font: 13px ui-monospace, "Cascadia Code", Consolas, monospace; background: var(--soft); padding: 1px 6px; border-radius: 4px; overflow-wrap: anywhere; }
.tiles { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(200px, 100%), 1fr)); gap: 12px; margin: 28px 0 0; }
.tile { background: var(--surface); border: 1px solid var(--line); border-radius: 10px; padding: 16px 18px; }
.tile .label { color: var(--muted); font-size: 13px; margin: 0; }
.tile .big { font-size: 32px; font-weight: 650; line-height: 1.2; margin: 4px 0 2px; font-variant-numeric: tabular-nums; }
.tile .sub { color: var(--muted); font-size: 12.5px; margin: 0; }
.big.improved { color: var(--improved); } .big.regressed { color: var(--regressed); } .big.caution { color: var(--caution); }
.counts { display: flex; flex-wrap: wrap; gap: 6px; margin-top: 8px; }
.panel { background: var(--surface); border: 1px solid var(--line); border-radius: 10px; padding: 16px; margin-top: 12px; }
.chart { overflow-x: auto; }
.chart svg { display: block; max-width: 100%; height: auto; margin: 0 auto; }
.chart .compact { display: none; }
.table-wrap { overflow-x: auto; }
table { width: 100%; border-collapse: collapse; font-variant-numeric: tabular-nums; }
th, td { padding: 8px 10px; border-bottom: 1px solid var(--line); text-align: left; white-space: nowrap; }
th { color: var(--muted); font-weight: 600; font-size: 12.5px; }
td.num, th.num { text-align: right; }
td.name { white-space: normal; min-width: 180px; }
tr:last-child td { border-bottom: 0; }
.pill { display: inline-block; padding: 1px 9px; border-radius: 999px; font-size: 12.5px; font-weight: 600; }
.pill.improved { color: var(--improved); background: var(--improved-bg); }
.pill.neutral { color: var(--neutral); background: var(--neutral-bg); }
.pill.caution { color: var(--caution); background: var(--caution-bg); }
.pill.regressed { color: var(--regressed); background: var(--regressed-bg); }
.change { font-weight: 650; }
.change.improved { color: var(--improved); } .change.regressed { color: var(--regressed); } .change.caution { color: var(--caution); }
.noise { color: var(--muted); font-size: 12px; margin-left: 4px; }
dl { display: grid; grid-template-columns: max-content 1fr; gap: 6px 20px; margin: 0; }
dt { color: var(--muted); } dd { margin: 0; min-width: 0; overflow-wrap: anywhere; }
.warning { border-left: 4px solid var(--caution); background: var(--caution-bg); padding: 12px 16px; border-radius: 6px; margin-top: 16px; }
ul.method { margin: 0; padding-left: 20px; } ul.method li { margin: 4px 0; }
footer { color: var(--muted); font-size: 12.5px; margin-top: 48px; }
@media (max-width: 560px) {
  dl { grid-template-columns: 1fr; gap: 2px; } dd { margin-bottom: 8px; }
  .chart .wide { display: none; }
  .chart .compact { display: block; }
}
`;

function SummaryTiles(comparison: Comparison): string {
    const tiles: string[] = [];
    for (const kind of ['scene', 'micro', 'water'] as const) {
        const summary = comparison.summary[kind];
        if (!summary) continue;
        const tone = summary.change <= -NEUTRAL_BAND ? 'improved' : summary.change >= REGRESSION_THRESHOLD ? 'regressed'
            : summary.change >= NEUTRAL_BAND ? 'caution' : '';
        tiles.push(`<div class="tile"><p class="label">${KIND_TITLE[kind]}</p><p class="big ${tone}">${FormatChange(summary.change)}</p>` +
            `<p class="sub">Geometric mean of ${summary.count} items</p></div>`);
    }
    const counts = comparison.counts;
    tiles.push(`<div class="tile"><p class="label">Verdict</p><div class="counts">` +
        (['improved', 'neutral', 'caution', 'regressed'] as const)
            .map((verdict) => `<span class="pill ${verdict}">${VERDICT_TEXT[verdict]} ${counts[verdict]}</span>`).join('') +
        `</div><p class="sub" style="margin-top:10px">${comparison.rows.length} items in total</p></div>`);
    return `<section class="tiles" aria-label="Summary">${tiles.join('')}</section>`;
}

function RowHtml(row: Row): string {
    const phase = PhaseText(row.kind, row.phase);
    const runs = (side: Row['baseline']) => side.runs.map((value) => FormatValue(value)).join(' / ');
    const spread = Math.max(row.baseline.spread, row.candidate.spread);
    const noise = row.withinNoise && row.verdict !== 'neutral' ? '<span class="noise">within noise</span>' : '';
    return `<tr>
  <td class="name">${EscapeXml(row.name)}</td>
  <td>${EscapeXml(phase)}</td>
  <td class="num" title="Each run: ${EscapeXml(runs(row.baseline))}">${FormatValue(row.baseline.value)} <span class="noise">${EscapeXml(row.unit)}</span></td>
  <td class="num" title="Each run: ${EscapeXml(runs(row.candidate))}">${FormatValue(row.candidate.value)} <span class="noise">${EscapeXml(row.unit)}</span></td>
  <td class="num"><span class="change ${row.verdict}">${FormatChange(row.change)}</span></td>
  <td><span class="pill ${row.verdict}">${VERDICT_TEXT[row.verdict]}</span>${noise}</td>
  <td class="num">${(spread * 100).toFixed(1)}%</td>
</tr>`;
}

function KindSection(comparison: Comparison, kind: ResultKind): string {
    const rows = comparison.rows.filter((row) => row.kind === kind);
    if (rows.length === 0) return '';
    return `<section>
<h2>${KIND_TITLE[kind]}</h2>
<p class="note">${KIND_NOTE[kind]}. Hover over a number to see the value of each run.</p>
<div class="panel table-wrap"><table>
<thead><tr><th>Item</th><th>Measurement</th><th class="num">Baseline</th><th class="num">Candidate</th><th class="num">Change</th><th>Verdict</th><th class="num">Spread</th></tr></thead>
<tbody>
${rows.map(RowHtml).join('\n')}
</tbody></table></div>
</section>`;
}

export function RenderHtml(comparison: Comparison, meta: ReportMeta): string {
    const { baseline, candidate } = comparison;
    const env = candidate.environment;
    const settings = candidate.settings;
    const warning = comparison.mismatches.length === 0 ? '' :
        `<div class="warning"><strong>The baseline and candidate were measured under different conditions. Treat this comparison as a reference only.</strong><ul class="method">` +
        comparison.mismatches.map((text) => `<li>${EscapeXml(text)}</li>`).join('') + '</ul></div>';

    return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${EscapeXml(meta.title)}</title>
<style>${PAGE_STYLE}${CHART_STYLE}</style>
</head>
<body>
<main>
<header>
<p class="eyebrow">FBZZ Engine · Benchmark · ${EscapeXml(meta.date)}</p>
<h1>${EscapeXml(meta.title)}</h1>
<p class="lede">Compared baseline <code>${EscapeXml(DescribeCommit(baseline.environment))}</code> and candidate <code>${EscapeXml(DescribeCommit(env))}</code> by running them alternately ${baseline.runs.length} times each on the same machine.</p>
</header>
${SummaryTiles(comparison)}
${warning}
<section>
<h2>Change</h2>
<p class="note">Centered on 0%; faster items extend to the left and slower items to the right. The color shows the verdict.</p>
<div class="panel chart"><div class="wide">${RenderChart(comparison, { embedStyle: false, idPrefix: 'chart-wide' })}</div><div class="compact">${RenderChart(comparison, { embedStyle: false, compact: true, idPrefix: 'chart-compact' })}</div></div>
</section>
${KindSection(comparison, 'scene')}
${KindSection(comparison, 'micro')}
${KindSection(comparison, 'water')}
<section>
<h2>Measurement conditions</h2>
<div class="panel"><dl>
<dt>Baseline (${EscapeXml(baseline.label)})</dt><dd><code>${EscapeXml(baseline.environment.commit)}</code>${baseline.environment.dirty ? ' + uncommitted changes' : ''} × ${baseline.runs.length} runs</dd>
<dt>Candidate (${EscapeXml(candidate.label)})</dt><dd><code>${EscapeXml(env.commit)}</code>${env.dirty ? ' + uncommitted changes' : ''} × ${candidate.runs.length} runs</dd>
<dt>CPU</dt><dd>${EscapeXml(env.cpu)} (${env.logicalCores} logical cores. The measuring thread is pinned to 1 core with raised priority)</dd>
<dt>Build</dt><dd>${EscapeXml(env.compiler)} / ${EscapeXml(env.config)}</dd>
<dt>Scenes</dt><dd>Median of ${settings.repeats} runs of warmup ${settings.warmup} steps -> ${settings.steps} steps (fixed step ${(settings.fixedStep * 1000).toFixed(2)} ms)</dd>
<dt>Operations</dt><dd>Median of ${settings.repeats} runs of ${settings.ops.toLocaleString('en-US')} operations</dd>
</dl></div>
</section>
<section>
<h2>Verdict criteria</h2>
<div class="panel"><ul class="method">
<li>Change = (candidate - baseline) / baseline. Values are the median of the per-run medians.</li>
<li>Improved: -${NEUTRAL_BAND * 100}% or less / Unchanged: within ±${NEUTRAL_BAND * 100}% / Caution: +${NEUTRAL_BAND * 100}% to ${REGRESSION_THRESHOLD * 100}% / Regressed: +${REGRESSION_THRESHOLD * 100}% or more.</li>
<li>Spread = (max - min) of the per-run medians / representative value. Changes smaller than this are marked "within noise".</li>
<li>Baseline and candidate run alternately to cancel bias from changes in machine state.</li>
</ul></div>
</section>
<footer>Generated by Projects/DevTools/BenchReport. The raw data is in raw/ in the same folder.</footer>
</main>
</body>
</html>
`;
}
