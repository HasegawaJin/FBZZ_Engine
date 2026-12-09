/// @file    CSharpTools.ts
/// @brief   C# semantic source analysis and session-owned rename plans for MCP.
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { CallToolResult } from '@modelcontextprotocol/sdk/types.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { CSharpSession } from '../Analysis/RoslynClient.js';
import { Safely } from './ToolSupport.js';

const ReferencePaths = z.array(z.string().min(1).max(1024)).max(64).default([]).describe('Additional metadata DLLs relative to the active project; the current Script API is included automatically.');
const Limit = z.number().int().min(1).max(1000).default(250);
const Position = { file: z.string().min(1).max(1024).describe('Project-relative Assets/Scripts/**/*.cs source file'),
    line: z.number().int().min(1).max(2147483647).describe('1-based source line'),
    column: z.number().int().min(1).max(2147483647).describe('1-based UTF-16 column on the identifier') };
function Result(value: Record<string, unknown>): CallToolResult {
    return { content: [{ type: 'text', text: JSON.stringify(value, null, 2) }], structuredContent: value,
        ...(value.status === 'failure' ? { isError: true } : {}) };
}

/// @note Analysis covers a source snapshot, not MSBuild imports or generators; source edits never imply a successful managed build.
export function RegisterCSharpTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const session = new CSharpSession(bus, permission);
    const readAnnotations = { readOnlyHint: true, openWorldHint: false };
    server.registerTool('csharp_analyze', {
        description: 'Diagnoses the whole Assets/Scripts of the current project with Roslyn. It is source snapshot analysis using SDK references and explicit DLLs, and does not run csproj evaluation, Analyzers, Generators or the managed build.',
        inputSchema: { referencePaths: ReferencePaths, limit: Limit }, annotations: readAnnotations,
    }, options => Safely(async () => Result(await session.Analyze('diagnostics', options))));
    server.registerTool('csharp_symbols', {
        description: 'Gets the types, symbols and source locations of C# declarations, and whether they may be saved, with Roslyn. References are not guessed by string matching.',
        inputSchema: { referencePaths: ReferencePaths, filter: z.string().max(256).optional(), limit: Limit }, annotations: readAnnotations,
    }, options => Safely(async () => Result(await session.Analyze('symbols', options))));
    server.registerTool('csharp_find_references', {
        description: 'Searches the source snapshot for declarations and references of the C# symbol identical to the specified identifier. Calls by string and Scene-saved references are excluded.',
        inputSchema: { ...Position, referencePaths: ReferencePaths, limit: Limit }, annotations: readAnnotations,
    }, options => Safely(async () => Result(await session.Analyze('references', options))));
    server.registerTool('csharp_rename_preview', {
        description: 'Returns a diff that renames only the same C# symbol, and a planId valid for 5 minutes. Saved fields, Script / DataAsset types, public contracts and unresolvable code are not applicable, and diagnostics after renaming and the binding of other identifiers are checked. Does not modify files.',
        inputSchema: { ...Position, referencePaths: ReferencePaths, newName: z.string().min(1).max(256) }, annotations: readAnnotations,
    }, options => Safely(async () => Result(await session.Preview(options))));
    if (permission !== 'read') server.registerTool('csharp_rename_apply', {
        description: 'Applies the rename plan of this MCP session after re-checking the hashes of all sources / APIs / DLLs. A dry-run does not write. There is no atomic guarantee across multiple files, and on failure the recovery and conflicts are stated explicitly. A managed build is separately required.',
        inputSchema: { planId: z.string().uuid() },
        annotations: { readOnlyHint: false, destructiveHint: permission === 'write', openWorldHint: false, idempotentHint: false },
    }, ({ planId }) => Safely(async () => Result(await session.Apply(planId))));
}
