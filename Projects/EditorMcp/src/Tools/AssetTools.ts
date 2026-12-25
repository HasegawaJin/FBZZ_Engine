/// @file    AssetTools.ts
/// @brief   Asset・Sprite・VFX 画像処理の MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { AssetThumbnailResultSchema, SpriteThumbnailResultSchema } from '../editorContracts.js';
import { TextResult, Safely, CreateCommandContext } from './ToolSupport.js';

const OperatorDataSchema = z.object({ data: z.record(z.string(), z.unknown()) });

export function RegisterAssetQueryTools(server: McpServer, bus: EditorBus): void {
    const operatorQuery = (id: string, args: Record<string, unknown>) => Safely(async () => {
        const { data } = OperatorDataSchema.parse(await bus.Query({ t: 'editor.op.query', id, args }));
        return { ...TextResult(data), structuredContent: data };
    });
    server.registerTool('asset_dependencies_scan', {
        description: 'Starts an investigation of references from saved Scenes, Prefabs and assets, starting from a GUID. An unresolved GUID can also be specified.',
        inputSchema: {
            guid: z.string().regex(/^(?:guid:)?[0-9a-fA-F]{32}$/),
            maxDepth: z.int().min(1).max(16).default(4),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, (args) => operatorQuery('asset.dependencies.scan', args));

    server.registerTool('asset_dependencies_status', {
        description: 'Advances the investigation until finished and gets the referents (outgoing) or the affected referrers (incoming).'
            + 'Each edge returns the field, line number, distance and whether the reference is broken. If stale, investigate again.',
        inputSchema: {
            job: z.int().min(1).max(2147483647),
            direction: z.enum(['incoming', 'outgoing']).default('outgoing'),
            offset: z.int().min(0).max(4096).default(0),
            limit: z.int().min(1).max(100).default(100),
            maxFiles: z.int().min(1).max(32).default(4),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, (args) => operatorQuery('asset.dependencies.status', args));

    server.registerTool('asset_list', {
        description: 'Gets the list of assets in the project. Does not modify files.',
        inputSchema: { dir: z.string().min(1).optional().describe('Project-relative directory') },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ dir }) => Safely(async () => TextResult(await bus.Query({
        t: 'asset.list',
        ...(dir === undefined ? {} : { dir }),
    }))));

    server.registerTool('asset_inspect', {
        description: 'Gets the size, modification time, referents, referrers and whether a direct thumbnail is available for an asset.',
        inputSchema: { path: z.string().min(1).describe('Path relative to projectRoot') },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path }) => Safely(async () => TextResult(await bus.Query({ t: 'asset.inspect', path }))));

    server.registerTool('asset_audit_start', {
        description: 'Starts a read-only audit of the project assets: unused assets, files with identical content, GPU memory of textures and models placed without LOD. '
            + 'Repeat asset_audit_status until state is finished. A large project takes tens of seconds.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => operatorQuery('asset.audit.start', {}));

    server.registerTool('asset_audit_status', {
        description: 'Reads the progress of the asset audit, then one page of the chosen list, sorted by how much can be saved. '
            + 'Unused means that no saved scene, script, data file or project setting leads to the asset. Names built while the game runs are not found, '
            + 'so confirm with the user before deleting anything. If stale is true, assets changed after the audit started.',
        inputSchema: {
            list: z.enum(['unused', 'duplicates', 'textures', 'models']).default('unused'),
            offset: z.int().min(0).max(1000000).default(0),
            limit: z.int().min(1).max(200).default(50),
            textureMinMiB: z.int().min(0).max(4096).default(32).describe('Only textures using at least this much GPU memory'),
            minTriangles: z.int().min(0).max(100000000).default(5000).describe('Only models with at least this many triangles'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, (args) => operatorQuery('asset.audit.status', args));

    server.registerTool('asset_thumbnail', {
        description: 'Gets a PNG/JPEG asset directly as an MCP image. Generated previews of models etc. are excluded.',
        inputSchema: { path: z.string().min(1) },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path }) => Safely(async () => {
        const thumbnail = AssetThumbnailResultSchema.parse(await bus.Query({ t: 'asset.thumbnail', path }));
        return {
            content: [{ type: 'image', data: thumbnail.base64, mimeType: thumbnail.mimeType }],
            structuredContent: { path: thumbnail.path },
        };
    }));

    // テクスチャ内のコマを照会する操作を公開する。
    // Sprite はファイルではないので asset_list には出ない。切り出したコマへ
    // 参照を張るには、この 2 つで「一覧を見る → 絵を見る」しかない。
    server.registerTool('sprite_list', {
        description: 'Returns the list of frames (ID, name, rectangle, pivot) held by a Sprite Texture.'
            + 'reference is a finished form that can be passed as is to texturePath / spritePath of component_set, the albedo of a .mat '
            + '(only .mat for mesh rendering), or the texture source of a .fluid. '
            + 'Check which frame is which picture with sprite_thumbnail. '
            + 'A name also serves as a reference key, so if it is still sequential you can give it a meaningful name with sprite_rename '
            + '(the ID does not change, so existing references are not broken).',
        inputSchema: { path: z.string().min(1).describe('Image path relative to projectRoot') },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path }) => Safely(async () => TextResult(await bus.Query({ t: 'sprite.list', path }))));

    server.registerTool('sprite_thumbnail', {
        description: 'Returns an image cut out from just one Sprite frame. It is downsampled so that the long side is 256px.'
            + 'You cannot tell \'which number is which picture\' by looking at the whole sheet, so check here before choosing the assignment target.',
        inputSchema: {
            path: z.string().min(1).describe('Image path relative to projectRoot'),
            sprite: z.string().min(1).describe('ID or name of the Sprite (id / name of sprite_list)'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path, sprite }) => Safely(async () => {
        const thumbnail = SpriteThumbnailResultSchema.parse(
            await bus.Query({ t: 'sprite.thumbnail', path, sprite }));
        return {
            content: [{ type: 'image', data: thumbnail.base64, mimeType: thumbnail.mimeType }],
            structuredContent: { name: thumbnail.name, reference: thumbnail.reference },
        };
    }));
}


export function RegisterAssetCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const { run, writeAnnotations } = CreateCommandContext(bus, permission);

    server.registerTool('vfx_generate_motion_vectors', {
        description: 'Analyzes a flipbook atlas and generates a motion vector atlas (<name>_mv.png).'
            + 'columns/rows are the numbers of divisions of the atlas. MV stores the \'inverse sign of the movement to the next frame\', normalized by the maximum movement S in the atlas, '
            + 'so the particle .mat needs [textures] tex5 = <name>_mv.png and '
            + '[particle] motion_vector_strength = S / motion_vector_flipbook = true / flipbook_frame_blending = true'
            + 'to be set. If you pass materialPath they are written automatically (S cannot be known by other means).',
        inputSchema: {
            texturePath: z.string().min(1).max(1024),
            columns: z.number().int().min(1).max(64),
            rows: z.number().int().min(1).max(64),
            searchRadius: z.number().int().min(1).max(64).optional(),
            loop: z.boolean().optional(),
            rowSequences: z.boolean().optional()
                .describe('Treat each row as an independent animation (matches sprite_random_row of the .mat)'),
            materialPath: z.string().min(1).max(1024).optional()
                .describe('Particle .mat to assign the generated result to (relative to projectRoot)'),
        },
        annotations: writeAnnotations,
    }, ({ texturePath, columns, rows, searchRadius, loop, rowSequences, materialPath }) => run({
        t: 'vfx.generateMotionVectors', texturePath, columns, rows,
        ...(searchRadius === undefined ? {} : { searchRadius }),
        ...(loop === undefined ? {} : { loop }),
        ...(rowSequences === undefined ? {} : { rowSequences }),
        ...(materialPath === undefined ? {} : { materialPath }),
    }));

    // コマの名前変更と切り直しを別々の操作として登録する。
    server.registerTool('sprite_rename', {
        description: 'Renames a Sprite. The ID does not change, so saved references are not broken.'
            + 'A name also serves as a reference key, so it must be unique within the texture.'
            + 'If left sequential (_0.._271), neither people nor the AI can tell which frame is meant, so give it a meaningful name.',
        inputSchema: {
            path: z.string().min(1).max(1024).describe('Image path relative to projectRoot'),
            sprite: z.string().min(1).max(256).describe('Current ID or name'),
            name: z.string().min(1).max(128).describe('New name (unique within the texture)'),
        },
        annotations: writeAnnotations,
    }, ({ path, sprite, name }) => run({ t: 'sprite.rename', path, sprite, name }));

    server.registerTool('sprite_slice', {
        description: 'Re-slices a Sprite Texture. Same implementation as Slice in the Sprite Editor.'
            + 'type=grid (default) is an equal-interval grid; specify columns/rows or cellWidth/cellHeight.'
            + 'type=automatic makes a bounding rectangle for each connected island of alpha (for sheets with uneven frame spacing).'
            + 'The default (mode=smart) keeps the ID, name, pivot and Border of overlapping existing rectangles and only refits the rectangles, '
            + 'so both saved references and tuned pivots survive.'
            + 'mode=safe does not touch overlapping existing rectangles at all and only adds new places.'
            + 'mode=replace recreates all IDs, so every reference to those Sprites is broken.',
        inputSchema: {
            path: z.string().min(1).max(1024).describe('Image path relative to projectRoot'),
            type: z.enum(['grid', 'automatic']).optional().describe('Default is grid'),
            columns: z.number().int().min(1).max(256).optional(),
            rows: z.number().int().min(1).max(256).optional(),
            cellWidth: z.number().int().min(1).max(16384).optional(),
            cellHeight: z.number().int().min(1).max(16384).optional(),
            offsetX: z.number().int().min(0).max(16384).optional().describe('Top-left margin (grid)'),
            offsetY: z.number().int().min(0).max(16384).optional(),
            paddingX: z.number().int().min(0).max(16384).optional().describe('Gap between cells (grid)'),
            paddingY: z.number().int().min(0).max(16384).optional(),
            pivotX: z.number().min(0).max(1).optional().describe('Pivot of the new rectangles. Default 0.5'),
            pivotY: z.number().min(0).max(1).optional(),
            keepEmptyRects: z.boolean().optional().describe('With false, cells without opaque pixels are discarded (grid)'),
            prefix: z.string().min(1).max(64).optional().describe('Name prefix. Default is the file name + "_"'),
            mode: z.enum(['smart', 'safe', 'replace']).optional().describe('Default is smart (keeps the IDs)'),
        },
        annotations: writeAnnotations,
    }, ({ path, type, columns, rows, cellWidth, cellHeight, offsetX, offsetY,
        paddingX, paddingY, pivotX, pivotY, keepEmptyRects, prefix, mode }) => run({
            t: 'sprite.slice', path,
            ...(type === undefined ? {} : { type }),
            ...(columns === undefined ? {} : { columns }),
            ...(rows === undefined ? {} : { rows }),
            ...(cellWidth === undefined ? {} : { cellWidth }),
            ...(cellHeight === undefined ? {} : { cellHeight }),
            ...(offsetX === undefined ? {} : { offsetX }),
            ...(offsetY === undefined ? {} : { offsetY }),
            ...(paddingX === undefined ? {} : { paddingX }),
            ...(paddingY === undefined ? {} : { paddingY }),
            ...(pivotX === undefined ? {} : { pivotX }),
            ...(pivotY === undefined ? {} : { pivotY }),
            ...(keepEmptyRects === undefined ? {} : { keepEmptyRects }),
            ...(prefix === undefined ? {} : { prefix }),
            ...(mode === undefined ? {} : { mode }),
        }));

    server.registerTool('asset_import', {
        description: 'Imports src inside the project to dst rooted at Assets.',
        inputSchema: { src: z.string().min(1), dst: z.string().min(1) },
        annotations: writeAnnotations,
    }, ({ src, dst }) => run({ t: 'asset.import', src, dst }));
}
