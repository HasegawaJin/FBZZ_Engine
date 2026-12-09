/// @file    graphicsLayers.mjs
/// @brief   Projects/Graphics の層 (Features → Frame → RHI) の向きを include で検査する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 上の層から下の層への include だけを許す。RHI は Frame・Features を、Frame は Features を読まない。
/// @note lint.mjs の規則 `graphics-layer` と、全ファイルを走査する CTest (GraphicsLayerDependencies) が同じ関数を使う。
/// @note 直接実行すると Graphics の全ファイルを検査し、違反があれば一覧を出して終了コード 1 を返す。
/// @see Docs/design/graphics-library.md ディレクトリの層

import { existsSync, readFileSync, readdirSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const GRAPHICS_ROOTS = ['Projects/Graphics/include/Graphics', 'Projects/Graphics/src'];
const SOURCE_EXTENSIONS = new Set(['.hpp', '.cpp', '.inl', '.h']);

/** @brief 層の高さ。大きい層ほど上で、同じか低い層だけを include できる。 */
export const LAYER_RANK = { RHI: 0, Frame: 1, Features: 2 };

const INCLUDE_PATTERN = /^[ \t]*#[ \t]*include[ \t]+([<"])([^>"]+)[>"]/;

/** @return リポジトリ相対パスが属する層 (RHI / Frame / Features)。層の外 (Api.hpp など) は null。 */
export function GraphicsLayerOf(repoPath) {
    const match = /^Projects\/Graphics\/(?:include\/Graphics|src)\/(Features|Frame|RHI)\//.exec(repoPath);
    return match ? match[1] : null;
}

/** @return include の指す先の層。Graphics の外 (標準・Core・Math など) や解決できないものは null。 */
function TargetLayer(repoPath, kind, target) {
    const publicMatch = /^Graphics\/(Features|Frame|RHI)\//.exec(target);
    if (publicMatch) return publicMatch[1];
    if (kind !== '"') return null;
    const resolved = path.posix.normalize(path.posix.join(path.posix.dirname(repoPath), target));
    return GraphicsLayerOf(resolved);
}

/**
 * @brief 1 ファイルの層の向きの違反を返す。
 * @param[in] repoPath ファイルのリポジトリ相対パス (区切りは /)。
 * @param[in] source ファイルの中身。
 * @return {{line:number, text:string, from:string, to:string}[]} 違反した include。Graphics の層の外のファイルは空。
 */
export function FindGraphicsLayerViolations(repoPath, source) {
    const from = GraphicsLayerOf(repoPath);
    if (!from) return [];
    const violations = [];
    source.split(/\r?\n/).forEach((text, index) => {
        const match = INCLUDE_PATTERN.exec(text);
        if (!match) return;
        const to = TargetLayer(repoPath, match[1], match[2]);
        if (to && LAYER_RANK[to] > LAYER_RANK[from]) {
            violations.push({ line: index + 1, text: text.trim(), from, to });
        }
    });
    return violations;
}

/** @return lint.mjs の指摘の形 (severity / rule / line / message / key)。 */
export function LintGraphicsLayers(repoPath, source) {
    return FindGraphicsLayerViolations(repoPath, source).map(({ line, text, from, to }) => ({
        severity: 'error',
        rule: 'graphics-layer',
        line,
        message: `${from} cannot include ${to} (layers are one-way: Features -> Frame -> RHI). Move a shared type to the lowest layer that uses it (Docs/design/graphics-library.md)`,
        key: `graphics-layer|${text.replace(/\s+/g, ' ')}`,
    }));
}

function* WalkSources(directory) {
    for (const entry of readdirSync(directory, { withFileTypes: true })) {
        const absolute = path.join(directory, entry.name);
        if (entry.isDirectory()) yield* WalkSources(absolute);
        else if (SOURCE_EXTENSIONS.has(path.extname(entry.name).toLowerCase())) yield absolute;
    }
}

/**
 * @brief Graphics の全ファイルを検査する。
 * @param[in] root リポジトリのルート。
 * @return {string[]} 違反の一覧 (1 件 1 行)。層のディレクトリの外に置かれたファイルも含む。
 */
export function CheckGraphicsTree(root = REPO_ROOT) {
    const problems = [];
    for (const graphicsRoot of GRAPHICS_ROOTS) {
        const directory = path.join(root, graphicsRoot);
        if (!existsSync(directory)) continue;
        for (const absolute of WalkSources(directory)) {
            const repoPath = path.relative(root, absolute).split(path.sep).join('/');
            if (!GraphicsLayerOf(repoPath) && repoPath !== 'Projects/Graphics/include/Graphics/Api.hpp') {
                problems.push(`${repoPath}: does not belong to any of Features / Frame / RHI`);
                continue;
            }
            for (const { line, text, from, to } of FindGraphicsLayerViolations(repoPath, readFileSync(absolute, 'utf8'))) {
                problems.push(`${repoPath}:${line}: ${from} -> ${to} ${text}`);
            }
        }
    }
    return problems;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
    const problems = CheckGraphicsTree();
    if (problems.length > 0) {
        console.error(`${problems.length} violation(s) of the Graphics layer direction (Features -> Frame -> RHI)`);
        for (const problem of problems) console.error(problem);
        process.exit(1);
    }
    console.log('Graphics layer direction: no violations');
}
