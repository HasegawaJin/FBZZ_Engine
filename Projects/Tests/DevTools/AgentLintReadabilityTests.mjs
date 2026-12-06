/// @file    AgentLintReadabilityTests.mjs
/// @brief   1 行 1 文・条件と本体の改行・入れ子の三項演算子・データメンバーの説明を検査する warn ルールの検証。
/// @author  Hasegawa Jin
/// @date    2026-12-07
import assert from 'node:assert/strict';
import test from 'node:test';
import { LintContent } from '../../DevTools/AgentLint/lint.mjs';

const RULES = ['one-statement-per-line', 'if-body-own-line', 'case-body-own-line', 'no-nested-ternary', 'member-doc'];

/** 本体を関数の中に置き、可読性ルールの [規則, 行] を返す。 */
function Findings(body, path = 'Projects/Core/src/Example.cpp') {
    const source = [
        '/// @file    Example.cpp',
        '/// @brief   検証用。',
        '/// @author  Test',
        '/// @date    2026-12-07',
        body,
    ].join('\n');
    return LintContent(path, source)
        .filter(finding => RULES.includes(finding.rule))
        .map(({ rule, line }) => [rule, line - 4]);
}

test('one-statement-per-line flags two statements and ignores for headers, strings, comments and one-line getters', () => {
    assert.deepEqual(Findings('void F() { a(); b(); }'), [['one-statement-per-line', 1]]);
    assert.deepEqual(Findings('void F() {\n    a = 1; b = 2;\n}'), [['one-statement-per-line', 2]]);
    assert.deepEqual(Findings('void F() {\n    for (int i = 0; i < 3; ++i) {\n    }\n}'), []);
    assert.deepEqual(Findings('void F() {\n    Log("a; b;"); // x; y;\n}'), []);
    assert.deepEqual(Findings('struct S {\n    int Get() const { return m_x; }\n    int m_x = 0; ///< 値。\n};'), []);
    assert.deepEqual(Findings('struct S { int a; };'), []);
    assert.deepEqual(Findings('#define TWO a(); b();'), []);
});

test('if-body-own-line and case-body-own-line require the body on its own line', () => {
    assert.deepEqual(Findings('void F() {\n    if (a) return;\n}'), [['if-body-own-line', 2]]);
    assert.deepEqual(Findings('void F() {\n    if (a) { b(); }\n}'), [['if-body-own-line', 2]]);
    assert.deepEqual(Findings('void F() {\n    if (a) {\n        b();\n    } else if (c) {\n        d();\n    }\n}'), []);
    assert.deepEqual(Findings('void F() {\n    if (a &&\n        b) {\n        c();\n    }\n}'), []);
    assert.deepEqual(Findings('void F() {\n    switch (k) {\n    case A::X: return 1;\n    }\n}'), [['case-body-own-line', 3]]);
    assert.deepEqual(Findings('void F() {\n    switch (k) {\n    default: Run();\n    }\n}'), [['case-body-own-line', 3]]);
    assert.deepEqual(Findings('void F() {\n    switch (k) {\n    case A::X: {\n        return 1;\n    }\n    case B:\n        return 2;\n    }\n}'), []);
});

test('no-nested-ternary flags nested ternaries but not side-by-side ones', () => {
    assert.deepEqual(Findings('int F() {\n    return a ? b : c ? d : e;\n}'), [['no-nested-ternary', 2]]);
    assert.deepEqual(Findings('int F() {\n    return a ? (b ? 1 : 2) : 3;\n}'), [['no-nested-ternary', 2]]);
    assert.deepEqual(Findings('int F() {\n    return a ? b : c;\n}'), []);
    assert.deepEqual(Findings('int F() {\n    return G(a ? 1 : 2, b ? 3 : 4);\n}'), []);
    assert.deepEqual(Findings('int F() {\n    return std::max(a, b) > 0 ? ns::X : ns::Y;\n}'), []);
});

test('member-doc requires /// on m_ data members only', () => {
    const source = [
        'class S {',
        '    int m_a;',
        '    std::vector<int> m_b = {}; ///< 並び。',
        '    const float& m_c;',
        '    int m_d{3};',
        '    int Get() const {',
        '        return m_a;',
        '    }',
        '};',
    ].join('\n');
    assert.deepEqual(Findings(source), [['member-doc', 2], ['member-doc', 4], ['member-doc', 5]]);
    assert.deepEqual(Findings('void S::Set() {\n    m_a = 1;\n    other.m_b = 2;\n    delete m_c;\n}'), []);
    assert.deepEqual(Findings('int S::m_count = 0;'), []);
});

test('the new rules are warnings only', () => {
    const severities = LintContent('Projects/Core/src/Example.cpp', 'void F() { if (a) b(); c(); }')
        .filter(finding => RULES.includes(finding.rule))
        .map(finding => finding.severity);
    assert.ok(severities.length > 0);
    assert.ok(severities.every(severity => severity === 'warn'));
});
