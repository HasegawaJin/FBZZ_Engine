/// @file    graphicsPassInputs.mjs
/// @brief   描画パスが入力の束 (RenderViewInputs) や旧ハンドル表へ戻る抜け道を、書き方の規則で塞ぐ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note パスは読む部品を Plan / Inputs に型で書く (RenderPassWith)。ctx 全体を受け取る書き方へ戻ると、「パスが何を読むか」が型に出ず、計画の省略も正しく働かない。
/// @note lint.mjs の規則 `pass-view-inputs-include` / `pass-view-inputs-cast` / `pass-handles-type` / `pass-direct-irenderpass` / `features-view-inputs-param` / `raw-pass-registration` / `graph-resource-literal` と、全ファイルを走査する CTest (GraphicsPassInputs) が同じ関数を使う。
/// @note 直接実行すると全ファイルを検査し、違反があれば一覧を出して終了コード 1 を返す。
/// @see Docs/design/graphics-library.md パスの書き方 (RenderPassWith)

import { existsSync, readFileSync, readdirSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const SOURCE_EXTENSIONS = new Set(['.hpp', '.cpp', '.inl', '.h']);
const SCAN_ROOTS = ['Projects/Graphics', 'Projects/Engine', 'Projects/Editor', 'Projects/Sdk'];

/** @brief パスの実装を置く場所。ここのファイルは RenderViewInputs.hpp を直接 include しない。 */
const PASS_IMPLEMENTATION_PATTERN = /^Projects\/(?:Graphics\/src\/Features|Engine\/src\/Rendering\/Passes)\//;

/**
 * @brief RenderViewInputs.hpp の直接 include を許すファイル (ビューを組む側・拡張のフック・入力を丸ごと受け取る旧形の関数)。理由を必ず書く。
 * @note 新しいパスをここへ足さないこと。足してよいのは、入力を作る・書き換える側と、入力全体が要る理由を書ける関数だけ。
 */
const VIEW_INPUTS_INCLUDE_ALLOWED = [
    { file: 'Projects/Engine/src/Rendering/Passes/Geometry/SceneGeometryPasses.hpp', reason: 'スキニング・反射プローブ撮影・面撮影・ライトプローブのベイクの入口 (ExecuteXxx(RenderViewInputs&)) を宣言する窓口。パスではなく、Extraction や RenderSystem がフレームの準備中に呼ぶ関数で、型と宣言を include で届ける。' },
];

/**
 * @brief IRenderPass を直接継承してよいクラス。移せない理由を書く。
 * @note 残っているのは、パスの基底 (RenderPassWith) と、読む部品を持たない橋・汎用パスだけ。描画パスはすべて RenderPassWith で書く (最後の AuxiliaryViewPass も 2026-12-12 に移した)。
 */
const DIRECT_IRENDERPASS_ALLOWED = [
    { name: 'RenderPassWith', reason: 'RenderPassWith<Self> 自身 (Graphics 版と Engine 版)。IRenderPass の契約を Plan / Inputs へ橋渡しする基底クラスで、新しいパスはこれを継承する。' },
    { name: 'IRenderPass', reason: 'Engine の scene::IRenderPass。Graphics の契約の入力を Scene の入力へ差し替える基底で、読む部品を持たない。Engine のパスは scene::RenderPassWith で書く。' },
    { name: 'LambdaPass', reason: 'ラムダを渡して作る登録用の汎用パス。読む部品を持たない。' },
];

/** @brief Graphics の機能の層 (Features)。ここの関数は入力全体 (RenderViewInputs) を受け取らず、読む部品だけを引数に取る。 */
const FEATURES_PATTERN = /^Projects\/Graphics\/(?:src|include\/Graphics)\/Features\//;

/**
 * @brief Features の中で、入力全体 (`RenderViewInputs&`) を受け取ってよい場所。理由を必ず書く。
 * @note 新しい場所をここへ足さないこと。部品を受ける関数は、部品の型 (ViewCore・入力の基底型・設定の節・持ち主) か束 (ViewVisibility・GeometryDrawParts・ShadowViewParts) を引数に取る。
 * @note 入力全体を持つ側 (Engine の入口・テスト) は、Frame/Passes の窓口 (ViewCore{ctx}・ReadPart<T>(ctx)・PartReader{ctx}) で部品を取り出して渡す。
 */
const FEATURES_VIEW_INPUTS_ALLOWED = [
    { prefix: 'Projects/Graphics/src/Features/Pipeline/View/', reason: 'ビューを組む側。入力 (計画値・判定ビュー・ビューの資源) を書き、パスを登録する。IRenderExtension のフックも組み立ての一部として入力全体を受ける。' },
    { prefix: 'Projects/Graphics/include/Graphics/Features/Pipeline/View/', reason: '組み立て側の宣言 (BuildViewPipeline・ViewPreparation・IRenderExtension のフック)。' },
    { prefix: 'Projects/Graphics/src/Features/Pipeline/RenderPipeline.cpp', reason: 'パスの登録と実行の段取り。部品 (PassSetupCollector・GraphResourceTable・GraphBarrierSubmitter) へ入力全体を渡し、資源の登録簿を埋める。' },
    { prefix: 'Projects/Graphics/src/Features/Pipeline/RenderPipelineOcclusion.cpp', reason: 'RenderPipeline の、実行計画から遮蔽の準備を導く部分。GPU 遮蔽の可否と遮蔽深度の出どころを入力 (計画値) へ書く組み立て側。' },
    { prefix: 'Projects/Graphics/include/Graphics/Features/Pipeline/RenderPipeline.hpp', reason: 'RenderPipeline の宣言。Execute と計画後のフックが入力全体を受ける。' },
    { prefix: 'Projects/Graphics/src/Features/RayTracing/RayTracingRenderExtension.cpp', reason: 'RayTracing の IRenderExtension のフック (組み立て側)。入力全体から効果の計画の部品 (RayViewParts) とシーン単位の持ち主 (RayTracingScene) を取り出し、計画値を書き、専用ビューの中間資源を申告する。部品を受ける関数はこのファイルの外に置く。' },
];

/**
 * @brief ラムダの登録 (AddRawPass・LambdaPass の生成) を書いてよい場所。理由を必ず書く。
 * @note 描画パスは RenderPassWith で書き、申告を本体の隣 (Setup) に置く。ラムダで登録すると申告が登録側に残り、本体と離れる。
 * @note テスト (Projects/Tests/) は観測用のパスを手早く足すために使ってよいので、規則の対象外。
 */
const RAW_PASS_ALLOWED = [
    { prefix: 'Projects/Graphics/include/Graphics/Features/Pipeline/RenderPipeline.hpp', reason: 'AddRawPass の定義そのもの (LambdaPass を作る。テストの観測用のパスだけが使う)。LambdaPass の型は Frame/Passes/LambdaPass.hpp。' },
];

const INCLUDE_PATTERN = /^[ \t]*#[ \t]*include[ \t]+[<"]([^>"]*RenderViewInputs\.hpp)[>"]/;
const VIEW_INPUTS_REFERENCE_PATTERN = /\bRenderViewInputs\s*&(?!&)/;
const VIEW_INPUTS_CAST_PATTERN = /static_cast\s*<\s*(?:const\s+)?(?:\w+::)*RenderViewInputs\s*&?\s*>/;
const PASS_HANDLES_TYPE_PATTERN = /\b(?:struct|class)\s+(?:FBZZ_\w+\s+)?\w*PassHandles\b/;
const RAW_PASS_PATTERN = /(?:\.|->)\s*AddRawPass\s*\(|make_unique\s*<\s*(?:\w+::)*LambdaPass\b/;
const DIRECT_IRENDERPASS_PATTERN = /\b(?:class|struct)\s+(?:FBZZ_\w+\s+)?(\w+)\s+(?:final\s+)?:\s*(?:public\s+)?(?:\w+::)*IRenderPass\b(?!\w)/;
/** @brief 描画グラフの資源の ID (GraphResourceId とその別名・番号付きの並び) を文字列リテラルから作る書き方。 */
const GRAPH_ID_LITERAL_PATTERN = /\b(?:Graph(?:Target|Texture|Buffer|StructuredBuffer|Accel)Id|GraphResource(?:Id|Series)\s*<[^<>]*>)\s*[({]\s*"/;
const CONSTEXPR_PATTERN = /\bconstexpr\b/;

/** @return リポジトリ相対パスが、コードの規則の対象 (.hpp / .cpp など) か。 */
function IsSource(repoPath) {
    return SOURCE_EXTENSIONS.has(path.extname(repoPath).toLowerCase());
}

/** @return 行の `//` コメント以降を落とした文字列 (コメント中の説明を違反と取り違えないため)。 */
function StripLineComment(text) {
    const index = text.indexOf('//');
    return index >= 0 ? text.slice(0, index) : text;
}

/** @return 条件に合う行の {line, text} の一覧。 */
function MatchLines(source, matches) {
    const violations = [];
    source.split(/\r?\n/).forEach((text, index) => {
        const found = matches(text);
        if (found) violations.push({ line: index + 1, text: text.trim(), name: found === true ? '' : found });
    });
    return violations;
}

/**
 * @brief パスの実装が RenderViewInputs.hpp を直接 include している行を返す。
 * @param[in] repoPath ファイルのリポジトリ相対パス (区切りは /)。
 * @param[in] source ファイルの中身。
 * @return {{line:number, text:string}[]} 違反した include。対象外のファイルや許可表のファイルは空。
 */
export function FindViewInputsIncludes(repoPath, source) {
    if (!IsSource(repoPath) || !PASS_IMPLEMENTATION_PATTERN.test(repoPath)) return [];
    if (VIEW_INPUTS_INCLUDE_ALLOWED.some(({ file }) => repoPath === file)) return [];
    return MatchLines(source, (text) => INCLUDE_PATTERN.test(text));
}

/** @return RenderViewInputs への static_cast の行。基底型 (RenderViewLayout など) への static_cast は、入力を部品へ分ける取り出し口 (PassPartSource.hpp) が行うので対象外。 */
export function FindViewInputsCasts(repoPath, source) {
    if (!IsSource(repoPath)) return [];
    return MatchLines(source, (text) => VIEW_INPUTS_CAST_PATTERN.test(StripLineComment(text)));
}

/**
 * @brief Features の関数・型が入力全体 (`RenderViewInputs&`) を受け取っている行を返す。
 * @param[in] repoPath ファイルのリポジトリ相対パス (区切りは /)。
 * @param[in] source ファイルの中身。
 * @return {{line:number, text:string}[]} 違反した行。複数行にまたがる宣言も、`RenderViewInputs&` が書かれた行で見つかる。Features の外と許可表の場所は空。
 * @note 引数だけでなくメンバーやローカルの参照も対象にする。どれも「何を読むか」が型に出ない依存になるため。
 */
export function FindFeaturesViewInputsReferences(repoPath, source) {
    if (!IsSource(repoPath) || !FEATURES_PATTERN.test(repoPath)) return [];
    if (FEATURES_VIEW_INPUTS_ALLOWED.some(({ prefix }) => repoPath.startsWith(prefix))) return [];
    return MatchLines(source, (text) => VIEW_INPUTS_REFERENCE_PATTERN.test(StripLineComment(text)));
}

/** @return `...PassHandles` という名前の型 (旧ハンドル表) を宣言している行。 */
export function FindPassHandlesTypes(repoPath, source) {
    if (!IsSource(repoPath)) return [];
    return MatchLines(source, (text) => PASS_HANDLES_TYPE_PATTERN.test(StripLineComment(text)));
}

/** @return IRenderPass を直接継承するクラスの宣言 (許可表のクラスを除く)。新しいパスは RenderPassWith で書く。 */
export function FindDirectRenderPasses(repoPath, source) {
    if (!IsSource(repoPath) || !repoPath.startsWith('Projects/') || repoPath.startsWith('Projects/Tests/')) return [];
    return MatchLines(source, (text) => {
        const match = DIRECT_IRENDERPASS_PATTERN.exec(StripLineComment(text));
        if (!match || DIRECT_IRENDERPASS_ALLOWED.some(({ name }) => name === match[1])) return false;
        return match[1];
    });
}

/**
 * @brief パスをラムダで登録している行 (AddRawPass の呼び出し・LambdaPass の生成) を返す。
 * @param[in] repoPath ファイルのリポジトリ相対パス (区切りは /)。
 * @param[in] source ファイルの中身。
 * @return {{line:number, text:string}[]} 違反した行。テスト・Projects の外・許可表の場所・コメントだけの行は空。
 */
export function FindRawPassRegistrations(repoPath, source) {
    if (!IsSource(repoPath) || !repoPath.startsWith('Projects/') || repoPath.startsWith('Projects/Tests/')) return [];
    if (RAW_PASS_ALLOWED.some(({ prefix }) => repoPath.startsWith(prefix))) return [];
    return MatchLines(source, (text) => RAW_PASS_PATTERN.test(StripLineComment(text)));
}

/**
 * @brief 描画グラフの資源の ID を、名前付きの定数 (constexpr) の宣言の外で文字列リテラルから作っている行を返す。
 * @param[in] repoPath ファイルのリポジトリ相対パス (区切りは /)。
 * @param[in] source ファイルの中身。
 * @return {{line:number, text:string}[]} 違反した行。テスト・Projects の外・コメントだけの行は空。
 * @note 資源の名前は ResourceNames.hpp などに constexpr の定数として 1 か所に置き、申告の口 (Read・Write・Declare*) と取り出し口 (Target など) には定数を渡す。呼び出しの場で名前を書くと、綴りの誤りが計画まで気付かれない。
 * @note 複数行にまたがる constexpr の宣言 (GraphHistoryId の組など) は、`;` で終わる行までを同じ宣言として扱う。
 */
export function FindGraphResourceLiterals(repoPath, source) {
    if (!IsSource(repoPath) || !repoPath.startsWith('Projects/') || repoPath.startsWith('Projects/Tests/')) return [];
    const violations = [];
    let insideConstant = false;
    source.split(/\r?\n/).forEach((raw, index) => {
        const text = StripLineComment(raw);
        const isConstant = insideConstant || CONSTEXPR_PATTERN.test(text);
        if (GRAPH_ID_LITERAL_PATTERN.test(text) && !isConstant) {
            violations.push({ line: index + 1, text: raw.trim(), name: '' });
        }
        insideConstant = isConstant && !text.trimEnd().endsWith(';');
    });
    return violations;
}

/** @return 指摘 1 件 (severity / rule / line / message / key)。key は行番号を含めない (行がずれても同じ指摘と見なすため)。 */
function Finding(severity, rule, violation, message) {
    return { severity, rule, line: violation.line, message, key: `${rule}|${violation.text.replace(/\s+/g, ' ')}` };
}

/** @return lint.mjs の指摘の一覧。 */
export function LintGraphicsPassInputs(repoPath, source) {
    const findings = [];
    for (const v of FindViewInputsIncludes(repoPath, source)) {
        findings.push(Finding('error', 'pass-view-inputs-include', v,
            'A pass implementation must not include RenderViewInputs.hpp. Write the parts it reads in Plan / Inputs (RenderPassWith) and include those parts instead (Docs/design/graphics-library.md). Files that really need the whole input are listed in graphicsPassInputs.mjs with a reason'));
    }
    for (const v of FindViewInputsCasts(repoPath, source)) {
        findings.push(Finding('error', 'pass-view-inputs-cast', v,
            'Do not static_cast to RenderViewInputs. Read the base part you need (RenderViewLayout, RenderWaterState, ...) through Plan / Inputs or ReadPart<T>(ctx)'));
    }
    for (const v of FindPassHandlesTypes(repoPath, source)) {
        findings.push(Finding('error', 'pass-handles-type', v,
            'Do not add a *PassHandles type. Put a GPU resource in its owner (IGpuResourceOwner) or RenderViewResources, and a per-view value in the feature state (Render*State)'));
    }
    for (const v of FindFeaturesViewInputsReferences(repoPath, source)) {
        findings.push(Finding('error', 'features-view-inputs-param', v,
            'A Features function must not take the whole RenderViewInputs. Take the parts it reads (ViewCore, a base part such as RenderWaterState, a settings section, an owner) or a bundle (ViewVisibility, GeometryDrawParts). Callers with the whole input pass ViewCore{ctx}, ReadPart<T>(ctx) or PartReader{ctx}. Only the assembly (Pipeline/View, RenderPipeline) and the RayTracing extension hooks are listed in graphicsPassInputs.mjs'));
    }
    for (const v of FindDirectRenderPasses(repoPath, source)) {
        findings.push(Finding('error', 'pass-direct-irenderpass', v,
            `${v.name} inherits IRenderPass directly. Write new passes with RenderPassWith<Self> (Plan / Inputs). If it truly cannot move, add it to DIRECT_IRENDERPASS_ALLOWED in graphicsPassInputs.mjs with the reason`));
    }
    for (const v of FindRawPassRegistrations(repoPath, source)) {
        findings.push(Finding('error', 'raw-pass-registration', v,
            'Do not register a pass as a lambda (AddRawPass / LambdaPass). Write it as RenderPassWith<Self> so the declaration (Setup) sits next to the body; pass names and resource names that change per view can be constructor arguments (see SelectionOutlinePass). Tests may use AddRawPass'));
    }
    for (const v of FindGraphResourceLiterals(repoPath, source)) {
        findings.push(Finding('error', 'graph-resource-literal', v,
            'Do not build a render graph resource ID from a string literal at the call site. Declare it once as a named constexpr constant (resname:: in ResourceNames.hpp / RayResourceNames.hpp, or a file-local constexpr; GraphResourceSeries for numbered names) and pass the constant to Read / Write / Declare* / Target (Docs/design/render-graph.md)'));
    }
    return findings;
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
export function CheckPassInputsTree(root = REPO_ROOT) {
    const problems = [];
    for (const scanRoot of SCAN_ROOTS) {
        const directory = path.join(root, scanRoot);
        if (!existsSync(directory)) continue;
        for (const absolute of WalkSources(directory)) {
            const repoPath = path.relative(root, absolute).split(path.sep).join('/');
            if (/(^|\/)(ThirdParty|node_modules|build)\//.test(repoPath)) continue;
            for (const finding of LintGraphicsPassInputs(repoPath, readFileSync(absolute, 'utf8'))) {
                problems.push(`${repoPath}:${finding.line}: ${finding.rule} ${finding.key.split('|')[1]}`);
            }
        }
    }
    return problems;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
    const problems = CheckPassInputsTree();
    if (problems.length > 0) {
        console.error(`${problems.length} violation(s) of the pass input rules (RenderPassWith)`);
        for (const problem of problems) console.error(problem);
        process.exit(1);
    }
    console.log('Pass input rules: no violations');
}
