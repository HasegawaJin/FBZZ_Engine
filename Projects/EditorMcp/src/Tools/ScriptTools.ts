/// @file    ScriptTools.ts
/// @brief   C# SDK と Script の読取専用 MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import { NodeIdSchema } from '../editorContracts.js';
import { TextResult, Safely } from './ToolSupport.js';

export function RegisterScriptQueryTools(server: McpServer, bus: EditorBus): void {
    server.registerTool('script_inspect', {
        description: 'Gets a lightweight summary of settings and observations by the scriptId from node_get_components. Large values return a deferred path.'
            + 'savedScriptId in the response is an ID kept across save and reload, and scriptId in the input is the handle of the current instance.'
            + 'If you specify path and start/count, an immutable snapshot of the selected subtree is created and pages are reused via observationId.'
            + 'start/count of a string are on UTF-8 byte boundaries; use the returned nextStart. close:true releases the held resources.',
        inputSchema: {
            id: NodeIdSchema, scriptId: z.string().min(1).max(128), path: z.string().optional(),
            start: z.number().int().min(0).max(Number.MAX_SAFE_INTEGER).optional(), count: z.number().int().min(1).max(2147483647).optional(),
            wireBytes: z.number().int().min(2048).max(2147483647).optional(), observationId: z.string().regex(/^[1-9][0-9]*$/).optional(), close: z.boolean().optional()
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id, scriptId, path, start, count, wireBytes, observationId, close }) => Safely(async () => TextResult(await bus.Query({
        t: 'script.inspect', id, scriptId,
        ...(path === undefined ? {} : { path }), ...(start === undefined ? {} : { start }), ...(count === undefined ? {} : { count }),
        ...(wireBytes === undefined ? {} : { wireBytes }), ...(observationId === undefined ? {} : { observationId }), ...(close === undefined ? {} : { close }),
    }))));

    server.registerTool('script_api_catalog', {
        description: 'Returns the types, methods, properties, arguments, default values, nullability and contract comments of the published C# SDK.'
            + 'The saved field catalog of a Script is script_catalog. Reading the API does not grant permission to execute methods.',
        inputSchema: {
            type: z.string().min(1).max(256).optional().describe('SDK type name or full name. All public types if omitted'),
            member: z.string().min(1).max(128).optional().describe('Return all overloads of the specified member'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ type, member }) => Safely(async () => TextResult(await bus.Query({
        t: 'script.api.catalog', ...(type === undefined ? {} : { type }), ...(member === undefined ? {} : { member }),
    }))));

    server.registerTool('script_catalog', {
        description: 'Gets the field types, saved targets and dependent Components of a registered Script. Observation getters are not executed. Get current values with script_inspect.',
        inputSchema: { type: z.string().min(1).max(128).optional() },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ type }) => Safely(async () => TextResult(await bus.Query({ t: 'script.catalog', ...(type === undefined ? {} : { type }) }))));
}
