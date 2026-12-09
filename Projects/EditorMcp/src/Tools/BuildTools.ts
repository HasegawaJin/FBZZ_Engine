/// @file    BuildTools.ts
/// @brief   Managed・配布ビルドの MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { PackageBuildOptionsSchema } from '../editorContracts.js';
import { TextResult, Safely, CreateCommandContext } from './ToolSupport.js';

export function RegisterBuildQueryTools(server: McpServer, bus: EditorBus): void {
    server.registerTool('build_get_status', {
        description: 'Returns the existing build results of the C++ DLL / HLSL, and the per-request state of C# under managed.'
            + 'For C#, pass the managedRequestId of build_run(target="managed") and check managed.request.state and terminal.'
            + 'Only applied means the requested version has been fully applied. deferred means held during Play, superseded means replaced by a newer source version, and failed is a terminal state with diagnostics.'
            + 'For distribution, pass packageRequestId to check package.state / terminal / outputReady, and read whether outputExe and managedManifest exist.'
            + 'Top-level building is the build state of the game / shaders, and managedBuildBusy is the state where applying a C# build is stopping Play. Judge completion of a C# request by terminal of managed.request.',
        inputSchema: {
            limit: z.number().int().min(1).max(20).default(5),
            managedRequestId: z.string().regex(/^managed:[1-9][0-9]{0,19}$/).optional().describe('Request ID returned by build_run(target="managed")'),
            packageRequestId: z.string().regex(/^package:[1-9][0-9]{0,19}$/).optional().describe('Request ID returned by build_run(target="package")'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ limit, managedRequestId, packageRequestId }) => Safely(async () => TextResult(await bus.Query({
        t: 'build.status', limit, ...(managedRequestId === undefined ? {} : { managedRequestId }),
        ...(packageRequestId === undefined ? {} : { packageRequestId }),
    }))));
}


export function RegisterBuildCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const { run, writeAnnotations } = CreateCommandContext(bus, permission);

    server.registerTool('build_run', {
        description: 'target="managed" (default) builds the current C# source version asynchronously. '
            + 'Pass the returned managedRequestId to build_get_status, wait for managed.request.state="applied", and then use the new catalog. '
            + 'Read the applied state of C# by request ID, and do not keep waiting for requests that became superseded / failed. '
            + 'target="package" writes out the finished product, with the destination, product name, Release etc. specified in the package settings. '
            + 'Check beforehand with editor_op_query("build.package_check", args); it cannot be started during Play or another build. '
            + 'Completion is package.state="done" / outputReady=true of build_get_status(packageRequestId), and cancelling is editor_op_invoke("build.package_cancel",{packageRequestId}).',
        inputSchema: { target: z.enum(['managed', 'package']).default('managed'), package: PackageBuildOptionsSchema.optional() },
        annotations: writeAnnotations,
    }, ({ target, package: options }) => run({ t: 'build.run', target, ...(options === undefined ? {} : { package: options }) }));
}
