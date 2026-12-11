/// @file    cullingViewAssembly.mjs
/// @brief   検証用の別カメラ (occlusionCamera) を読む場所を、判定ビューの組み立てだけに限る規則。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note 規則: 見えるか (視錐台・遮蔽) は判定ビュー (RenderCullingView)、見え方 (LOD・距離・極小物・描画の行列) は描くカメラ。別カメラの扱いは組み立ての 1 か所で判定ビューの値に変え、パスや補助関数は「別カメラなら」と分岐しない。
/// @note lint.mjs の規則 `occlusion-camera-outside-assembly` と、全ファイルを走査する CTest (CullingViewAssembly) が同じ関数を使う。
/// @note 直接実行すると全ファイルを検査し、違反があれば一覧を出して終了コード 1 を返す。
/// @see Docs/design/view-culling.md §9

import { existsSync, readFileSync, readdirSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const SOURCE_EXTENSIONS = new Set(['.hpp', '.cpp', '.inl', '.h']);
const SCAN_ROOTS = ['Projects/Graphics', 'Projects/Engine', 'Projects/Editor', 'Projects/Sdk'];

/**
 * @brief occlusionCamera を参照してよいファイル (判定ビューの組み立て)。理由を必ず書く。
 * @note ここへ足してよいのは、判定ビューを組み立てるファイルだけ。パスや補助関数は判定ビューの値 (行列・錐台・フラグ) を読む。
 */
const OCCLUSION_CAMERA_ALLOWED = [
    { file: 'Projects/Graphics/include/Graphics/Frame/Culling/RenderCullingView.hpp', reason: '判定ビューを組み立てる MakeRenderCullingView の宣言。別カメラを引数で受け取る唯一の窓口。' },
    { file: 'Projects/Graphics/src/Frame/Culling/RenderCullingView.cpp', reason: '判定ビューの組み立ての実装。別カメラかどうかで判定のカメラ・ジッター・地形の扱いを決める唯一の場所。' },
];

/** @brief 別カメラの名前 (メンバー・引数・関数)。大文字で始まる関数名 (旧 OcclusionCamera()) も含める。 */
const OCCLUSION_CAMERA_PATTERN = /\b[oO]cclusionCamera\b/;

/** @return 行の `//` コメント以降を落とした文字列 (コメント中の説明を違反と取り違えないため)。 */
function StripLineComment(text) {
    const index = text.indexOf('//');
    return index >= 0 ? text.slice(0, index) : text;
}

/**
 * @brief 組み立て以外のファイルで occlusionCamera を参照している行を返す。
 * @param[in] repoPath ファイルのリポジトリ相対パス (区切りは /)。
 * @param[in] source ファイルの中身。
 * @return {{line:number, text:string}[]} 違反した行。対象外のファイル・許可表のファイル・コメントだけの行は含めない。
 */
export function FindOcclusionCameraReferences(repoPath, source) {
    if (!SOURCE_EXTENSIONS.has(path.extname(repoPath).toLowerCase())) return [];
    if (!SCAN_ROOTS.some((root) => repoPath.startsWith(`${root}/`))) return [];
    if (OCCLUSION_CAMERA_ALLOWED.some(({ file }) => repoPath === file)) return [];
    const violations = [];
    source.split(/\r?\n/).forEach((text, index) => {
        if (OCCLUSION_CAMERA_PATTERN.test(StripLineComment(text))) violations.push({ line: index + 1, text: text.trim() });
    });
    return violations;
}

/** @return lint.mjs の指摘の一覧。key は行番号を含めない (行がずれても同じ指摘と見なすため)。 */
export function LintCullingViewAssembly(repoPath, source) {
    return FindOcclusionCameraReferences(repoPath, source).map((violation) => ({
        severity: 'error',
        rule: 'occlusion-camera-outside-assembly',
        line: violation.line,
        message: 'Only the culling view assembly (MakeRenderCullingView) may read the verification camera (occlusionCamera). Read RenderCullingView (culling.cullingView: viewProjection / frustum / terrainOccluders ...) instead of branching on a separate camera (Docs/design/view-culling.md §9). The allowed files are listed in cullingViewAssembly.mjs with a reason',
        key: `occlusion-camera-outside-assembly|${violation.text.replace(/\s+/g, ' ')}`,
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
 * @brief 全ファイルを検査する。
 * @param[in] root リポジトリのルート。
 * @return {string[]} 違反の一覧 (1 件 1 行)。
 */
export function CheckCullingViewAssemblyTree(root = REPO_ROOT) {
    const problems = [];
    for (const scanRoot of SCAN_ROOTS) {
        const directory = path.join(root, scanRoot);
        if (!existsSync(directory)) continue;
        for (const absolute of WalkSources(directory)) {
            const repoPath = path.relative(root, absolute).split(path.sep).join('/');
            if (/(^|\/)(ThirdParty|node_modules|build)\//.test(repoPath)) continue;
            for (const violation of FindOcclusionCameraReferences(repoPath, readFileSync(absolute, 'utf8'))) {
                problems.push(`${repoPath}:${violation.line}: occlusion-camera-outside-assembly ${violation.text}`);
            }
        }
    }
    return problems;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
    const problems = CheckCullingViewAssemblyTree();
    if (problems.length > 0) {
        console.error(`${problems.length} reference(s) to the verification camera outside the culling view assembly`);
        for (const problem of problems) console.error(problem);
        process.exit(1);
    }
    console.log('Culling view assembly rule: no violations');
}
