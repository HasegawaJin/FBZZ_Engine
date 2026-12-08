/// @file    busRegistry.test.ts
/// @brief   C++ の登録表から生成した型名一覧 (generated/busRegistry.generated.ts) の形を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note    一覧が登録表と一致するかは C++ の BusContractGenerationTest が、契約の型名が一覧と一致するかは editorContracts.ts の型検査 (tsc) が見る。
import assert from 'node:assert/strict';
import test from 'node:test';
import {
    BUS_DIRECT_COMMAND_TYPES,
    BUS_QUERY_TYPES,
    BUS_TRANSACTION_TYPES,
    BUS_UNDOABLE_COMMAND_TYPES,
} from '../generated/busRegistry.generated.js';

/// @brief 一覧は昇順で重複せず、種別をまたいで同じ型名を持たない。
test('生成された型名一覧は昇順・重複なしで、種別をまたいで重ならない', () => {
    const lists: Array<readonly string[]> = [BUS_QUERY_TYPES, BUS_DIRECT_COMMAND_TYPES, BUS_UNDOABLE_COMMAND_TYPES, BUS_TRANSACTION_TYPES];
    for (const list of lists) {
        assert.deepEqual([...list], [...list].sort());
        assert.equal(new Set(list).size, list.length);
    }
    const kinds = [...BUS_QUERY_TYPES, ...BUS_DIRECT_COMMAND_TYPES, ...BUS_UNDOABLE_COMMAND_TYPES];
    assert.equal(new Set(kinds).size, kinds.length);
});

/// @brief transaction に入れられる型は Command で、Undo 可能な型はすべて含まれる。
test('transaction に入れられる型は Command で、Undo 可能な型を全て含む', () => {
    const commands = new Set<string>([...BUS_DIRECT_COMMAND_TYPES, ...BUS_UNDOABLE_COMMAND_TYPES]);
    for (const type of BUS_TRANSACTION_TYPES) {
        assert.ok(commands.has(type), type);
    }
    for (const type of BUS_UNDOABLE_COMMAND_TYPES) {
        assert.ok((BUS_TRANSACTION_TYPES as readonly string[]).includes(type), type);
    }
});
