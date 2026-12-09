/// @file    SceneSqlIndex.ts
/// @brief   Editor の実データを世代付き SQL 検索用スナップショットへ写像する。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import { spawn } from 'node:child_process';
import { createHash, randomUUID } from 'node:crypto';
import { fileURLToPath } from 'node:url';
import type { EditorBus } from '../busClient.js';
import { EmptySqlTables, SQL_FUNCTIONS, SQL_LIMITS, SQL_TABLES, type SqlCell, type SqlProcessRequest, type SqlProcessResult, type SqlTables } from './SqlSchema.js';

type JsonObject = Record<string, unknown>;

export interface SqlRefreshOptions {
    inspectNodeLimit?: number;
    referenceJobs?: number[];
}

interface Scope {
    source: 'authoring.context' | 'editor.state' | 'unavailable';
    projectRoot: string | null;
    scenePath: string | null;
    sceneGeneration: string | null;
    mode: string | null;
    verified: boolean;
}

interface Capture {
    generation: string;
    capturedAt: string;
    sourceHash: string;
    scope: Scope;
    consistency: 'single-scene-snapshot-plus-sequential-inspection';
    coverage: {
        source: 'scene.snapshot';
        sourceNodeCount: number;
        indexedNodes: number;
        excludedGenerated: number;
        inspectedNodes: number;
        inspectionNodeLimit: number;
        nodeInspectionFailures: number;
        scriptInspectionFailures: number;
        scriptInspections: number;
        scriptsOutsideInspectedNodes: 'unverified';
        propertyRowsLimited: boolean;
        omittedCells: number;
        skippedNestedValues: number;
        assetReferences: 'requested-existing-scan-jobs-only';
        referenceJobs: number[];
    };
    warnings: string[];
}

interface IndexData { capture: Capture; tables: SqlTables }

function ObjectValue(value: unknown): JsonObject | null {
    return typeof value === 'object' && value !== null && !Array.isArray(value) ? value as JsonObject : null;
}

function StringValue(value: unknown): string | null { return typeof value === 'string' ? value : null; }
function NumberValue(value: unknown): number | null { return typeof value === 'number' && Number.isFinite(value) ? value : null; }
function BooleanValue(value: unknown): number | null { return typeof value === 'boolean' ? value ? 1 : 0 : null; }
function ArrayValue(value: unknown): unknown[] { return Array.isArray(value) ? value : []; }
function Unwrap(value: unknown): JsonObject | null {
    const result = ObjectValue(value);
    return ObjectValue(result?.data) ?? result;
}

async function ReadScope(bus: EditorBus): Promise<Scope> {
    try {
        const value = Unwrap(await bus.Query({ t: 'editor.op.query', id: 'authoring.context' }));
        if (value && typeof value.projectRoot === 'string' && 'sceneGeneration' in value) {
            return { source: 'authoring.context', projectRoot: value.projectRoot,
                scenePath: StringValue(value.scenePath), sceneGeneration: StringValue(value.sceneGeneration),
                mode: StringValue(value.mode), verified: true };
        }
    } catch { }
    try {
        const value = ObjectValue(await bus.Query({ t: 'editor.state' }));
        if (value && typeof value.scene === 'string') return { source: 'editor.state', projectRoot: null,
            scenePath: value.scene, sceneGeneration: null, mode: StringValue(value.playState), verified: false };
    } catch { }
    return { source: 'unavailable', projectRoot: null, scenePath: null, sceneGeneration: null, mode: null, verified: false };
}

function ScopeChanged(before: Scope, after: Scope): boolean {
    return before.source === after.source && before.source !== 'unavailable'
        && (before.projectRoot !== after.projectRoot || before.scenePath !== after.scenePath
            || before.sceneGeneration !== after.sceneGeneration || before.mode !== after.mode);
}

function ErrorText(error: unknown): string { return error instanceof Error ? error.message : String(error); }

/// @note 一つの索引は複数の Query に由来する。Scene 内容の同時点性や保存済み全プロジェクトの網羅を保証しない。
/// @see Docs/design/ai-authoring-tools.md
export class SceneSqlIndex {
    private m_index: IndexData | undefined;
    private m_refreshing = false;
    private m_querying = false;

    Status(): Record<string, unknown> {
        return this.m_index ? { ready: true, refreshing: this.m_refreshing, querying: this.m_querying,
            ...this.m_index.capture, tableCounts: Object.fromEntries(Object.entries(this.m_index.tables).map(([name, rows]) => [name, rows.length])) }
            : { ready: false, refreshing: this.m_refreshing, querying: this.m_querying };
    }

    Schema(): Record<string, unknown> {
        return {
            schemaVersion: 1,
            tables: SQL_TABLES.map(table => ({ name: table.name, columns: table.columns })),
            functions: SQL_FUNCTIONS,
            limits: SQL_LIMITS,
            integerEncoding: 'safe-number-or-decimal-string',
            notes: [
                'The index is data derived at the time of retrieval. It does not guarantee the current Scene contents or the completeness of the whole project.',
                'scripts contains only explicit per-instance queries up to inspectNodeLimit. Deferred values are not expanded.',
                'properties.path uses the RFC 6901 format. The path of a script is the path inside the inspection response.',
                'asset_references contains only the result of the specified existing scan job. Unsaved and dynamic references are excluded.',
                'A single SELECT/CTE only. parameters are positional parameters (?). SQL cannot modify the Editor.',
            ],
            examples: [
                "SELECT n.id,n.name,c.type FROM nodes n JOIN components c ON c.node_id=n.id WHERE c.type=? ORDER BY n.name",
                "SELECT n.name,s.type,s.status FROM nodes n JOIN scripts s ON s.node_id=n.id WHERE s.status='missing'",
                'SELECT owner_path,target_path,field,line FROM asset_references ORDER BY owner_path,line',
                "SELECT n.name,r.path,r.expected_type FROM nodes n JOIN object_references r ON r.node_id=n.id WHERE r.status='missing'",
            ],
        };
    }

    async Refresh(bus: EditorBus, options: SqlRefreshOptions = {}): Promise<Record<string, unknown>> {
        if (this.m_refreshing) throw new Error('SQL_INDEX_BUSY: The index is being retrieved.');
        const inspectionLimit = options.inspectNodeLimit ?? 128;
        if (!Number.isInteger(inspectionLimit) || inspectionLimit < 0 || inspectionLimit > 512) throw new Error('SQL_INDEX_ARGUMENT: inspectNodeLimit must be 0..512.');
        const jobs = [...new Set(options.referenceJobs ?? [])];
        if (jobs.length > 16 || jobs.some(job => !Number.isSafeInteger(job) || job < 1)) throw new Error('SQL_INDEX_ARGUMENT: referenceJobs must be positive integers, at most 16 of them.');
        this.m_refreshing = true;
        try {
            const scope = await ReadScope(bus);
            const snapshot = ObjectValue(await bus.Query({ t: 'scene.snapshot' }));
            if (!snapshot || !Array.isArray(snapshot.nodes)) throw new Error('SQL_INDEX_SOURCE: scene.snapshot has no nodes array.');
            const sourceText = JSON.stringify(snapshot);
            if (Buffer.byteLength(sourceText) > SQL_LIMITS.inputBytes / 2) throw new Error('SQL_INDEX_LIMIT: The Scene snapshot exceeds 8 MiB.');
            const tables = EmptySqlTables();
            const warnings: string[] = [];
            const coverage: Capture['coverage'] = { source: 'scene.snapshot', sourceNodeCount: NumberValue(snapshot.count) ?? snapshot.nodes.length,
                indexedNodes: 0, excludedGenerated: NumberValue(snapshot.excludedGenerated) ?? 0,
                inspectedNodes: 0, inspectionNodeLimit: inspectionLimit, nodeInspectionFailures: 0, scriptInspectionFailures: 0,
                scriptInspections: 0, scriptsOutsideInspectedNodes: 'unverified', propertyRowsLimited: false,
                omittedCells: 0, skippedNestedValues: 0, assetReferences: 'requested-existing-scan-jobs-only', referenceJobs: jobs };
            const jsonCell = (value: unknown): string | null => {
                const text = JSON.stringify(value);
                if (text === undefined) return null;
                if (Buffer.byteLength(text) <= SQL_LIMITS.cellBytes) return text;
                ++coverage.omittedCells; return null;
            };
            const textCell = (value: unknown): string | null => {
                const text = StringValue(value);
                if (text === null || Buffer.byteLength(text) <= SQL_LIMITS.cellBytes) return text;
                ++coverage.omittedCells; return null;
            };
            const properties = (value: unknown, nodeId: string, kind: string, type: string, scriptId: string | null, path = '', depth = 0): void => {
                if (depth > 32) { ++coverage.skippedNestedValues; return; }
                if (tables.properties.length >= SQL_LIMITS.propertyRows) { coverage.propertyRowsLimited = true; return; }
                const object = ObjectValue(value);
                if (object && typeof object.status === 'string' && ('expectedType' in object || 'guid' in object)
                    && ('id' in object || 'guid' in object)) {
                    tables.object_references.push([nodeId, kind, type, scriptId, path, textCell(object.id), textCell(object.guid),
                        textCell(object.expectedType), object.status]);
                }
                if (Array.isArray(value)) {
                    if (value.length === 0) tables.properties.push([nodeId, kind, type, scriptId, path, 'array', null, null, null, '[]']);
                    for (let index = 0; index < value.length; ++index) {
                        properties(value[index], nodeId, kind, type, scriptId, `${path}/${index}`, depth + 1);
                        if (coverage.propertyRowsLimited) break;
                    }
                } else if (object) {
                    if (Object.keys(object).length === 0) tables.properties.push([nodeId, kind, type, scriptId, path, 'object', null, null, null, '{}']);
                    for (const [key, child] of Object.entries(object)) {
                        properties(child, nodeId, kind, type, scriptId, `${path}/${key.replace(/~/g, '~0').replace(/\//g, '~1')}`, depth + 1);
                        if (coverage.propertyRowsLimited) break;
                    }
                } else {
                    const valueType = value === null ? 'null' : typeof value;
                    tables.properties.push([nodeId, kind, type, scriptId, path, valueType, textCell(value), NumberValue(value), BooleanValue(value), jsonCell(value)]);
                }
            };
            const ids = new Set<string>();
            for (const raw of snapshot.nodes.slice(0, SQL_LIMITS.nodes)) {
                const node = ObjectValue(raw);
                if (!node || typeof node.id !== 'string' || !node.id || ids.has(node.id)) throw new Error('SQL_INDEX_SOURCE: NodeId is missing or duplicated.');
                ids.add(node.id);
                const transform = ObjectValue(node.transform);
                const local = ArrayValue(transform?.position);
                const world = ArrayValue(transform?.worldPosition);
                tables.nodes.push([node.id, textCell(node.name), textCell(node.parent), textCell(node.tag), NumberValue(node.layer),
                    BooleanValue(node.active), BooleanValue(node.activeInHierarchy),
                    ...[0, 1, 2].map(index => NumberValue(local[index])), ...[0, 1, 2].map(index => NumberValue(world[index])), jsonCell(transform)]);
                if (!Array.isArray(node.components)) throw new Error('SQL_INDEX_SOURCE: The components array is missing.');
                for (const rawComponent of node.components) {
                    const component = ObjectValue(rawComponent);
                    if (!component || typeof component.type !== 'string') throw new Error('SQL_INDEX_SOURCE: The Component type is missing.');
                    tables.components.push([node.id, component.type, jsonCell(component.fields)]);
                    properties(component.fields, node.id, 'component', component.type, null);
                }
            }
            coverage.indexedNodes = tables.nodes.length;
            if (coverage.sourceNodeCount !== snapshot.nodes.length) warnings.push('source-count-mismatch: The count of the snapshot does not match the number of nodes.');
            if (snapshot.nodes.length > SQL_LIMITS.nodes) warnings.push(`node-limit: only ${SQL_LIMITS.nodes} of ${snapshot.nodes.length} nodes retrieved`);
            for (const nodeId of [...ids].slice(0, inspectionLimit)) {
                try {
                    const node = ObjectValue(await bus.Query({ t: 'node.components', id: nodeId }));
                    if (!node || !Array.isArray(node.scripts)) throw new Error('The scripts array is missing.');
                    ++coverage.inspectedNodes;
                    for (const rawScript of node.scripts) {
                        const script = ObjectValue(rawScript);
                        if (!script || typeof script.scriptId !== 'string' || typeof script.type !== 'string') { ++coverage.scriptInspectionFailures; continue; }
                        let inspection: JsonObject | null = null;
                        let inspectionStatus = 'unverified';
                        if (coverage.scriptInspections + coverage.scriptInspectionFailures >= 1024) { inspectionStatus = 'script-limit'; }
                        else try {
                            inspection = ObjectValue(await bus.Query({ t: 'script.inspect', id: nodeId, scriptId: script.scriptId }));
                            if (!inspection) throw new Error('The Script response is not an object.');
                            inspectionStatus = 'summary'; ++coverage.scriptInspections;
                            for (const key of ['fields', 'settings', 'observations', 'references', 'deferred']) {
                                if (key in inspection) properties(inspection[key], nodeId, 'script', script.type, script.scriptId, `/${key}`);
                            }
                        } catch { inspectionStatus = 'failed'; ++coverage.scriptInspectionFailures; }
                        tables.scripts.push([nodeId, script.scriptId, textCell(script.savedScriptId), script.type, textCell(script.status),
                            BooleanValue(script.enabled), inspectionStatus, jsonCell(inspection)]);
                    }
                } catch { ++coverage.nodeInspectionFailures; }
            }
            if (coverage.inspectedNodes < coverage.indexedNodes) warnings.push('scripts-partial: The scripts table contains only the queried nodes.');
            if (coverage.nodeInspectionFailures || coverage.scriptInspectionFailures) warnings.push('inspection-failed: Values that could not be retrieved are not filled in with empty values or a normal state.');
            for (const job of jobs) {
                try {
                    let offset = 0;
                    let report: JsonObject | null = null;
                    let ownersIndexed = 0;
                    do {
                        const page = Unwrap(await bus.Query({ t: 'editor.op.query', id: 'asset.references.status', args: { job, maxFiles: 1, offset, limit: 100 } }));
                        if (!page || !Array.isArray(page.owners) || typeof page.target !== 'string') throw new Error('The reference scan response is invalid.');
                        report = page;
                        for (const rawOwner of page.owners) {
                            const owner = ObjectValue(rawOwner);
                            if (!owner || typeof owner.path !== 'string') continue;
                            ++ownersIndexed;
                            for (const rawEvidence of ArrayValue(owner.evidence)) {
                                const evidence = ObjectValue(rawEvidence);
                                if (evidence) tables.asset_references.push([job, owner.path, page.target, textCell(evidence.field), textCell(evidence.kind), NumberValue(evidence.line)]);
                            }
                        }
                        offset += page.owners.length;
                        if (!page.finished || page.stale || page.owners.length === 0) break;
                    } while (offset < (NumberValue(report?.ownerCount) ?? 0) && offset < 10000);
                    if (report) {
                        tables.asset_reference_scans.push([job, textCell(report.target), BooleanValue(report.finished), BooleanValue(report.stale), BooleanValue(report.limited),
                            NumberValue(report.ownerCount), ownersIndexed, NumberValue(report.processed), NumberValue(report.candidates), NumberValue(report.unreadable),
                            NumberValue(report.unsupported), NumberValue(report.oversized), NumberValue(report.malformed), NumberValue(report.unresolvedHints)]);
                        if (!report.finished || report.stale || report.limited || ownersIndexed !== report.ownerCount) warnings.push(`reference-job-${job}: incomplete, stale or limited reference results`);
                    }
                } catch (error) { warnings.push(`reference-job-${job}: ${ErrorText(error).slice(0, 256)}`); }
            }
            const afterScope = await ReadScope(bus);
            if (ScopeChanged(scope, afterScope)) throw new Error('SQL_INDEX_SCOPE_CHANGED: The Scene or project changed during retrieval.');
            if (!scope.verified || !afterScope.verified || scope.source !== afterScope.source) warnings.push('scope-unverified: Cannot verify the identity of the Scene instance and the project.');
            const capture: Capture = { generation: randomUUID(), capturedAt: new Date().toISOString(),
                sourceHash: createHash('sha256').update(sourceText).digest('hex'),
                scope: { ...scope, verified: scope.verified && afterScope.verified && scope.source === afterScope.source },
                consistency: 'single-scene-snapshot-plus-sequential-inspection', coverage, warnings };
            if (Buffer.byteLength(JSON.stringify(tables)) > SQL_LIMITS.inputBytes - SQL_LIMITS.queryBytes - 4096) throw new Error('SQL_INDEX_LIMIT: The transfer budget of 16 MiB for the index was exceeded.');
            this.m_index = { capture, tables };
            return { ...this.Status(), refreshing: false };
        } finally { this.m_refreshing = false; }
    }

    async Query(bus: EditorBus, generation: string, sql: string, parameters: SqlCell[] = [], maxRows = 100,
        maxBytes: number = SQL_LIMITS.resultBytes, timeoutMs: number = SQL_LIMITS.timeoutMs): Promise<Record<string, unknown>> {
        const index = this.m_index;
        if (!index) throw new Error('SQL_INDEX_NOT_READY: Call sql_index_refresh first.');
        if (generation !== index.capture.generation) throw new Error('SQL_INDEX_GENERATION: The index generation does not match.');
        if (this.m_querying) throw new Error('SQL_QUERY_BUSY: SQL of this session is being executed.');
        if (!Number.isInteger(maxRows) || maxRows < 1 || maxRows > SQL_LIMITS.resultRows
            || !Number.isInteger(maxBytes) || maxBytes < 1024 || maxBytes > SQL_LIMITS.resultBytes
            || !Number.isInteger(timeoutMs) || timeoutMs < 100 || timeoutMs > SQL_LIMITS.timeoutMs
            || parameters.length > 128 || parameters.some(value => value !== null && typeof value !== 'string' && (typeof value !== 'number' || !Number.isFinite(value)))) {
            throw new Error('SQL_QUERY_ARGUMENT: The row count, bytes, timeout or parameters are outside the limits.');
        }
        this.m_querying = true;
        try {
            const current = await ReadScope(bus);
            if (ScopeChanged(index.capture.scope, current)) throw new Error('SQL_INDEX_STALE_SCOPE: This is the index of a different Scene. Retrieve it again.');
            const result = await RunSqlProcess({ tables: index.tables, sql, parameters, maxRows, maxBytes }, timeoutMs);
            return { ...result, generation, capturedAt: index.capture.capturedAt,
                integerEncoding: 'safe-number-or-decimal-string',
                freshness: { content: 'captured-snapshot-only', scopeVerified: index.capture.scope.verified && current.verified && index.capture.scope.source === current.source,
                    comparedCurrentScope: current.source !== 'unavailable' }, coverage: index.capture.coverage, warnings: index.capture.warnings };
        } finally { this.m_querying = false; }
    }
}

/// @note SQLiteのnative同期呼出しにもdeadlineを効かせるため、timeout時は専用OSプロセスを終了する。
/// @see https://nodejs.org/api/child_process.html#child_processspawncommand-args-options Node child process lifecycle
function RunSqlProcess(request: SqlProcessRequest, timeoutMs: number): Promise<SqlProcessResult> {
    const input = JSON.stringify(request);
    if (Buffer.byteLength(input) > SQL_LIMITS.inputBytes) return Promise.reject(new Error('SQL_INPUT_LIMIT: The transfer budget was exceeded.'));
    return new Promise((resolve, reject) => {
        const child = spawn(process.execPath, ['--max-old-space-size=128', fileURLToPath(new URL('./SqlQueryProcess.js', import.meta.url))], {
            windowsHide: true, stdio: ['pipe', 'pipe', 'pipe'], env: { ...process.env, NODE_OPTIONS: '' },
        });
        let output = '';
        let stderr = '';
        let terminalError: Error | undefined;
        const timer = setTimeout(() => { terminalError = new Error('SQL_TIMEOUT: The SQL execution time limit was exceeded.'); child.kill(); }, timeoutMs);
        child.stdout.on('data', chunk => {
            output += String(chunk);
            if (Buffer.byteLength(output) > SQL_LIMITS.resultBytes + 4096) {
                terminalError = new Error('SQL_OUTPUT_LIMIT: The result transfer limit was exceeded.'); child.kill();
            }
        });
        child.stderr.on('data', chunk => { if (stderr.length < 2048) stderr += String(chunk).slice(0, 2048 - stderr.length); });
        child.stdin.on('error', error => { if (!terminalError) terminalError = error; });
        child.on('error', error => { terminalError = error; });
        child.on('close', () => {
            clearTimeout(timer);
            if (terminalError) { reject(terminalError); return; }
            try {
                const response = JSON.parse(output) as { ok: boolean; result?: SqlProcessResult; error?: string };
                if (!response.ok || !response.result) reject(new Error(response.error ?? 'SQL_PROCESS_FAILED: There is no analysis result.'));
                else resolve(response.result);
            } catch { reject(new Error(`SQL_PROCESS_FAILED: ${stderr || 'The child process did not return a valid result.'}`)); }
        });
        child.stdin.end(input);
    });
}
