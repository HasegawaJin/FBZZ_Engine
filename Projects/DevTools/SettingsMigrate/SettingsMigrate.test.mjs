/// @file    SettingsMigrate.test.mjs
/// @brief   SettingsMigrate の書き換えと冪等性の検査。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実行: node --test Projects/DevTools/SettingsMigrate/

import assert from 'node:assert/strict';
import test from 'node:test';
import { MigrateEditorSettings, MigrateLegacyBuildSettings, MigrateProjectSettings } from './SettingsMigrate.mjs';

test('旧 bgmVolume / seVolume を既定バス構成へ移す', () => {
    const source = '[audio]\nmasterVolume = 0.8\nbgmVolume = 0.5\nseVolume = 0.25\n\n[screen]\nwidth = 1280\n';
    const { text, changes } = MigrateProjectSettings(source);
    assert.equal(changes.length, 2);
    assert.ok(!text.includes('bgmVolume'));
    assert.match(text, /\[\[audio\.bus\]\]\nname = 'BGM'\nparent = 'Master'\nvolume = 0\.5\n/);
    assert.match(text, /name = 'SE'\nparent = 'Master'\nvolume = 0\.25\nreverb = true\n/);
    assert.ok(text.indexOf('[[audio.bus]]') < text.indexOf('[screen]'));
    assert.equal(MigrateProjectSettings(text).changes.length, 0);
});

test('[[audio.bus]] があれば旧音量キーは捨てるだけ', () => {
    const source = '[audio]\nbgmVolume = 0.5\n\n[[audio.bus]]\nname = \'Master\'\n';
    const { text } = MigrateProjectSettings(source);
    assert.equal(text, '[audio]\n\n[[audio.bus]]\nname = \'Master\'\n');
});

test('[cursor] の lock_mode / visible を消し、改行コードを保つ', () => {
    const source = '[cursor]\r\nhardware = true\r\nlock_mode = \'None\'\r\nvisible = true\r\n';
    const { text, changes } = MigrateProjectSettings(source);
    assert.equal(changes.length, 2);
    assert.equal(text, '[cursor]\r\nhardware = true\r\n');
});

test('pipeline の旧綴りを現行の綴りへ', () => {
    const { text } = MigrateProjectSettings("[render]\npipeline             = 'deferred+' # 注釈\n");
    assert.equal(text, "[render]\npipeline             = 'Deferred+' # 注釈\n");
    assert.equal(MigrateProjectSettings("[render]\npipeline = 'Forward'\n").changes.length, 0);
});

test('共有側に残った個人状態のセクションを個人状態のファイルへ移す', () => {
    const shared = '[view]\nshow_grid = true\n\n[camera]\nspeed = 9.0\n\n[scene]\nlast_path = \'A.scene\'\n';
    const local = '[scene]\nlast_path = \'B.scene\'\n';
    const result = MigrateEditorSettings(shared, local);
    assert.ok(!result.shared.includes('[camera]'));
    assert.ok(!result.shared.includes('[scene]'));
    assert.match(result.local, /\[camera\]\nspeed = 9\.0/);
    assert.ok(result.local.includes("last_path = 'B.scene'"));
    assert.ok(!result.local.includes('A.scene'));
    const again = MigrateEditorSettings(result.shared, result.local);
    assert.equal(again.changes.length, 0);
});

test('asset_browser 直下のスカラーと type_filter を panels の形へ', () => {
    const local = '[asset_browser]\nicon_size = 100.0\ntype_filter = 3\nbookmarks = []\n';
    const { local: text } = MigrateEditorSettings('', local);
    assert.match(text, /\[asset_browser\]\nbookmarks = \[\]\n/);
    assert.match(text, /\[\[asset_browser\.panels\]\]\nicon_size = 100\.0\ntype_filter_mask = 8\n/);
    assert.ok(!text.includes('type_filter ='));
    assert.equal(MigrateEditorSettings('', text).changes.length, 0);
});

test('show_flow_fields が無ければ show_vfx_gizmos の値で補う', () => {
    const { shared } = MigrateEditorSettings('[view]\nshow_vfx_gizmos = true\nshow_grid = false\n\n[snap]\nenabled = true\n', '');
    assert.match(shared, /\[view\]\nshow_vfx_gizmos = true\nshow_grid = false\nshow_flow_fields = true\n/);
    assert.equal(MigrateEditorSettings(shared, '').changes.length, 0);
});

test('旧 BuildSettings.toml を [build] へ移す。[build] があれば何もしない', () => {
    const legacy = "[build]\nproduct_name = 'Game'\nversion = '1.2'\n\n[[scenes]]\npath = 'A.scene'\nenabled = true\n";
    const { shared, changes } = MigrateLegacyBuildSettings('[ui]\nlanguage = \'ja\'\n', legacy);
    assert.equal(changes.length, 1);
    assert.match(shared, /\[build\]\nproduct_name = 'Game'\nversion = '1\.2'\n\n\[\[build\.scenes\]\]\npath = 'A\.scene'/);
    assert.equal(MigrateLegacyBuildSettings(shared, legacy).changes.length, 0);
});
