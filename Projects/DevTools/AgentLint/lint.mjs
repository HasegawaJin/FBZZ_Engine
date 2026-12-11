/// @file    lint.mjs
/// @brief   規約違反の増分とツール登録を手動・フック・CI で検査する。
/// @author  Hasegawa Jin
/// @date    2026-09-18
/// @note 引数は対象ファイル、--all、--changed、--base、--hook、--codex-hook。既定では基準版から増えた指摘だけを返す。
/// @see Docs/design/ai-verification-loop.md

import { execFileSync } from 'node:child_process';
import { existsSync, readFileSync, readdirSync, statSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { LintGraphicsLayers } from './graphicsLayers.mjs';
import { LintGraphicsPassInputs } from './graphicsPassInputs.mjs';
import { LintCullingViewAssembly } from './cullingViewAssembly.mjs';

const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', '..');

const CPP_EXTENSIONS = new Set(['.hpp', '.cpp', '.inl', '.h']);
const SHADER_EXTENSIONS = new Set(['.hlsl', '.hlsli']);

/** @brief シェーダーの複製がある根。同じ相対パスのファイルは中身が一致していなければならない。 */
function ShaderRoots() {
    const roots = ['Assets/Shaders'];
    const templates = path.join(REPO_ROOT, 'Projects/GameHub/Templates');
    if (existsSync(templates)) {
        for (const name of readdirSync(templates)) {
            const candidate = `Projects/GameHub/Templates/${name}/Assets/Shaders`;
            if (existsSync(path.join(REPO_ROOT, candidate))) roots.push(candidate);
        }
    }
    return roots;
}

function ToRepoPath(file) {
    const absolute = path.isAbsolute(file) ? file : path.join(REPO_ROOT, file);
    return path.relative(REPO_ROOT, absolute).split(path.sep).join('/');
}

function IsLintTarget(repoPath) {
    if (/(^|\/)(ThirdParty|node_modules|build|dist|out|Binaries|Library|SDK)\//.test(repoPath)) return false;
    const extension = path.extname(repoPath).toLowerCase();
    if (CPP_EXTENSIONS.has(extension)) return repoPath.startsWith('Projects/');
    if (SHADER_EXTENSIONS.has(extension)) return true;
    if (path.basename(repoPath) === 'CMakeLists.txt' || extension === '.cmake') return true;
    if (extension === '.ps1') return true;
    return false;
}

/** @brief `0x8000'0000u` の桁区切りか。文字リテラルの開始と取り違えると、行末の `//` コメントを見落とす。 */
export function IsDigitSeparator(source, index) {
    if (!/[0-9A-Fa-f]/.test(source[index - 1] ?? '') || !/[0-9A-Fa-f]/.test(source[index + 1] ?? '')) return false;
    let start = index - 1;
    while (start > 0 && /[0-9A-Za-z']/.test(source[start - 1])) start--;
    return /[0-9]/.test(source[start]);
}

/**
 * @note コメントと文字列リテラルを空白へ潰したコードと、コメントの一覧を返す。
 * @note 行数と桁は保つ (報告する行番号を元ファイルと一致させるため)。
 */
export function SplitCode(source) {
    const code = [];
    const comments = [];
    let i = 0;
    let line = 1;
    const length = source.length;
    const blank = (ch) => (ch === '\n' ? '\n' : ' ');
    while (i < length) {
        const ch = source[i];
        const next = source[i + 1];
        if (ch === '/' && next === '/') {
            const start = i;
            while (i < length && source[i] !== '\n') { code.push(' '); i++; }
            comments.push({ line, start, text: source.slice(start, i) });
            continue;
        }
        if (ch === '/' && next === '*') {
            const start = i;
            const startLine = line;
            code.push('  '); i += 2;
            while (i < length && !(source[i] === '*' && source[i + 1] === '/')) {
                if (source[i] === '\n') line++;
                code.push(blank(source[i])); i++;
            }
            code.push('  '); i += 2;
            comments.push({ line: startLine, start, text: source.slice(start, i) });
            continue;
        }
        if (ch === 'R' && next === '"') {
            const open = source.indexOf('(', i + 2);
            if (open !== -1 && open - i < 20) {
                const delimiter = source.slice(i + 2, open);
                const close = source.indexOf(`)${delimiter}"`, open);
                if (close !== -1) {
                    const end = close + delimiter.length + 2;
                    for (; i < end; i++) { if (source[i] === '\n') line++; code.push(blank(source[i])); }
                    continue;
                }
            }
        }
        if (ch === '\'' && IsDigitSeparator(source, i)) { code.push(ch); i++; continue; }
        if (ch === '"' || ch === '\'') {
            const quote = ch;
            code.push(' '); i++;
            while (i < length && source[i] !== quote && source[i] !== '\n') {
                if (source[i] === '\\') { code.push(' '); i++; }
                code.push(' '); i++;
            }
            code.push(' '); i++;
            continue;
        }
        if (ch === '\n') line++;
        code.push(ch);
        i++;
    }
    return { code: code.join(''), comments };
}

/// @brief 宣言用のコメントを検査するため、実装のブロック内にある行コメントを識別する。
function ImplementationComments(code, comments) {
    const lineComments = comments.filter(comment => /^\/\/(?![!/])/.test(comment.text));
    const bodyComments = new Set();
    if (lineComments.length === 0) {
        return bodyComments;
    }

    // マクロ定義中の波括弧を実コードのスコープに数えない。原文の位置は保持する。
    const content = code.replace(/^[ \t]*#(?:[^\n]*?\\\r?\n)*[^\n]*/gm,
        directive => directive.replace(/[^\n]/g, ' '));
    const delimiters = content.matchAll(/[{};]/g);
    let delimiter = delimiters.next();
    const scopes = [{ body: false, statementStart: 0 }];

    // 各コメントまでの区切りを一度ずつ処理し、直近のスコープで分類する。
    for (const comment of lineComments) {
        while (!delimiter.done && delimiter.value.index < comment.start) {
            const { 0: token, index } = delimiter.value;
            const scope = scopes.at(-1);
            if (token === '{') {
                const prefix = content.slice(scope.statementStart, index);
                const opensDeclaration = /\b(?:namespace|class|struct|union|enum)\b[^{};()=]*$/.test(prefix);
                // コンストラクターの初期化子 value{...} の直後にも本体の { が続く。
                const memberInitializer = /\)\s*(?:noexcept\s*)?:[\s\S]*[\w>]\s*$/.test(prefix);
                const body = !opensDeclaration && (scope.body || /[)\]]/.test(prefix));
                scopes.push({ body, memberInitializer, statementStart: index + 1 });
            } else if (token === '}' && scopes.length > 1) {
                const closed = scopes.pop();
                if (!closed.memberInitializer) {
                    scopes.at(-1).statementStart = index + 1;
                }
            } else {
                scope.statementStart = index + 1;
            }
            delimiter = delimiters.next();
        }
        if (scopes.at(-1).body) {
            bodyComments.add(comment);
        }
    }
    return bodyComments;
}

/** @brief `(` に対応する `)` の位置を返す。同じ行に無ければ -1。 */
function MatchingParen(text, open) {
    let depth = 0;
    for (let i = open; i < text.length; i++) {
        if (text[i] === '(') depth++;
        else if (text[i] === ')' && --depth === 0) return i;
    }
    return -1;
}

/**
 * @note コードだけの 1 行にある文 (`;`) の数。`for (…;…;…)` の見出しと、`}` 直後の `;` (型や初期化子の終端) は数えない。
 * @note 括弧の中 (関数呼び出しの引数に渡したラムダ本体など) は数えない。
 */
function CountStatements(text) {
    let work = text;
    for (;;) {
        const match = /\bfor\s*\(/.exec(work);
        if (match === null) break;
        const close = MatchingParen(work, match.index + match[0].length - 1);
        work = `${work.slice(0, match.index)} ${close === -1 ? '' : work.slice(close + 1)}`;
    }
    let depth = 0;
    let count = 0;
    for (let i = 0; i < work.length; i++) {
        const ch = work[i];
        if (ch === '(') depth++;
        else if (ch === ')') depth--;
        else if (ch === ';' && depth === 0 && !/\}\s*$/.test(work.slice(0, i))) count++;
    }
    // 呼び出しの引数を複数行に分けた途中の行 (閉じ括弧が余る) は、1 つの文の一部として数えない。
    return depth < 0 ? 0 : count;
}

/**
 * @note 1 行の中に入れ子の三項演算子 (`a ? b : c ? d : e`、`a ? (b ? c : d) : e`) があるか。行単位の近似。
 * @note 並んだだけの `f(a ? b : c, d ? e : f)` は入れ子にしない。
 */
function HasNestedTernary(text) {
    const open = []; // 未完了の `?` がある括弧の深さ
    let elseDepths = []; // else 側 (`:` の後) を読んでいる括弧の深さ
    let depth = 0;
    for (let i = 0; i < text.length; i++) {
        const ch = text[i];
        if (ch === '(' || ch === '[' || ch === '{') {
            depth++;
        } else if (ch === ')' || ch === ']' || ch === '}') {
            depth--;
            while (open.length > 0 && open.at(-1) > depth) open.pop();
            elseDepths = elseDepths.filter(d => d <= depth);
        } else if (ch === ',' || ch === ';') {
            elseDepths = elseDepths.filter(d => d < depth);
        } else if (ch === '?') {
            if (open.length > 0 || elseDepths.some(d => d <= depth)) return true;
            open.push(depth);
        } else if (ch === ':') {
            if (text[i + 1] === ':') { i++; continue; }
            if (open.length > 0 && open.at(-1) === depth) {
                open.pop();
                elseDepths.push(depth);
            }
        }
    }
    return false;
}

const NOT_A_MEMBER_TYPE = new Set(['return', 'delete', 'throw', 'goto', 'else', 'case', 'co_return', 'co_await', 'co_yield', 'new', 'using', 'typedef']);
const MEMBER_DECLARATION = /^\s*((?:[A-Za-z_][\w:]*(?:<[^;(){}]*>)?[\s*&]+)+)(m_\w+)\b\s*(?:\[[^\]]*\]\s*)*(?:=[^;]*|\{[^;]*\})?;\s*$/;

/**
 * @note 可読性の規約 (1 行 1 文、条件と本体の改行、入れ子の三項演算子禁止、データメンバーの ///<) の違反を warn で追加する。
 * @note 対象は SplitCode でコメントと文字列を潰したコード行。マクロ定義 (`#` 行と `\` 継続行) は見ない。
 * @see Docs/conventions/project-workflows.md
 */
function LintReadability(lines, codeLines, add) {
    let inMacro = false;
    codeLines.forEach((text, index) => {
        const line = index + 1;
        const continues = /\\\s*$/.test(text);
        const skip = inMacro || /^\s*#/.test(text);
        inMacro = skip && continues;
        if (skip || text.trim() === '') return;

        if (CountStatements(text) >= 2) {
            add('warn', 'one-statement-per-line', line, 'A line has two or more statements. Write one statement per line');
        }

        const ifMatch = /^\s*(?:\}\s*)?(?:else\s+)?if\s*(?:constexpr\s*|consteval\s*)?\(/.exec(text);
        if (ifMatch !== null) {
            const close = MatchingParen(text, ifMatch[0].length - 1);
            if (close !== -1 && !['', '{'].includes(text.slice(close + 1).trim())) {
                add('warn', 'if-body-own-line', line, 'Do not write the if condition and its body on the same line. Put the body on the next line');
            }
        }

        const caseMatch = /^\s*(?:case\s+(?:[^:]|::)+?|default)\s*:(?!:)\s*(\S.*)$/.exec(text);
        if (caseMatch !== null && caseMatch[1].trim() !== '{') {
            add('warn', 'case-body-own-line', line, 'Do not write the case / default body on the same line. Put the body on the next line');
        }

        if (HasNestedTernary(text)) {
            add('warn', 'no-nested-ternary', line, 'Do not use nested ternary operators. Use if or an early return');
        }

        const member = MEMBER_DECLARATION.exec(text);
        if (member !== null && !NOT_A_MEMBER_TYPE.has(member[1].trim().split(/\s+/)[0]) && !/\/\/\/</.test(lines[index] ?? '')) {
            add('warn', 'member-doc', line, `Describe the data member ${member[2]} with ///< to its right`);
        }
    });
}

/** @return {{severity:'error'|'warn', rule:string, line:number, message:string, key:string}[]} */
function LintCpp(repoPath, source) {
    const findings = [];
    const lines = source.split(/\r?\n/);
    const baseName = path.basename(repoPath);
    const extension = path.extname(repoPath).toLowerCase();
    const isHeader = extension === '.hpp' || extension === '.h';
    const isRendererBackend = /Renderer\/DX1[12]|RenderDX1[12]|\/DX1[12]\//.test(repoPath);
    // `new` は nothrow による確保プリミティブへ限定する (AGENTS.md «絶対制約»)。
    const isAllocationPrimitive = /(^|\/)Memory\/MakeUnique\.hpp$/.test(repoPath);
    /// @note key は HEAD 版と突き合わせて «増えた違反» だけを残すための識別子 (OnlyNew)。
    /// @note コメントの移動や見出し変更を新しい違反と誤認しないよう、規則ごとに不変な部分で比べる。
    const add = (severity, rule, line, message, keyText = (lines[line - 1] ?? '')) => findings.push({
        severity, rule, line, message, key: `${rule}|${keyText.replace(/\s+/g, ' ').trim()}`,
    });

    // ファイルの先頭 4 行を確認し、最初に不足したタグを報告する。
    const header = lines.slice(0, 4);
    const expected = [
        new RegExp(`^/// @file\\s+${baseName.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}\\s*$`),
        /^\/\/\/ @brief\s+\S/,
        /^\/\/\/ @author\s+\S/,
        /^\/\/\/ @date\s+\d{4}-\d{2}-\d{2}\s*$/,
    ];
    const tags = ['@file <file name>', '@brief', '@author', '@date YYYY-MM-DD'];
    for (let n = 0; n < 4; n++) {
        if (!expected[n].test(header[n] ?? '')) {
            add('error', 'file-header', n + 1, `Line ${n + 1} of the 4-line header must be "/// ${tags[n]}" (AGENTS.md "Code conventions")`, `line ${n + 1}`);
            break;
        }
    }
    if (isHeader && !/^\s*#\s*pragma\s+once\b/m.test(source)) {
        add('error', 'pragma-once', 5, 'Headers need #pragma once');
    }

    const { code, comments } = SplitCode(source);
    const codeLines = code.split(/\r?\n/);

    const rules = [
        { rule: 'no-new', re: /(?<!operator\s*)\bnew\s+(?=[A-Za-z_:(])/, message: '`new` is banned. Use make_unique / make_shared' },
        { rule: 'no-delete', re: /(?<!=\s*)(?<!operator\s*)\bdelete\b/, message: '`delete` is banned. Express ownership with unique_ptr' },
        { rule: 'no-throw', re: /\bthrow\b/, message: '`throw` is banned. Use bool + Logger for recoverable errors and assert for unrecoverable ones' },
        { rule: 'no-std-exception', re: /\bstd::exception\b/, message: 'std::exception is banned' },
        { rule: 'no-dynamic-cast', re: /\bdynamic_cast\s*</, message: 'dynamic_cast is banned. Use GetComponent<T>()' },
        { rule: 'no-ranges', re: /\bstd::(ranges|views)::/, message: 'std::ranges is banned' },
        { rule: 'no-coroutine', re: /\bco_(await|yield|return)\b/, message: 'Do not use C++ suspension syntax (co_await / co_yield / co_return)' },
        { rule: 'no-native-coroutine', re: /\bstd\s*::\s*(?:coroutine_handle|coroutine_traits|suspend_always|suspend_never)\b/, message: 'Do not use the standard coroutine ABI' },
        { rule: 'no-coroutine-header', re: /^\s*#\s*include\s*[<"]coroutine[>"]/, message: 'Do not include <coroutine>' },
        { rule: 'no-modules', re: /^\s*(export\s+module\b|import\s+[\w.:]+\s*;|import\s*<)/, message: 'C++20 Modules are banned' },
        { rule: 'no-generated-hpp', re: /#\s*include\s*[<"][^>"]*\.generated\.hpp[>"]/, message: '.generated.hpp is retired. Write Reflect(IReflector&) by hand' },
        { rule: 'no-banned-lib', re: /#\s*include\s*[<"](glm\/|GLFW\/|btBulletDynamicsCommon|PxPhysicsAPI|box2d\/|Box2D\/)/, message: 'GLM / GLFW / Bullet / PhysX / Box2D are banned. Use the in-house Math / Physics' },
        { rule: 'warn-reinterpret-cast', re: /\breinterpret_cast\s*</, message: 'reinterpret_cast is allowed only for constant buffer transfers', severity: 'warn' },
    ].filter(({ rule }) => !(isAllocationPrimitive && rule === 'no-new'));
    if (isHeader) {
        rules.push({ rule: 'no-windows-h-in-header', re: /#\s*include\s*<(W|w)indows\.h>/, message: '<Windows.h> is banned in headers. Keep it inside .cpp files' });
        rules.push({ rule: 'no-using-namespace-in-header', re: /^\s*using\s+namespace\b/, message: 'using namespace is banned in engine .hpp files' });
    }
    if (!isRendererBackend) {
        rules.push({ rule: 'no-backend-downcast', re: /\bDX1[12]Renderer\s*[*&]/, message: 'DX11Renderer* / DX12Renderer* are banned. Use IRenderer& only' });
    }

    // #include は文字列扱いで潰れるので、原文の行で見る規則を分ける。
    const rawLineRules = new Set(['no-generated-hpp', 'no-banned-lib', 'no-windows-h-in-header', 'no-coroutine-header']);
    for (let n = 0; n < codeLines.length; n++) {
        for (const { rule, re, message, severity } of rules) {
            if (rule === 'no-coroutine-header' && !/^\s*#\s*include\b/.test(codeLines[n])) continue;
            const target = rawLineRules.has(rule) ? (lines[n] ?? '') : codeLines[n];
            if (re.test(target)) add(severity ?? 'error', rule, n + 1, message, target);
        }
    }

    // 長い設計説明を検出する。引数ごとの契約や出典は、引数が多い関数でも省かずに書けるよう別に扱う。
    {
        let proseLines = 0;
        let start = 0;
        const flush = () => {
            if (proseLines > 8 && start !== 1) {
                add('warn', 'doxygen-long-block', start, `The declaration comment has ${proseLines} lines. Move long design rationale to a design document (Docs/conventions/comments.md section 4)`);
            }
            start = 0;
            proseLines = 0;
        };
        lines.forEach((text, index) => {
            if (!/^\s*\/\/\/(?!<)/.test(text)) {
                flush();
                return;
            }
            if (start === 0) start = index + 1;
            if (!/^\s*\/\/\/\s*[@\\](?:param|tparam|return|see)\b/.test(text)) proseLines++;
        });
        flush();
    }
    // 宣言の契約は Doxygen に出し、関数内の段階説明には普通の行コメントを許可する。
    const implementationComments = ImplementationComments(code, comments);
    for (const comment of comments) {
        const text = comment.text;
        const isDoxygen = text.startsWith('///') || text.startsWith('/**') || text.startsWith('//!');
        if (!isDoxygen) {
            if (implementationComments.has(comment) || /^\/\/\s*(NOLINT|clang-format|namespace\b|@@FBZZ_)/.test(text)) continue;
            if (/^\/\*\s*\w*\s*=?\s*\*\/$/.test(text)) continue; // 引数名だけを示す `/*unused*/` や `/*poolTag=*/` を調べる。
            const codeBefore = codeLines[comment.line - 1] ?? '';
            if (/^\s*#\s*endif\b/.test(codeBefore)) continue;
            add('warn', 'doxygen-comment', comment.line, 'Use /// for declarations and a trailing ///< for data member descriptions');
            continue;
        }
        if (/^\/\/\/\s*[@\\]param\b(?!\[(?:in|out|in,out)\]\s+\S)/.test(text)) {
            add('warn', 'doxygen-param-direction', comment.line, 'Check how each argument is used and write @param[in] / @param[out] / @param[in,out]');
        }
        if (/@ret\b/.test(text)) add('warn', 'doxygen-tag', comment.line, '`@ret` is a non-standard tag. Use `@return`');
        if (/@(details|remarks?)\b/.test(text)) add('warn', 'doxygen-tag', comment.line, 'Do not use `@details` / `@remark`. Use a one-line `@note`');
        if (/^\/\/[\/!]<?\s*(?:@\w+\s+)?(WHY|WHAT|HOW|NOTE|TODO|FIXME)\b[^\n]*[:：]/.test(text)) add('warn', 'doxygen-label', comment.line, 'Do not write label rituals (WHY: / NOTE: / TODO:). State only facts with `@note` / `@todo`');
        if (/<[A-Za-z][A-Za-z0-9_]*>/.test(text) && !/`[^`]*<[A-Za-z][A-Za-z0-9_]*>[^`]*`/.test(text) && !/(std|template|unique_ptr|shared_ptr|vector|span|array|optional|Ref|GetComponent|<T>|<[A-Z]\w*Component>)/.test(text)) {
            add('warn', 'doxygen-html-tag', comment.line, 'Doxygen reads `<name>` as an HTML tag. Wrap it in backticks');
        }
    }
    LintReadability(lines, codeLines, add);
    // Graphics の層 (Features → Frame → RHI) を逆向きに include していないか。
    findings.push(...LintGraphicsLayers(repoPath, source));
    // パスが入力全体 (RenderViewInputs)・旧ハンドル表・IRenderPass の直接継承へ戻っていないか。
    findings.push(...LintGraphicsPassInputs(repoPath, source));
    // 検証用の別カメラ (occlusionCamera) を、判定ビューの組み立て以外が読んでいないか。
    findings.push(...LintCullingViewAssembly(repoPath, source));
    return findings;
}

function LintShader(repoPath) {
    const findings = [];
    const roots = ShaderRoots();
    const root = roots.find((candidate) => repoPath.startsWith(`${candidate}/`));
    if (root === undefined) return findings;
    const relative = repoPath.slice(root.length + 1);
    const read = (p) => readFileSync(path.join(REPO_ROOT, p), 'utf8').replace(/\r\n/g, '\n');
    const mine = read(repoPath);
    const differing = [];
    for (const other of roots) {
        if (other === root) continue;
        const counterpart = `${other}/${relative}`;
        if (!existsSync(path.join(REPO_ROOT, counterpart))) continue;
        if (read(counterpart) !== mine) differing.push(counterpart);
    }
    if (differing.length > 0) {
        findings.push({
            severity: 'error', rule: 'shader-copies', line: 1, key: `shader-copies|${differing.join(',')}`,
            message: `Shader copies differ in content: ${differing.join(', ')} (make all copies identical)`,
        });
    }
    return findings;
}

/**
 * @note `#` コメントの言語 (CMake / PowerShell) でラベル儀式を拾う。C++ の doxygen-label と同じ規則。
 * @see Docs/conventions/comments.md §1
 */
function LintHashComments(source) {
    const findings = [];
    source.split(/\r?\n/).forEach((text, index) => {
        const comment = /(?:^|\s)#\s*(?:@\w+\s+)?(WHY|WHAT|HOW|NOTE|TODO|FIXME)\b[^\n]*[:：]/.exec(text);
        if (comment) {
            findings.push({ severity: 'warn', rule: 'doxygen-label', line: index + 1, key: `doxygen-label|${text.trim()}`,
                message: 'Do not write label rituals (WHY: / NOTE: / TODO:). State only facts with `# @note` / `# @todo`' });
        }
    });
    return findings;
}

function LintCMake(repoPath, source) {
    const findings = LintHashComments(source);
    const lines = source.split(/\r?\n/);
    lines.forEach((text, index) => {
        if (/^\s*[^#]*\bFetchContent_/.test(text)) {
            findings.push({ severity: 'error', rule: 'no-fetchcontent', line: index + 1, key: `no-fetchcontent|${text.trim()}`,
                message: 'FetchContent is banned. Vendor into ThirdParty/ with LICENSE + VERSION + THIRD-PARTY-NOTICES.md' });
        }
    });
    return findings;
}

/** @brief テストの .cpp が Projects/Tests/CMakeLists.txt の SOURCES に載っているか。 */
function LintTestRegistration(repoPath) {
    if (!repoPath.startsWith('Projects/Tests/') || !repoPath.endsWith('.cpp')) return [];
    if (repoPath.includes('/TestKit/')) return [];
    const cmake = path.join(REPO_ROOT, 'Projects/Tests/CMakeLists.txt');
    if (!existsSync(cmake)) return [];
    const relative = repoPath.slice('Projects/Tests/'.length);
    if (readFileSync(cmake, 'utf8').includes(relative)) return [];
    return [{ severity: 'warn', rule: 'test-not-registered', line: 1, key: `test-not-registered|${relative}`,
        message: `${relative} is missing from SOURCES in Projects/Tests/CMakeLists.txt (it will not be built)` }];
}

/**
 * @note 入場を索引 (各根の README.md) で管理するツール置き場。
 * @note [根, 直下の項目名] を取り出す。`<Project>/Tools` のような «プロジェクト/Tools» も含む。
 */
const TOOL_ROOTS = [
    /^(Tools)\/([^/]+)/,
    /^(Projects\/DevTools)\/([^/]+)/,
    /^((?!Projects\/)[^/]+\/Tools)\/([^/]+)/,
];

/**
 * @note ツール置き場のファイルが、その根の README.md の索引に載っているか。
 * @note AI は作業中の一回きりのスクリプトを «後で使うかも» と残し、Tools が溜まり場になる。
 * @note 索引に載せる (= 呼び出し元と役割を書く) ことを入場の条件にし、置いた瞬間に止める。
 * @note 設計: AGENTS.md «ツールの置き場所»
 */
function LintToolRegistration(repoPath) {
    if (/(^|\/)(node_modules|dist|out|__pycache__)\//.test(repoPath)) return [];
    for (const pattern of TOOL_ROOTS) {
        const match = pattern.exec(repoPath);
        if (!match) continue;
        const [, root, entry] = match;
        if (entry === 'README.md') return [];
        const index = path.join(REPO_ROOT, root, 'README.md');
        const escaped = entry.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
        if (existsSync(index) && new RegExp('`' + escaped + '/?`').test(readFileSync(index, 'utf8'))) return [];
        return [{ severity: 'error', rule: 'tool-unlisted', line: 1, key: `tool-unlisted|${root}/${entry}`,
            message: `\`${entry}\` is missing from the index in ${root}/README.md. Put one-off scripts in Scratch/ (not tracked by Git). ` +
                'If it will be reused, get the user\'s approval and add its role and callers to the index' }];
    }
    return [];
}

/**
 * @note ASCII 以外を含む .ps1 が UTF-8 の BOM を持つか。
 * @note Windows PowerShell 5.1 (タスクと AgentBuild の `powershell`) は BOM の無い .ps1 を CP932 として読む。
 * @note 日本語の文字列やコメントが化けて構文エラーになるのに、PowerShell 7 では通るので気づけない。
 * @see https://learn.microsoft.com/powershell/module/microsoft.powershell.core/about/about_character_encoding
 * @note about_Character_Encoding «Character encoding in Windows PowerShell»
 */
function LintPowerShellEncoding(repoPath, absolute) {
    if (path.extname(repoPath).toLowerCase() !== '.ps1') return [];
    const bytes = readFileSync(absolute);
    const hasBom = bytes.length >= 3 && bytes[0] === 0xef && bytes[1] === 0xbb && bytes[2] === 0xbf;
    if (hasBom || bytes.every((byte) => byte < 0x80)) return [];
    return [{ severity: 'error', rule: 'ps1-bom', line: 1, key: 'ps1-bom',
        message: 'A .ps1 containing non-ASCII characters must be saved as UTF-8 with BOM. Otherwise Windows PowerShell 5.1 reads it as CP932 and raises syntax errors' }];
}

export function LintContent(repoPath, source) {
    const extension = path.extname(repoPath).toLowerCase();
    if (CPP_EXTENSIONS.has(extension)) return LintCpp(repoPath, source);
    if (path.basename(repoPath) === 'CMakeLists.txt' || extension === '.cmake') return LintCMake(repoPath, source);
    if (extension === '.ps1') return LintHashComments(source);
    return [];
}

function HeadVersion(repoPath, ref = 'HEAD') {
    try {
        return execFileSync('git', ['show', `${ref}:${repoPath}`], { cwd: REPO_ROOT, encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'], maxBuffer: 64 * 1024 * 1024 });
    } catch {
        return null;
    }
}

const renameCache = new Map();

/**
 * @note base 側の改名元パス。改名されていなければ null。
 * @note 改名先は base に無いので、これが無いと移動しただけの既存違反がすべて «増えた» 扱いになる。
 * @note base が HEAD 以外 (CI) は PR 差分と同じ merge-base 起点で見る。HEAD (手元) は作業ツリーとの比較で git mv 済みの改名を拾う。
 */
function RenameSource(repoPath, base) {
    if (!renameCache.has(base)) {
        const range = base === 'HEAD' ? ['HEAD'] : [`${base}...HEAD`];
        const renames = new Map();
        try {
            const out = execFileSync('git', ['diff', '--name-status', '-M', '--diff-filter=R', ...range], { cwd: REPO_ROOT, encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'], maxBuffer: 64 * 1024 * 1024 });
            for (const line of out.split(/\r?\n/)) {
                const [status, from, to] = line.split('\t');
                if (status?.startsWith('R') && from && to) renames.set(to, from);
            }
        } catch {
            // Git から改名前のパスが得られない場合は、新規ファイルとして検査する。
        }
        renameCache.set(base, renames);
    }
    return renameCache.get(base).get(repoPath) ?? null;
}

/** @brief HEAD 版にも同じ (規則, 行テキスト) が同数以上あった指摘を落とす。 */
function OnlyNew(findings, baseline) {
    const budget = new Map();
    for (const finding of baseline) budget.set(finding.key, (budget.get(finding.key) ?? 0) + 1);
    return findings.filter((finding) => {
        const remaining = budget.get(finding.key) ?? 0;
        if (remaining > 0) { budget.set(finding.key, remaining - 1); return false; }
        return true;
    });
}

export function LintFile(file, { all = false, base = 'HEAD' } = {}) {
    const repoPath = ToRepoPath(file);
    const absolute = path.join(REPO_ROOT, repoPath);
    if (!existsSync(absolute) || !statSync(absolute).isFile()) return [];

    // 置き場所の検査は拡張子を問わない (.py / .mjs / .ts もツールとして置かれる)。
    const findings = LintToolRegistration(repoPath);
    if (!IsLintTarget(repoPath)) return findings.map((finding) => ({ ...finding, file: repoPath }));

    const source = readFileSync(absolute, 'utf8');
    let contentFindings = LintContent(repoPath, source);
    if (!all) {
        const renamedFrom = RenameSource(repoPath, base);
        const head = HeadVersion(repoPath, base) ?? (renamedFrom ? HeadVersion(renamedFrom, base) : null);
        if (head !== null) contentFindings = OnlyNew(contentFindings, LintContent(repoPath, head));
    }
    findings.push(...contentFindings);
    if (SHADER_EXTENSIONS.has(path.extname(repoPath).toLowerCase())) findings.push(...LintShader(repoPath));
    findings.push(...LintTestRegistration(repoPath));
    findings.push(...LintPowerShellEncoding(repoPath, absolute));
    return findings.map((finding) => ({ ...finding, file: repoPath }));
}

/** @brief CI 用: base から HEAD までに変わったファイル (PR の差分)。 */
function ChangedSince(base) {
    return execFileSync('git', ['diff', '--name-only', '--diff-filter=ACMR', `${base}...HEAD`], { cwd: REPO_ROOT, encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'], maxBuffer: 64 * 1024 * 1024 })
        .split(/\r?\n/).filter(Boolean);
}

function ChangedFiles() {
    const run = (args) => execFileSync('git', args, { cwd: REPO_ROOT, encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'], maxBuffer: 64 * 1024 * 1024 })
        .split(/\r?\n/).filter(Boolean);
    const tracked = run(['diff', '--name-only', '--diff-filter=ACMR', 'HEAD']);
    const untracked = run(['ls-files', '--others', '--exclude-standard']);
    return [...new Set([...tracked, ...untracked])];
}

function Format(findings, limit = 30) {
    const out = [];
    const errors = findings.filter((finding) => finding.severity === 'error');
    const warnings = findings.filter((finding) => finding.severity === 'warn');
    for (const finding of [...errors, ...warnings].slice(0, limit)) {
        out.push(`${finding.severity === 'error' ? 'ERROR' : 'WARN'} ${finding.file}:${finding.line} ${finding.rule} ${finding.message}`);
    }
    if (findings.length > limit) out.push(`... ${findings.length - limit} more`);
    return { text: out.join('\n'), errors: errors.length, warnings: warnings.length };
}

async function ReadStdin() {
    const chunks = [];
    for await (const chunk of process.stdin) chunks.push(chunk);
    return Buffer.concat(chunks).toString('utf8');
}

/**
 * @brief Codex の apply_patch 通知から、検査対象のリポジトリ相対パスを取り出す。
 * @see https://developers.openai.com/codex/hooks#posttooluse Hooks の PostToolUse
 */
function CodexEditedFiles(payload) {
    const command = payload?.tool_input?.command;
    if (payload?.tool_name !== 'apply_patch' || typeof command !== 'string') {
        return [];
    }

    // 差分に記録された相対パスは、フックの起動位置でなく編集時の作業ディレクトリで解決する。
    const workingDirectory = typeof payload.cwd === 'string' && path.isAbsolute(payload.cwd)
        ? payload.cwd : REPO_ROOT;
    const files = new Set();
    for (const line of command.split(/\r?\n/)) {
        // 削除済みのファイルは検査せず、改名後は Move to のパスで検査する。
        const match = /^\*\*\* (?:Add File|Update File|Move to): (.+)$/.exec(line);
        if (!match) {
            continue;
        }

        const repoPath = ToRepoPath(path.resolve(workingDirectory, match[1]));
        if (!repoPath || path.isAbsolute(repoPath) || repoPath === '..' || repoPath.startsWith('../')) {
            continue;
        }
        files.add(repoPath);
    }
    return [...files];
}

/** @brief 編集されたファイルを検査し、クライアントが受け取れる形式で診断を返す。 */
async function RunEditHook(isCodex, all) {
    let payload;
    try {
        payload = JSON.parse(await ReadStdin());
    } catch {
        return 0;
    }

    const input = payload?.tool_input ?? {};
    const claudeFile = input.file_path ?? input.path ?? input.notebook_path;
    const files = isCodex ? CodexEditedFiles(payload) : [claudeFile].filter(file => typeof file === 'string');
    const findings = files.flatMap(file => LintFile(file, { all }));
    if (findings.length === 0) {
        return 0;
    }

    const { text, errors } = Format(findings, 15);
    if (errors > 0) {
        const reason = `[AgentLint] This edit added convention violations. Fix them before continuing:\n${text}`;
        if (isCodex) {
            process.stdout.write(JSON.stringify({ decision: 'block', reason }));
            return 0;
        }
        process.stderr.write(`${reason}\n`);
        return 2;
    }

    process.stdout.write(JSON.stringify({
        hookSpecificOutput: { hookEventName: 'PostToolUse', additionalContext: `[AgentLint] Warnings:\n${text}` },
    }));
    return 0;
}

async function Main(argv) {
    const all = argv.includes('--all');
    const isCodex = argv.includes('--codex-hook');
    if (isCodex || argv.includes('--hook')) {
        return RunEditHook(isCodex, all);
    }

    const baseIndex = argv.indexOf('--base');
    const base = baseIndex >= 0 ? argv[baseIndex + 1] : null;
    let files;
    if (base) {
        files = ChangedSince(base);
    } else if (argv.includes('--changed')) {
        files = ChangedFiles();
    } else {
        files = argv.filter((arg, index) => !arg.startsWith('--') && argv[index - 1] !== '--base');
    }

    if (files.length === 0) {
        console.log('usage: lint.mjs <file...> | --changed | --base <ref> | --hook | --codex-hook  [--all]');
        return 2;
    }
    const findings = files.flatMap((file) => LintFile(file, { all, base: base ?? 'HEAD' }));
    const { text, errors, warnings } = Format(findings, 200);
    if (text) console.log(text);
    console.log(`RESULT ${errors > 0 ? 'failed' : 'ok'} errors=${errors} warnings=${warnings} files=${files.length}`);
    return errors > 0 ? 1 : 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
    Main(process.argv.slice(2)).then((code) => { process.exitCode = code; });
}
