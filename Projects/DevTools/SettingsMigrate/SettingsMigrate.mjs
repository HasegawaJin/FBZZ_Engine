/// @file    SettingsMigrate.mjs
/// @brief   ProjectSettings.toml・editor_settings.toml の旧キー・旧形式を現行の形式へ一括で書き換える。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ProjectSettings・EditorSettings の読み込みは旧キーを読まない (Reflect で読み書きする現行のキーだけ)。旧形式のファイルは、このツールで 1 度書き換えてから開く。
/// @note editor_settings.toml は <プロジェクト>/Assets/EditorConfig/ にあるものを対象にし、個人状態の Library/EditorLocalState.toml と旧 BuildSettings.toml も同じプロジェクトの分を扱う。
/// @note コメント・空行・改行コード (CRLF / LF) と BOM は保つ。同じファイルへ何度実行しても 2 度目以降は変更しない。
/// @note 使い方: node SettingsMigrate.mjs [--check] <ファイルまたはフォルダー>...  (フォルダーは下位の ProjectSettings.toml と editor_settings.toml を探す。--check は書き換えず、変更が要るファイルがあれば終了コード 1)

import { existsSync, mkdirSync, readFileSync, readdirSync, renameSync, statSync, writeFileSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const SKIPPED_DIRECTORIES = new Set(['.git', 'node_modules', 'build', 'ThirdParty', 'Library', 'Scratch']);

/** @brief 旧設定 (bgmVolume / seVolume) を写す先の既定バス構成。AudioBus.cpp の DefaultBusLayout と同じ。 */
const DEFAULT_BUSES = [
    { name: 'Master', parent: '', reverb: false },
    { name: 'BGM', parent: 'Master', reverb: false },
    { name: 'SE', parent: 'Master', reverb: true },
    { name: 'UI', parent: 'Master', reverb: false },
    { name: 'Voice', parent: 'Master', reverb: true },
];

/** @brief RENDERING_PIPELINE_TABLE の旧綴り (小文字・記号) と現行の綴りの対応。 */
const PIPELINE_SPELLING = new Map([
    ['forward', 'Forward'],
    ['deferred', 'Deferred'],
    ['forward_plus', 'Forward+'],
    ['forward+', 'Forward+'],
    ['deferred_plus', 'Deferred+'],
    ['deferred+', 'Deferred+'],
]);

const HEADER_PATTERN = /^\s*(\[\[?)\s*([^\]]+?)\s*\]\]?\s*(?:#.*)?$/;

/** @brief 値が数値のキー行から数値を取り出す。取り出せなければ undefined。 */
function ParseNumber(line) {
    const match = /^\s*[A-Za-z_]+\s*=\s*([-+]?[0-9][0-9_]*(?:\.[0-9_]+)?(?:[eE][-+]?[0-9]+)?)\s*(?:#.*)?$/.exec(line);
    if (!match) return undefined;
    return Number(match[1].replaceAll('_', ''));
}

/** @brief 0〜1 へ丸めた音量を TOML の数値表記にする。 */
function FormatVolume(value) {
    const clamped = Math.min(1, Math.max(0, Number.isFinite(value) ? value : 1));
    return Number.isInteger(clamped) ? clamped.toFixed(1) : String(clamped);
}

/** @brief 既定バス構成の [[audio.bus]] ブロックを作る。bgm / se は BGM / SE バスの音量。 */
function BuildBusBlocks(bgm, se) {
    const lines = [];
    for (const bus of DEFAULT_BUSES) {
        const volume = bus.name === 'BGM' ? bgm : bus.name === 'SE' ? se : 1;
        lines.push('[[audio.bus]]', `name = '${bus.name}'`);
        if (bus.parent !== '') lines.push(`parent = '${bus.parent}'`);
        lines.push(`volume = ${FormatVolume(volume)}`);
        if (bus.reverb) lines.push('reverb = true');
        lines.push('');
    }
    return lines;
}

/**
 * @brief ProjectSettings.toml の本文を現行形式へ書き換える。
 * @param {string} text 書き換え前の本文 (改行は CRLF でも LF でもよい)。
 * @returns {{text: string, changes: string[]}} 書き換え後の本文と、行った変更の説明。変更が無ければ changes は空。
 */
export function MigrateProjectSettings(text) {
    const newline = text.includes('\r\n') ? '\r\n' : '\n';
    const lines = text.split(/\r?\n/);
    const changes = [];

    let hasBusTable = false;
    for (const line of lines) {
        const header = HEADER_PATTERN.exec(line);
        if (header && header[1] === '[[' && header[2] === 'audio.bus') hasBusTable = true;
    }

    const output = [];
    let section = '';
    let legacyBgm;
    let legacySe;
    let audioEnd = -1; // output 上で [audio] の最後の行の次。
    let audioSeen = false;

    for (const line of lines) {
        const header = HEADER_PATTERN.exec(line);
        if (header) {
            if (section === 'audio') audioEnd = output.length;
            section = header[1] === '[[' ? `[[${header[2]}` : header[2];
            if (section === 'audio') audioSeen = true;
            output.push(line);
            continue;
        }

        const key = /^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=/.exec(line)?.[1];

        if (section === 'cursor' && (key === 'lock_mode' || key === 'visible')) {
            changes.push(`[cursor] removed ${key} (scripts own confinement and visibility)`);
            continue;
        }

        if (section === 'audio' && (key === 'bgmVolume' || key === 'seVolume')) {
            const value = ParseNumber(line);
            if (key === 'bgmVolume') legacyBgm = value;
            else legacySe = value;
            changes.push(`[audio] removed ${key}${hasBusTable ? ' (the value was unused because [[audio.bus]] exists)' : ' (moved to [[audio.bus]])'}`);
            continue;
        }

        if (section === 'render' && key === 'pipeline') {
            const match = /^(\s*pipeline\s*=\s*)(['"])([^'"]*)\2(.*)$/.exec(line);
            const canonical = match ? PIPELINE_SPELLING.get(match[3]) : undefined;
            if (match && canonical) {
                changes.push(`[render] pipeline ${match[3]} -> ${canonical}`);
                output.push(`${match[1]}${match[2]}${canonical}${match[2]}${match[4]}`);
                continue;
            }
        }

        output.push(line);
    }
    if (section === 'audio') audioEnd = output.length;

    const needsBusBlocks = audioSeen && !hasBusTable && (legacyBgm !== undefined || legacySe !== undefined);
    if (needsBusBlocks) {
        // 末尾の空行の手前へ入れ、直後の見出しとの間に空行を 1 つ残す。
        let insertAt = audioEnd;
        while (insertAt > 0 && output[insertAt - 1].trim() === '') insertAt -= 1;
        const blocks = ['', ...BuildBusBlocks(legacyBgm ?? 1, legacySe ?? 1)];
        output.splice(insertAt, 0, ...blocks.slice(0, -1));
    }

    return { text: output.join(newline), changes };
}


/** @brief 個人状態 (Library/EditorLocalState.toml) が持つトップレベルのセクション。EditorSettings.cpp の ReflectLocal (EditorSettingsSections.cpp の各 Reflect) と同じ。 */
const LOCAL_SECTIONS = new Set(['profiler', 'camera', 'camera_bookmarks', 'scene', 'asset_browser', 'panels',
    'console', 'animation_preview', 'inspector_sections', 'fluid_editor_state', 'sfx_editor']);

const ASSET_BROWSER_PANEL_KEYS = ['icon_size', 'tree_width', 'view_mode', 'sort_mode', 'type_filter', 'type_filter_mask',
    'search_all_folders', 'tree_show_files', 'current_folder'];

/** @brief 本文を、見出しより前の行と、見出しごとのブロックへ分ける。 */
function ParseBlocks(text) {
    const newline = text.includes('\r\n') ? '\r\n' : '\n';
    const preamble = [];
    const blocks = [];
    for (const line of text.split(/\r?\n/)) {
        const header = HEADER_PATTERN.exec(line);
        if (header) {
            const name = header[2].replaceAll('"', '').replaceAll("'", '');
            blocks.push({ array: header[1] === '[[', name, root: name.split('.')[0], lines: [line] });
        } else if (blocks.length === 0) {
            preamble.push(line);
        } else {
            blocks[blocks.length - 1].lines.push(line);
        }
    }
    return { newline, preamble, blocks };
}

function Serialize(parsed) {
    return [...parsed.preamble, ...parsed.blocks.flatMap((block) => block.lines)].join(parsed.newline);
}

function KeyIndex(lines, key) {
    return lines.findIndex((line, index) => index > 0 && new RegExp(`^\\s*${key}\\s*=`).test(line));
}

function KeyValue(lines, key) {
    const index = KeyIndex(lines, key);
    if (index < 0) return undefined;
    return lines[index].replace(/^[^=]*=\s*/, '').replace(/\s*#.*$/, '').trim();
}

function RemoveKey(lines, key) {
    const index = KeyIndex(lines, key);
    if (index >= 0) lines.splice(index, 1);
}

/** @brief 末尾の空行を除いた位置。ブロックの最後の値の直後へ行を足すために使う。 */
function ContentEnd(lines) {
    let end = lines.length;
    while (end > 1 && lines[end - 1].trim() === '') end -= 1;
    return end;
}

/** @brief 旧 type_filter (単一の列挙値) を type_filter_mask (ビット集合) へ直す。 */
function ConvertTypeFilter(lines, changes, where) {
    const legacy = KeyValue(lines, 'type_filter');
    if (legacy === undefined) return;
    const value = Number(legacy);
    const hasMask = KeyIndex(lines, 'type_filter_mask') >= 0;
    const index = KeyIndex(lines, 'type_filter');
    if (!hasMask && Number.isInteger(value) && value > 0 && value < 32) {
        lines[index] = lines[index].replace(/type_filter\s*=.*/, `type_filter_mask = ${2 ** value}`);
        changes.push(`${where} type_filter ${value} -> type_filter_mask ${2 ** value}`);
    } else {
        lines.splice(index, 1);
        changes.push(`${where} removed type_filter`);
    }
}

/**
 * @brief editor_settings.toml と個人状態ファイルの旧形式を現行形式へ書き換える。
 * @param {string} sharedText Assets/EditorConfig/editor_settings.toml の本文。
 * @param {string} localText Library/EditorLocalState.toml の本文 (無ければ空文字列)。
 * @returns {{shared: string, local: string, changes: string[]}} 書き換え後の 2 つの本文と、行った変更の説明。
 * @note 個人状態のセクションが共有側に残っていれば個人状態のファイルへ移す (同じセクションが両方にあれば、読み込みが勝たせていた個人状態を残して共有側を捨てる)。
 */
export function MigrateEditorSettings(sharedText, localText) {
    const changes = [];
    const shared = ParseBlocks(sharedText);
    const local = ParseBlocks(localText);
    const localRoots = new Set(local.blocks.map((block) => block.root));

    const keptShared = [];
    let movedAny = false;
    for (const block of shared.blocks) {
        if (!LOCAL_SECTIONS.has(block.root)) {
            keptShared.push(block);
            continue;
        }
        if (localRoots.has(block.root)) {
            changes.push(`Removed shared [${block.name}] (the same section exists in the personal state)`);
            continue;
        }
        const trailing = local.blocks.at(-1);
        if (trailing && trailing.lines.at(-1)?.trim() !== '') trailing.lines.push('');
        local.blocks.push(block);
        movedAny = true;
        changes.push(`Moved shared [${block.name}] to the personal state`);
    }
    shared.blocks = keptShared;
    if (movedAny) {
        // 取り出した最後のブロックの後ろに空行が無ければ足し、ファイル末尾を改行で終える。
        const last = local.blocks.at(-1);
        if (last.lines.at(-1)?.trim() !== '') last.lines.push('');
    }

    // [asset_browser] 直下のスカラー (1 枚だけの旧形式) を [[asset_browser.panels]] へ。
    const browser = local.blocks.find((block) => !block.array && block.name === 'asset_browser');
    const hasPanels = local.blocks.some((block) => block.array && block.name === 'asset_browser.panels');
    if (browser && !hasPanels) {
        const keys = ASSET_BROWSER_PANEL_KEYS.filter((key) => KeyIndex(browser.lines, key) >= 0);
        if (keys.length > 0) {
            const panel = { array: true, name: 'asset_browser.panels', root: 'asset_browser', lines: ['[[asset_browser.panels]]'] };
            for (const key of keys) {
                panel.lines.push(browser.lines[KeyIndex(browser.lines, key)]);
                RemoveKey(browser.lines, key);
            }
            panel.lines.push('');
            ConvertTypeFilter(panel.lines, changes, '[[asset_browser.panels]]');
            const at = local.blocks.indexOf(browser) + 1;
            local.blocks.splice(at, 0, panel);
            changes.push('Moved the top-level scalars of [asset_browser] into [[asset_browser.panels]]');
        }
    }
    for (const block of local.blocks) {
        if (block.array && block.name === 'asset_browser.panels') ConvertTypeFilter(block.lines, changes, '[[asset_browser.panels]]');
    }

    // show_flow_fields が無い旧設定は show_vfx_gizmos を引き継いでいた。
    const view = shared.blocks.find((block) => !block.array && block.name === 'view');
    if (view) {
        const gizmos = KeyValue(view.lines, 'show_vfx_gizmos');
        if (gizmos !== undefined && KeyIndex(view.lines, 'show_flow_fields') < 0) {
            view.lines.splice(ContentEnd(view.lines), 0, `show_flow_fields = ${gizmos}`);
            changes.push(`[view] added show_flow_fields = ${gizmos} (the old setting inherited show_vfx_gizmos)`);
        }
    }

    return { shared: Serialize(shared), local: Serialize(local), changes };
}

/**
 * @brief 旧 BuildSettings.toml ([build] と [[scenes]]) を editor_settings.toml の [build] / [[build.scenes]] へ移す。
 * @param {string} sharedText editor_settings.toml の本文。
 * @param {string} legacyText 旧 BuildSettings.toml の本文。
 * @returns {{shared: string, changes: string[]}} editor_settings.toml に [build] があれば何もしない (読み込みも [build] が無いときだけ旧ファイルを読んでいた)。
 */
export function MigrateLegacyBuildSettings(sharedText, legacyText) {
    const shared = ParseBlocks(sharedText);
    if (shared.blocks.some((block) => block.root === 'build')) return { shared: sharedText, changes: [] };

    const legacy = ParseBlocks(legacyText);
    const buildBlock = { array: false, name: 'build', root: 'build', lines: ['[build]'] };
    const oldBuild = legacy.blocks.find((block) => !block.array && block.name === 'build');
    for (const key of ['product_name', 'version', 'output_dir', 'development']) {
        if (oldBuild && KeyIndex(oldBuild.lines, key) >= 0) buildBlock.lines.push(oldBuild.lines[KeyIndex(oldBuild.lines, key)]);
    }
    buildBlock.lines.push('');
    const blocks = [buildBlock];
    for (const block of legacy.blocks) {
        if (!block.array || block.name !== 'scenes') continue;
        blocks.push({ array: true, name: 'build.scenes', root: 'build', lines: ['[[build.scenes]]', ...block.lines.slice(1)] });
    }
    const last = shared.blocks.at(-1);
    const tail = last ?? { lines: shared.preamble };
    if (tail.lines.at(-1)?.trim() !== '') tail.lines.push('');
    shared.blocks.push(...blocks);
    return { shared: Serialize(shared), changes: ['Moved the old BuildSettings.toml into [build] / [[build.scenes]]'] };
}

/** @brief 引数のファイル・フォルダーから ProjectSettings.toml と editor_settings.toml を集める。 */
function CollectTargets(inputs) {
    const targets = [];
    const visit = (entry) => {
        const info = statSync(entry);
        if (info.isFile()) {
            targets.push(entry);
            return;
        }
        for (const name of readdirSync(entry)) {
            if (SKIPPED_DIRECTORIES.has(name)) continue;
            const child = path.join(entry, name);
            const childInfo = statSync(child);
            if (childInfo.isDirectory()) visit(child);
            else if (name === 'ProjectSettings.toml' || name === 'editor_settings.toml') targets.push(child);
        }
    };
    for (const input of inputs) {
        if (!existsSync(input)) throw new Error(`Not found: ${input}`);
        visit(input);
    }
    return targets;
}

/** @brief UTF-8 のファイルを読む。BOM は別に返す。 */
function ReadWithBom(file) {
    const original = readFileSync(file, 'utf8');
    const hasBom = original.startsWith('\uFEFF');
    return { text: hasBom ? original.slice(1) : original, bom: hasBom ? '\uFEFF' : '' };
}

function MigrateProjectFile(target, check) {
    const { text: original, bom } = ReadWithBom(target);
    const { text, changes } = MigrateProjectSettings(original);
    if (changes.length > 0 && !check) writeFileSync(target, bom + text, 'utf8');
    return changes;
}

/** @brief <プロジェクト>/Assets/EditorConfig/editor_settings.toml から <プロジェクト> を求める。置き場所が違えば undefined。 */
function ProjectRootOf(editorSettingsPath) {
    const directory = path.dirname(path.resolve(editorSettingsPath));
    if (path.basename(directory) !== 'EditorConfig') return undefined;
    const assets = path.dirname(directory);
    if (path.basename(assets) !== 'Assets') return undefined;
    return path.dirname(assets);
}

function MigrateEditorFile(target, check) {
    const root = ProjectRootOf(target);
    const shared = ReadWithBom(target);
    const localPath = root ? path.join(root, 'Library', 'EditorLocalState.toml') : undefined;
    const local = localPath && existsSync(localPath) ? ReadWithBom(localPath) : { text: '', bom: '' };
    const legacyPath = root ? path.join(root, 'BuildSettings.toml') : undefined;
    const changes = [];

    let sharedText = shared.text;
    let localText = local.text;
    if (root) {
        const migrated = MigrateEditorSettings(sharedText, localText);
        sharedText = migrated.shared;
        localText = migrated.local;
        changes.push(...migrated.changes);
    } else if (/^\s*\[\[?\s*(?:profiler|camera|camera_bookmarks|scene|asset_browser|panels|console|animation_preview|inspector_sections|fluid_editor_state|sfx_editor)[\].]/m.test(sharedText)) {
        changes.push('Personal-state sections exist, but the file is outside <project>/Assets/EditorConfig/, so they are not moved to the personal state');
    }
    let legacyDone = false;
    if (legacyPath && existsSync(legacyPath)) {
        const migrated = MigrateLegacyBuildSettings(sharedText, readFileSync(legacyPath, 'utf8').replace(/^\uFEFF/, ''));
        sharedText = migrated.shared;
        changes.push(...migrated.changes);
        legacyDone = migrated.changes.length > 0;
    }

    if (changes.length > 0 && !check) {
        writeFileSync(target, shared.bom + sharedText, 'utf8');
        if (localPath && localText !== local.text) {
            mkdirSync(path.dirname(localPath), { recursive: true });
            writeFileSync(localPath, local.bom + localText, 'utf8');
        }
        if (legacyDone) renameSync(legacyPath, `${legacyPath}.migrated`);
    }
    return changes;
}

function Main(argv) {
    const check = argv.includes('--check');
    const inputs = argv.filter((argument) => !argument.startsWith('--'));
    if (inputs.length === 0) {
        console.error('Usage: node SettingsMigrate.mjs [--check] <file or folder>...');
        return 2;
    }

    let pending = 0;
    for (const target of CollectTargets(inputs)) {
        const changes = path.basename(target) === 'editor_settings.toml'
            ? MigrateEditorFile(target, check)
            : MigrateProjectFile(target, check);
        if (changes.length === 0) continue;
        pending += 1;
        console.log(`${target}`);
        for (const change of changes) console.log(`  - ${change}`);
    }
    console.log(check ? `${pending} file(s) need changes.` : `Rewrote ${pending} file(s).`);
    return check && pending > 0 ? 1 : 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
    process.exitCode = Main(process.argv.slice(2));
}
