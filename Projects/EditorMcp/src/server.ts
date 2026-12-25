/// @file    server.ts
/// @brief   transport 非依存の MCP サーバと Editor ツール集合を生成する。
/// @author  Hasegawa Jin
/// @date    2026-07-20
import { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from './busClient.js';
import type { PermissionMode } from './config.js';
import { ToDraft2020ToolsResult } from './jsonSchemaDraft2020.js';
import { RegisterEditorTools } from './tools.js';

/// @note SDK が公開していない tools/list ハンドラーの呼び出し契約。
type RawRequestHandler = (request: unknown, extra: unknown) => Promise<unknown>;

/// @brief tools/list の応答を draft 2020-12 へ正規化する。
/// @note SDK 側の draft-07 を 2020-12 の固定長配列などに変換し、両方の transport で共有する。
function InstallDraft2020ToolSchemas(server: McpServer): void {
    const handlers = (server.server as unknown as { _requestHandlers?: Map<string, RawRequestHandler> })._requestHandlers;
    const original = handlers?.get('tools/list');
    if (!handlers || !original) {
        // SDK の内部構造が変わった場合も既定形式の一覧を利用できる。
        console.error('[FBZZ Editor MCP] warn: could not wrap the tools/list handler; the JSON Schema stays draft-07.');
        return;
    }
    handlers.set('tools/list', async (request, extra) => ToDraft2020ToolsResult(await original(request, extra)));
}

export function CreateEditorMcpServer(bus: EditorBus, permission: PermissionMode): McpServer {
    const server = new McpServer({
        name: 'fbzz-editor',
        version: '0.1.0',
    }, {
        instructions: [
            'Operates FBZZ Editor through the local Command Bus.',
            `The current permission mode is ${permission}.`,
            'At the start of work, pass id="authoring.context" to editor_op_query to check the connected project, scene and SDK. Check the Play state and unsaved changes with editor_get_state.',
            'Use editor_op_list to look up operation kinds, required arguments and whether a dialog is needed, and call query operations with editor_op_query.',
            'For bulk moves and renames including Prefabs, check the old and new paths and GUIDs of the body and .meta with asset.move_batch.preview.',
            'Use asset_dependencies_scan and asset_dependencies_status to investigate the referents of a GUID, the affected referrers and broken references.',
            'Use asset_audit_start and asset_audit_status to find unused assets, identical files, heavy textures and models without LOD.',
            'Check component types and fields with editor_catalog, and target IDs and states with scene_find and node_get_components.',
            'Search for VFX operations with editor_op_list, and check fluid settings with fluid_schema.',
            'Check the scene state with scene_validate, the appearance with editor_perceive, and the list and results of Playtests with scenario_list and scenario_status.',
            'Check overlays such as Colliders in the Scene View with viewport.overlays.inspect of editor_op_query.',
            'Use the provenance of viewport_capture and viewport_capture_semantic to check the source scene, camera, pass and frame of the rendering.',
            ...(permission === 'read' ? [] : [
                'For modifying operations, check the arguments and preconditions with dryRun=true of editor_op_invoke. To open a scene by specifying a file directly use scene_open, and to save use scene_save.',
                'Set overlay display only for the items specified in viewport.overlays.configure of editor_op_invoke. Pass true / false to args.colliders for Colliders.',
            ]),
            ...(permission === 'write' ? [
                'Execute a confirmed bulk move or rename by passing the receipt returned by the latest preview to asset.move_batch.apply.',
                'For C# changes, pass target="managed" to build_run and confirm with build_get_status that the same request ID has been applied.',
                'Start a Playtest saved in a file with scenario_run, and check the pass/fail of this run with scenario_status.',
                'Create a new fluid effect with fluid_create_effect, check the appearance with fluid_preview and fluid_job_status, and then run fluid_bake.',
            ] : []),
        ].join('\n'),
    });
    RegisterEditorTools(server, bus, permission);
    InstallDraft2020ToolSchemas(server);
    return server;
}
