/// @file    PlaytestTools.ts
/// @brief   Play・入力・シナリオ・画像比較の MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { CallToolResult } from '@modelcontextprotocol/sdk/types.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { EditorCommandSchema, JsonValueSchema, NodeIdSchema, SemanticViewportResultSchema, type EditorCommand } from '../editorContracts.js';
import { Delay, TextResult, Safely, CreateCommandContext, ReadViewport } from './ToolSupport.js';

const InputInjectionShape = {
    kind: z.enum(['key', 'axis', 'gamepadButton', 'gamepadAxis', 'mouseButton', 'mousePosition', 'mouseDelta', 'mouseScroll', 'clear']),
    key: z.string().min(1).max(32).optional(),
    buttonName: z.string().min(1).max(64).optional(),
    pressed: z.boolean().optional(),
    axis: z.string().min(1).max(64).optional(),
    button: z.number().int().min(0).max(2).optional(),
    value: z.union([z.number().finite(), z.tuple([z.number().finite(), z.number().finite()])]).optional(),
};

const InputInjectionSchema = z.object(InputInjectionShape).strict().superRefine((input, context) => {
    const isNumber = typeof input.value === 'number';
    const isVector = Array.isArray(input.value);
    const valid = input.kind === 'clear'
        || (input.kind === 'key' && input.key !== undefined && input.pressed !== undefined)
        || ((input.kind === 'axis' || input.kind === 'gamepadAxis') && input.axis !== undefined && isNumber)
        || (input.kind === 'gamepadButton' && input.buttonName !== undefined && input.pressed !== undefined)
        || (input.kind === 'mouseButton' && input.button !== undefined && input.pressed !== undefined)
        || ((input.kind === 'mousePosition' || input.kind === 'mouseDelta') && isVector)
        || (input.kind === 'mouseScroll' && isNumber);
    if (!valid) context.addIssue({ code: 'custom', message: `The input required for kind=${input.kind} is missing.` });
});

type InputInjection = z.infer<typeof InputInjectionSchema>;

/// @note MCP入力からundefinedを除き、Command Busの厳密なinput.inject契約へ変換する。
function ToInputCommand(input: InputInjection): EditorCommand {
    return {
        t: 'input.inject', kind: input.kind,
        ...(input.key === undefined ? {} : { key: input.key }),
        ...(input.buttonName === undefined ? {} : { buttonName: input.buttonName }),
        ...(input.pressed === undefined ? {} : { pressed: input.pressed }),
        ...(input.axis === undefined ? {} : { axis: input.axis }),
        ...(input.button === undefined ? {} : { button: input.button }),
        ...(input.value === undefined ? {} : { value: input.value }),
    };
}

export function RegisterPlaytestQueryTools(server: McpServer, bus: EditorBus): void {
    // 検証結果の照会を公開する。手順は Docs/design/ai-verification-loop.md を参照。
    // 操作の口だけでは «直った» を言えない。シナリオの合否・絵の差分・Editor が実際に
    // 受け付ける型の一覧を読めて初めて、AI が自分の変更を自分で検証できる。
    server.registerTool('scenario_status', {
        description: 'Returns the progress and result of a Playtest scenario. state is running / passed / failed / idle. '
            + 'When failed, failure is the reason of the first step that fell, steps is the record per step, and images is the picture comparison result '
            + '(meanDiff / badPixelRatio / the path of the diff image diff). After scenario_run, call this until state is no longer running.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'playtest.status' }))));

    server.registerTool('scenario_list', {
        description: 'Lists the *.playtest.json files under Tests/Playtests of the project. They can be passed to path of scenario_run.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'playtest.list' }))));
}


export function RegisterPlaytestCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const { dryRun, run, writeAnnotations } = CreateCommandContext(bus, permission);

    server.registerTool('input_inject', {
        description: 'Injects keys, virtual axes, gamepad buttons / axes and mouse input into Play Mode. clear releases all injected states.',
        inputSchema: InputInjectionShape,
        annotations: writeAnnotations,
    }, (input) => run(ToInputCommand(InputInjectionSchema.parse(input))));

    server.registerTool('play_control', {
        description: 'Controls start, stop, pause, resume and single-frame step of Play Mode.',
        inputSchema: { action: z.enum(['start', 'stop', 'pause', 'resume', 'step']) },
        annotations: writeAnnotations,
    }, ({ action }) => run({ t: 'play.control', action }));

    server.registerTool('playtest_run', {
        description: dryRun
            ? 'Validates the input sequence and judgment conditions of an automated playtest. Does not wait or execute.'
            : 'In one call: starts Play, time-series input, waiting, collecting this run\'s logs / performance / collisions / semantic images, and restoring the original Play state.',
        inputSchema: {
            startPlay: z.boolean().default(true).describe('Starts Play if in the editor state, resumes if paused'),
            steps: z.array(z.object({
                delayMs: z.number().int().min(0).max(10000).default(0).describe('Wait time since the previous step'),
                input: InputInjectionSchema,
            }).strict()).max(64).default([]),
            settleMs: z.number().int().min(0).max(10000).default(250).describe('Observation wait time after the final input'),
            restorePlayState: z.boolean().default(true).describe('At the end, return to the editor / paused / playing state from before the call'),
            view: z.enum(['scene', 'game']).default('game').describe('Viewport used for judgment and image capture'),
            assertions: z.object({
                noErrors: z.boolean().default(true).describe('Make error logs that occurred in this run a failure'),
                noWarnings: z.boolean().default(false).describe('Also make warning logs that occurred in this run a failure'),
                minFps: z.number().finite().positive().max(1000).optional(),
                maxFrameMs: z.number().finite().positive().max(10000).optional(),
                logContains: z.string().min(1).max(256).optional(),
                visibleNodeIds: z.array(NodeIdSchema).max(64).default([]),
            }).strict().default({ noErrors: true, noWarnings: false, visibleNodeIds: [] }),
            w: z.number().int().min(160).max(1920).default(960),
            h: z.number().int().min(90).max(1080).default(540),
        },
        annotations: writeAnnotations,
    }, ({ startPlay, steps, settleMs, restorePlayState, view, assertions, w, h }) => Safely(async () => {
        const totalWaitMs = settleMs + steps.reduce((total, step) => total + step.delayMs, 0);
        if (totalWaitMs > 60000) throw new Error('The total wait time of playtest_run must be 60000ms or less.');

        const inputCommands = steps.map((step) => ({
            delayMs: step.delayMs,
            command: EditorCommandSchema.parse(ToInputCommand(step.input)),
        }));
        const initialState = await bus.Query({ t: 'editor.state' }) as Record<string, unknown>;
        const initialPlayState = String(initialState.playState ?? 'editor');

        // dry-runでは時系列待機を省略し、全CommandをEditor側のdryRun検証へ通す。
        if (dryRun) {
            const previews: unknown[] = [];
            if (startPlay && initialPlayState === 'editor')
                previews.push(await bus.Command({ t: 'play.control', action: 'start' }, true));
            else if (startPlay && initialPlayState === 'paused')
                previews.push(await bus.Command({ t: 'play.control', action: 'resume' }, true));
            for (const step of inputCommands) previews.push(await bus.Command(step.command, true));
            previews.push(await bus.Command({ t: 'input.inject', kind: 'clear' }, true));
            if (restorePlayState && startPlay && initialPlayState === 'editor')
                previews.push(await bus.Command({ t: 'play.control', action: 'stop' }, true));
            else if (restorePlayState && startPlay && initialPlayState === 'paused')
                previews.push(await bus.Command({ t: 'play.control', action: 'pause' }, true));
            return TextResult({ dryRun: true, initialPlayState, totalWaitMs, steps: inputCommands.length, previews });
        }

        const baselineLogs = await bus.Query({ t: 'console.logs', minLevel: 'debug', limit: 1 }) as Record<string, unknown>;
        const baselineCursor = Number(baselineLogs.cursor ?? 0);
        const cleanupFailures: string[] = [];
        let operationError: unknown;
        let state: Record<string, unknown> = {};
        let logs: Record<string, unknown> = {};
        let profiler: Record<string, unknown> = {};
        let physicsEvents: unknown = {};
        let capture: z.infer<typeof SemanticViewportResultSchema> | undefined;

        const waitForState = async (expected: string, requireReady: boolean): Promise<void> => {
            const deadline = Date.now() + 10000;
            do {
                const current = await bus.Query({ t: 'editor.state' }) as Record<string, unknown>;
                const ready = !requireReady || (current.restorePending === false && current.managedBuildBusy === false);
                if (current.playState === expected && ready) return;
                await Delay(50);
            } while (Date.now() < deadline);
            throw new Error(`The Play state did not transition to ${expected}.`);
        };

        try {
            if (startPlay && initialPlayState === 'editor') {
                await bus.Command({ t: 'play.control', action: 'start' }, false);
                await waitForState('playing', false);
            } else if (startPlay && initialPlayState === 'paused') {
                await bus.Command({ t: 'play.control', action: 'resume' }, false);
                await waitForState('playing', false);
            }

            for (const step of inputCommands) {
                if (step.delayMs > 0) await Delay(step.delayMs);
                await bus.Command(step.command, false);
            }
            if (settleMs > 0) await Delay(settleMs);

            const [rawState, rawLogs, rawProfiler, rawPhysicsEvents] = await Promise.all([
                bus.Query({ t: 'editor.state' }),
                bus.Query({ t: 'console.logs', minLevel: 'debug', limit: 512, afterSequence: baselineCursor }),
                bus.Query({ t: 'profiler.snapshot', limit: 20 }),
                bus.Query({ t: 'physics.events' }),
            ]);
            state = rawState as Record<string, unknown>;
            logs = rawLogs as Record<string, unknown>;
            profiler = rawProfiler as Record<string, unknown>;
            physicsEvents = rawPhysicsEvents;
            capture = await ReadViewport(bus, { t: 'viewport.semantic', w, h, view }, SemanticViewportResultSchema, state);
        } catch (error) {
            operationError = error;
        } finally {
            try {
                await bus.Command({ t: 'input.inject', kind: 'clear' }, false);
            } catch (error) {
                cleanupFailures.push(`input clear: ${error instanceof Error ? error.message : String(error)}`);
            }

            if (restorePlayState) {
                try {
                    const current = await bus.Query({ t: 'editor.state' }) as Record<string, unknown>;
                    if (initialPlayState === 'editor' && current.playState !== 'editor') {
                        await bus.Command({ t: 'play.control', action: 'stop' }, false);
                        await waitForState('editor', true);
                    } else if (initialPlayState === 'paused' && current.playState === 'playing') {
                        await bus.Command({ t: 'play.control', action: 'pause' }, false);
                        await waitForState('paused', false);
                    } else if (initialPlayState === 'playing' && current.playState === 'paused') {
                        await bus.Command({ t: 'play.control', action: 'resume' }, false);
                        await waitForState('playing', false);
                    }
                } catch (error) {
                    cleanupFailures.push(`play state restore: ${error instanceof Error ? error.message : String(error)}`);
                }
            }
        }

        if (operationError !== undefined) throw operationError;
        if (capture === undefined) throw new Error('Could not obtain the semantic viewport.');

        const failures: string[] = [...cleanupFailures];
        const entries = Array.isArray(logs.entries) ? logs.entries as Array<Record<string, unknown>> : [];
        const errorEntries = entries.filter((entry) => entry.level === 'error');
        const warningEntries = entries.filter((entry) => entry.level === 'warning');
        if (logs.dropped === true) failures.push('The log ring buffer overflowed and some logs during the test were lost.');
        if (assertions.noErrors && errorEntries.length > 0) failures.push(`error logs: ${errorEntries.length}`);
        if (assertions.noWarnings && warningEntries.length > 0) failures.push(`warning logs: ${warningEntries.length}`);

        const fps = Number(profiler.fps ?? 0);
        const frameMs = Number(profiler.frameMs ?? 0);
        if (assertions.minFps !== undefined && fps < assertions.minFps)
            failures.push(`FPS ${fps.toFixed(2)} < ${assertions.minFps}`);
        if (assertions.maxFrameMs !== undefined && frameMs > assertions.maxFrameMs)
            failures.push(`frameMs ${frameMs.toFixed(2)} > ${assertions.maxFrameMs}`);
        if (assertions.logContains !== undefined) {
            const needle = assertions.logContains.toLowerCase();
            const found = entries.some((entry) => String(entry.message ?? '').toLowerCase().includes(needle));
            if (!found) failures.push(`The log does not contain "${assertions.logContains}".`);
        }

        const visibleIds = new Set(capture.objects.filter((object) => object.visible).map((object) => object.id));
        for (const id of assertions.visibleNodeIds) {
            if (!visibleIds.has(id)) failures.push(`Node ${id} is not shown in the viewport.`);
        }

        const restoredState = await bus.Query({ t: 'editor.state' });
        const report = {
            passed: failures.length === 0,
            failures,
            initialState,
            observedState: state,
            restoredState,
            baselineCursor,
            logs,
            profiler,
            physicsEvents,
            semantic: {
                width: capture.width,
                height: capture.height,
                view: capture.view ?? view,
                cameraPosition: capture.cameraPosition,
                objects: capture.objects,
                provenance: capture.provenance,
            },
        };
        return {
            content: [
                { type: 'text', text: JSON.stringify(report, null, 2) },
                { type: 'image', data: capture.base64, mimeType: capture.mimeType },
            ],
            structuredContent: report,
        };
    }));

    // Editor 側でフレームを進めるシナリオを開始できるようにする。
    server.registerTool('scenario_run', {
        description: 'Starts a Playtest scenario on the Editor side (returns immediately). Unlike playtest_run (a simple version that waits in real time on the MCP side), '
            + 'it advances frame by frame, so the result does not depend on the speed of the build, and the same thing can be run from --batch / CI by leaving it in a file. '
            + 'path is a .playtest.json relative to projectRoot, '
            + 'or pass the scenario body directly in scenario. The steps (steps[].do) are play / stop / pause / resume / frames / '
            + 'bus / input / assert / waitUntil / replay / capture / compareImage / log. assert and waitUntil assert '
            + 'the result of a bus Query with {query:{t:...}, path:"a.0.b", op:"==|!=|<|<=|>|>=|exists|missing|contains|length==|length>=|length<=", value}. '
            + 'During lockstep (default 1/60), one frame = lockstep seconds regardless of real time. '
            + 'The baseline image is Tests/Golden/<baseline>.png. It fails if missing, so the first time create it with updateBaselines=true, check the picture by eye, and then use it. '
            + 'Check completion with scenario_status.',
        inputSchema: {
            path: z.string().min(1).max(1024).optional().describe('e.g. Tests/Playtests/Stage01_Start.playtest.json'),
            scenario: z.record(z.string(), JsonValueSchema).optional().describe('Inline scenario {name, scene?, lockstep?, steps:[...]}'),
            updateBaselines: z.boolean().optional().describe('Recreate the baseline images of compareImage from the actual images'),
            skipImages: z.boolean().optional().describe('Skip compareImage'),
        },
        annotations: writeAnnotations,
    }, ({ path, scenario, updateBaselines, skipImages }) => run({
        t: 'playtest.run',
        ...(path === undefined ? {} : { path }),
        ...(scenario === undefined ? {} : { scenario }),
        ...(updateBaselines === undefined ? {} : { updateBaselines }),
        ...(skipImages === undefined ? {} : { skipImages }),
    }));

    server.registerTool('scenario_cancel', {
        description: 'Aborts the running Playtest. Play stops and the result is left as failed.',
        inputSchema: {},
        annotations: writeAnnotations,
    }, () => run({ t: 'playtest.cancel' }));

    server.registerTool('input_record', {
        description: 'Records the human operations during Play. action=start begins, and stop writes to path relative to projectRoot '
            + '(Tests/Playtests/Recordings/<date-time>.inputrec.json if omitted). '
            + 'The written sequence is replayed at the same frame numbers with {"do":"replay","file":"..."} in a scenario. '
            + 'Replay determinism is not guaranteed (random numbers, asynchronous loading). Check the result with assert.',
        inputSchema: {
            action: z.enum(['start', 'stop']),
            path: z.string().min(1).max(1024).optional(),
        },
        annotations: writeAnnotations,
    }, ({ action, path }) => run({ t: 'input.record', action, ...(path === undefined ? {} : { path }) }));

    server.registerTool('visual_compare', {
        description: 'Compares the current viewport once with the baseline image Tests/Golden/<baseline>.png and returns meanDiff (average difference of all pixels, 0..1), '
            + 'badPixelRatio (ratio of pixels whose difference exceeded pixelThreshold), and a diff image with the differing pixels painted red. '
            + 'Use it as a preview before deciding the threshold to write in compareImage of a scenario. updateBaseline=true recreates the baseline image from the current picture.',
        inputSchema: {
            baseline: z.string().min(1).max(128).regex(/^[A-Za-z0-9_\-/]+$/),
            view: z.enum(['game', 'scene']).default('game'),
            updateBaseline: z.boolean().optional(),
            pixelThreshold: z.number().min(0).max(1).optional(),
        },
        annotations: writeAnnotations,
    }, ({ baseline, view, updateBaseline, pixelThreshold }) => Safely(async () => {
        const raw = await bus.Command(EditorCommandSchema.parse({
            t: 'visual.compare', baseline, view,
            ...(updateBaseline === undefined ? {} : { updateBaseline }),
            ...(pixelThreshold === undefined ? {} : { pixelThreshold }),
        }), dryRun) as Record<string, unknown>;
        const { diffBase64, ...summary } = raw ?? {};
        const content: CallToolResult['content'] = [{ type: 'text', text: JSON.stringify(summary, null, 2) }];
        if (typeof diffBase64 === 'string' && diffBase64.length > 0) {
            content.push({ type: 'image', data: diffBase64, mimeType: 'image/png' });
        }
        return { content };
    }));
}
