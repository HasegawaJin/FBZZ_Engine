/// @file    EditorTools.ts
/// @brief   Editor の観測・Operator・履歴・複合操作を MCP へ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { EditorCommandSchema, SemanticViewportResultSchema, ViewportCaptureResultSchema } from '../editorContracts.js';
import { DiffSceneSnapshots, Delay, TextResult, Safely, CreateCommandContext, ReadViewport } from './ToolSupport.js';

export function RegisterEditorQueryTools(server: McpServer, bus: EditorBus): void {
    server.registerTool('editor_catalog', {
        description: 'Gets the registered components and the exact type names, field types, enum labels, ranges and default values usable with component_add/set. Always refer to it before editing.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'editor.catalog' }))));

    // 操作の引数と実行可否は Editor の登録簿を正本とし、MCP へ個別に複製しない。
    /// @see Docs/design/EditorDirectApi.md
    server.registerTool('editor_op_list', {
        description: 'Returns the catalog of operations (Operators) registered in the Editor. '
            + 'It is the same registry that menus, hotkeys and the command palette read, so '
            + 'it matches \'what a person can do from the UI\'. '
            + 'available is the precondition when arguments are omitted, requiredArgs are the required arguments, and dialog indicates whether a dialog is needed. '
            + 'availability.code and message distinguish waiting for arguments, state mismatch and dialog input. '
            + 'kind is query / action / mutation, and only mutation is left in the Undo history. '
            + 'Build args with the names in params, and check whether a modifying operation is possible with dryRun=true of editor_op_invoke.',
        inputSchema: {
            search: z.string().min(1).max(128).optional()
                .describe('Partial match (case-insensitive) of id / label / desc'),
            category: z.string().min(1).max(64).optional()
                .describe('File / Edit / Selection / Viewport / Gizmo / Play / Tools / Panels'),
            includeUnavailable: z.boolean().optional()
                .describe('Default true. If false, returns only operations whose preconditions are met when arguments are omitted'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ search, category, includeUnavailable }) => Safely(async () => TextResult(await bus.Query({
        t: 'editor.op.list',
        ...(search === undefined ? {} : { search }),
        ...(category === undefined ? {} : { category }),
        ...(includeUnavailable === undefined ? {} : { includeUnavailable }),
    }))));

    // 読み取り側の Operator。invoke (write) と入口を分けてあるので read 権限でも呼べる。
    server.registerTool('editor_op_query', {
        description: 'Executes an Operator with kind=query and returns the result data. '
            + 'Look up the id and params with editor_op_list before calling. '
            + 'Write operations (action / mutation) are rejected here; use editor_op_invoke.',
        inputSchema: {
            id: z.string().min(1).max(128)
                .describe('id of the operator (e.g. "panel.list")'),
            args: z.record(z.string(), z.unknown()).optional()
                .describe('Arguments corresponding to params of editor_op_list'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id, args }) => Safely(async () => TextResult(await bus.Query({
        t: 'editor.op.query',
        id,
        ...(args === undefined ? {} : { args }),
    }))));

    server.registerTool('editor_catalog_search', {
        description: 'Searches the Component API by type name, display name, category, field name and tooltip, and returns only the needed items.',
        inputSchema: {
            query: z.string().min(1).max(128).optional(),
            category: z.string().min(1).max(128).optional(),
            limit: z.number().int().min(1).max(100).default(25),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ query, category, limit }) => Safely(async () => TextResult(await bus.Query({
        t: 'editor.catalog.search',
        ...(query === undefined ? {} : { query }),
        ...(category === undefined ? {} : { category }),
        limit,
    }))));

    server.registerTool('editor_get_state', {
        description: 'Gets the Play / Pause / stopped state, waiting for restore, and the current scene. Use it to check after execution control.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'editor.state' }))));

    server.registerTool('editor_get_undo_history', {
        description: 'Gets the Undo/Redo stacks. Returns canUndo/canRedo, the cursor, the description of the operation that will be undone / redone next, and history entries (index, label, applied) newest first. Use it to verify that your edit was left with the expected label, and to judge how many undos are needed to go back.',
        inputSchema: { limit: z.number().int().min(1).max(128).default(50) },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ limit }) => Safely(async () => TextResult(await bus.Query({ t: 'editor.undoHistory', limit }))));

    server.registerTool('console_get_logs', {
        description: 'Gets Editor logs newest first. If you pass the response cursor to afterSequence next time, you get only the logs that occurred after that.',
        inputSchema: {
            minLevel: z.enum(['debug', 'info', 'warning', 'error']).default('debug'),
            contains: z.string().min(1).max(256).optional(),
            limit: z.number().int().min(1).max(512).default(100),
            afterSequence: z.number().int().nonnegative().max(Number.MAX_SAFE_INTEGER).optional(),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ minLevel, contains, limit, afterSequence }) => Safely(async () => TextResult(await bus.Query({
        t: 'console.logs',
        minLevel,
        ...(contains === undefined ? {} : { contains }),
        ...(afterSequence === undefined ? {} : { afterSequence }),
        limit,
    }))));

    server.registerTool('editor_perceive', {
        description: 'Gets the Scene, selection and the current viewport PNG as one perception snapshot. Use it at the start and end of each iteration of an autonomous loop.',
        inputSchema: {
            w: z.number().int().min(160).max(1920).default(960),
            h: z.number().int().min(90).max(1080).default(540),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ w, h }) => Safely(async () => {
        const [state, tree, selection, logs] = await Promise.all([
            bus.Query({ t: 'editor.state' }),
            bus.Query({ t: 'scene.tree' }),
            bus.Query({ t: 'scene.selection' }),
            bus.Query({ t: 'console.logs', minLevel: 'warning', limit: 50 }),
        ]);
        const capture = await ReadViewport(bus, { t: 'viewport.capture', w, h }, ViewportCaptureResultSchema, state);
        return {
            content: [
                { type: 'text', text: JSON.stringify({ state, tree, selection, logs, provenance: capture.provenance }, null, 2) },
                { type: 'image', data: capture.base64, mimeType: capture.mimeType },
            ],
            structuredContent: { state, tree, selection, logs, width: capture.width, height: capture.height, provenance: capture.provenance },
        };
    }));

    server.registerTool('profiler_get_snapshot', {
        description: 'Gets FPS / frame time, draw calls, triangles, memory and heavy CPU samples. '
            + 'triangles / vertices leave out GPU-sized indirect draws (counted in gpuDeterminedDrawCalls) unless the viewport Stats overlay is shown; '
            + 'culled counts include CPU estimates for gpuVisibilityEstimatedObjects GPU-culled candidates.',
        inputSchema: { limit: z.number().int().min(1).max(100).default(20) },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ limit }) => Safely(async () => TextResult(await bus.Query({ t: 'profiler.snapshot', limit }))));

    server.registerTool('editor_wait', {
        description: 'Waits by polling the Play state, load completion, logs and collision conditions without stopping the Editor.',
        inputSchema: {
            event: z.enum(['playState', 'sceneReady', 'log', 'collision']),
            value: z.string().max(256).optional().describe('playState name, log substring, collision NodeId'),
            timeoutMs: z.number().int().min(100).max(60000).default(10000),
            pollMs: z.number().int().min(25).max(1000).default(100),
            afterSequence: z.number().int().nonnegative().max(Number.MAX_SAFE_INTEGER).optional()
                .describe('Start cursor for log waiting. If omitted, waits from the latest log at call time'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ event, value, timeoutMs, pollMs, afterSequence }) => Safely(async () => {
        const deadline = Date.now() + timeoutMs;
        let logCursor = afterSequence;
        if (event === 'log' && logCursor === undefined) {
            const baseline = await bus.Query({ t: 'console.logs', minLevel: 'debug', limit: 1 }) as Record<string, unknown>;
            logCursor = Number(baseline.cursor ?? 0);
        }
        do {
            if (event === 'playState' || event === 'sceneReady') {
                const state = await bus.Query({ t: 'editor.state' }) as Record<string, unknown>;
                const matched = event === 'playState'
                    ? state.playState === value
                    : state.managedBuildBusy === false && state.restorePending === false;
                if (matched) return TextResult({ matched: true, event, state });
            } else if (event === 'log') {
                if (value === undefined) throw new Error('Waiting on log requires value (a substring).');
                const logs = await bus.Query({
                    t: 'console.logs', minLevel: 'debug', contains: value, limit: 20,
                    ...(logCursor === undefined ? {} : { afterSequence: logCursor }),
                }) as Record<string, unknown>;
                if (Number(logs.count ?? 0) > 0) return TextResult({ matched: true, event, logs });
                logCursor = Number(logs.cursor ?? logCursor ?? 0);
            } else {
                const events = await bus.Query({ t: 'physics.events' }) as Record<string, unknown[]>;
                const all = [...(events.enter ?? []), ...(events.stay ?? []), ...(events.exit ?? [])] as Array<Record<string, unknown>>;
                const match = all.find((item) => value === undefined || item.a === value || item.b === value);
                if (match !== undefined) return TextResult({ matched: true, event, match });
            }
            await Delay(pollMs);
        } while (Date.now() < deadline);
        return TextResult({ matched: false, event, timeoutMs, ...(logCursor === undefined ? {} : { cursor: logCursor }) });
    }));

    server.registerTool('editor_bus_list', {
        description: 'Returns the type names and kinds (query / command / undoable) of the Command Bus that the Editor accepts. '
            + 'Only types that are undoable and have transaction=true can be passed to run_transaction. '
            + 'If a tool fails with UNKNOWN_COMMAND / UNKNOWN_QUERY, check here whether the Editor build may be older than the MCP.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'editor.bus.list' }))));
}


export function RegisterEditorCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const { dryRun, run, writeAnnotations } = CreateCommandContext(bus, permission);

    // Editor の登録簿と同じ実行条件で操作を公開する。
    // editor_op_list で見つけた操作をそのまま実行する。実行可否の判定は Editor 側の
    // poll が持つので、ホットキーやメニューでグレーアウトされる状況ではここも拒否される
    // (AI にだけできる操作、という抜け道を作らない)。
    server.registerTool('editor_op_invoke', {
        description: 'Executes an operation listed in editor_op_list. '
            + 'It goes through the same entity that menus and hotkeys call, so the result matches what a person would get in the UI. '
            + 'If the preconditions are not met it is rejected with NOT_AVAILABLE and the scene is not touched. '
            + 'Pass args with the names of the params the operator declared (undeclared keys are errors). '
            + 'With dryRun=true or dry-run permission, it checks the arguments, preconditions and whether a dialog is needed.',
        inputSchema: {
            id: z.string().min(1).max(128)
                .describe('id of the operator (e.g. "scene.save" / "gizmo.move")'),
            args: z.record(z.string(), z.unknown()).optional()
                .describe('Arguments corresponding to params of editor_op_list. Omit for operations without arguments'),
            dryRun: z.boolean().optional().describe('Pre-check with true. Always a pre-check with dry-run permission'),
        },
        annotations: writeAnnotations,
    }, ({ id, args, dryRun: preview }) => run({
        t: 'editor.op.invoke',
        id,
        ...(args === undefined ? {} : { args }),
    }, preview));

    server.registerTool('editor_undo', {
        description: 'Undoes the last Editor Command.',
        inputSchema: {},
        annotations: writeAnnotations,
    }, () => run({ t: 'editor.undo' }));

    server.registerTool('editor_redo', {
        description: 'Reapplies the undone Editor Command.',
        inputSchema: {},
        annotations: writeAnnotations,
    }, () => run({ t: 'editor.redo' }));

    server.registerTool('run_transaction', {
        description: 'Executes multiple corresponding Commands as one Undo unit. There is no general atomic guarantee on failure for legacy Commands.',
        inputSchema: {
            label: z.string().min(1).max(128),
            cmds: z.array(EditorCommandSchema).min(1).max(128),
        },
        annotations: writeAnnotations,
    }, ({ label, cmds }) => run({ t: 'editor.transaction', label, cmds }));

    server.registerTool('run_transaction_and_observe', {
        description: 'Executes multiple Commands as one Undo unit and returns the Scene diff, lint, state, logs and a semantic viewport. For the perceive, act and self-verify loop.',
        inputSchema: {
            label: z.string().min(1).max(128),
            cmds: z.array(EditorCommandSchema).min(1).max(128),
            w: z.number().int().min(160).max(1920).default(960),
            h: z.number().int().min(90).max(1080).default(540),
        },
        annotations: writeAnnotations,
    }, ({ label, cmds, w, h }) => Safely(async () => {
        const before = await bus.Query({ t: 'scene.snapshot' });
        const commandResult = await bus.Command(EditorCommandSchema.parse({ t: 'editor.transaction', label, cmds }), dryRun);
        const [after, validation, state, logs] = await Promise.all([
            bus.Query({ t: 'scene.snapshot' }),
            bus.Query({ t: 'scene.validate' }),
            bus.Query({ t: 'editor.state' }),
            bus.Query({ t: 'console.logs', minLevel: 'warning', limit: 100 }),
        ]);
        const details = { commandResult, diff: DiffSceneSnapshots(before, after), validation, state, logs };
        let capture;
        try {
            capture = await ReadViewport(bus, { t: 'viewport.semantic', w, h }, SemanticViewportResultSchema, state);
        } catch (error) {
            const evidence = { ...details, captureStatus: 'unverified', captureReason: String(error) };
            return { ...TextResult(evidence), structuredContent: evidence };
        }
        const evidence = { ...details, captureStatus: 'verified', provenance: capture.provenance, objects: capture.objects };
        return {
            content: [
                { type: 'text', text: JSON.stringify(evidence, null, 2) },
                { type: 'image', data: capture.base64, mimeType: capture.mimeType },
            ],
            structuredContent: {
                ...evidence,
                width: capture.width, height: capture.height,
                cameraPosition: capture.cameraPosition,
            },
        };
    }));
}
