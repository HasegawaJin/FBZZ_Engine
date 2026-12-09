/// @file    RenderingTools.ts
/// @brief   描画・Material・Viewport の MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { NodeIdSchema, SemanticViewportResultSchema, Vec3Schema, ViewportCaptureResultSchema } from '../editorContracts.js';
import { TextResult, Safely, CreateCommandContext, ReadViewport } from './ToolSupport.js';

export function RegisterRenderingQueryTools(server: McpServer, bus: EditorBus): void {
    server.registerTool('shader_inspect', {
        description: 'Returns the catalog of variables and texture slots that a shader exposes. '
            + 'params of a .mat and animatedParam of a VFX Mesh node require \'shader variable names\', but '
            + 'this is the only way to know the list. '
            + '**A name not listed here still passes saving and is silently ignored at runtime** '
            + '(it only appears as \'changing the value does not change the picture\'). '
            + 'components is the number of values to pass; passing just one value to a float3 variable leaves the rest at 0. '
            + 'Unused variables are removed at compile time, so they may not appear here even if declared in the HLSL '
            + '(what actually works is the substance of the compiled bytecode). '
            + 'path is the shader field of a .mat (the guid: form is also allowed) or a shader path.',
        inputSchema: {
            path: z.string().min(1).max(1024).describe('Shader path or guid: reference'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path }) => Safely(async () => TextResult(await bus.Query({ t: 'shader.inspect', path }))));

    server.registerTool('shader_get_compile_diagnostics', {
        description: 'Gets errors and warnings from DX11/DX12 runtime compilation and external HLSL builds. '
            + 'Returns the same diagnostics as the red Shader Compile Error banner of the Editor. '
            + 'Read path/entryPoint/target/message, and after fixing, recompile and confirm that it disappeared from the list.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'shader.diagnostics' }))));

    server.registerTool('material_inspect', {
        description: 'Gets the Material path of a Node, the resolved Shader, and per-instance parameter overrides.',
        inputSchema: { id: NodeIdSchema },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id }) => Safely(async () => TextResult(await bus.Query({ t: 'material.inspect', id }))));

    server.registerTool('viewport_capture', {
        description: 'Returns the PNG of the viewport rendered after the request, and its origin. It is resized within the w/h frame keeping the aspect ratio. width/height are of the PNG, and sourceWidth/sourceHeight are the dimensions of the render source.',
        inputSchema: {
            w: z.number().int().min(160).max(1920).default(960).describe('Maximum width of the PNG'),
            h: z.number().int().min(90).max(1080).default(540).describe('Maximum height of the PNG'),
            view: z.enum(['scene', 'game']).default('scene').describe('Scene / Game'),
            cameraId: NodeIdSchema.optional().describe('Verify that the camera used for rendering is this node'),
            minFrame: z.int().nonnegative().optional().describe('Oldest rendered frame to accept'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ w, h, view, cameraId, minFrame }) => Safely(async () => {
        const capture = await ReadViewport(bus, { t: 'viewport.capture', w, h, view,
            ...(cameraId === undefined ? {} : { cameraId }), ...(minFrame === undefined ? {} : { minFrame }) }, ViewportCaptureResultSchema);
        return {
            content: [{ type: 'image', data: capture.base64, mimeType: capture.mimeType }],
            structuredContent: {
                width: capture.width,
                height: capture.height,
                sourceWidth: capture.sourceWidth ?? capture.width,
                sourceHeight: capture.sourceHeight ?? capture.height,
                view: capture.view ?? view,
                ...(capture.cameraId === undefined ? {} : { cameraId: capture.cameraId }),
                provenance: capture.provenance,
            },
        };
    }));

    server.registerTool('viewport_capture_semantic', {
        description: 'Gets the Viewport PNG resized within the w/h frame keeping the aspect ratio, the GameObject coordinates on that PNG, and the origin of the scene, camera, render pass and frame.',
        inputSchema: {
            w: z.number().int().min(160).max(1920).default(960),
            h: z.number().int().min(90).max(1080).default(540),
            view: z.enum(['scene', 'game']).default('scene'),
            visibleOnly: z.boolean().default(true),
            minFrame: z.int().nonnegative().optional(),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ w, h, view, visibleOnly, minFrame }) => Safely(async () => {
        const capture = await ReadViewport(bus, { t: 'viewport.semantic', w, h, view,
            ...(minFrame === undefined ? {} : { minFrame }) }, SemanticViewportResultSchema);
        const objects = visibleOnly ? capture.objects.filter((object) => object.visible) : capture.objects;
        const details = { width: capture.width, height: capture.height,
            sourceWidth: capture.sourceWidth ?? capture.width, sourceHeight: capture.sourceHeight ?? capture.height, view: capture.view ?? view,
            cameraPosition: capture.cameraPosition, objects, provenance: capture.provenance };
        return {
            content: [
                { type: 'text', text: JSON.stringify(details, null, 2) },
                { type: 'image', data: capture.base64, mimeType: capture.mimeType },
            ],
            structuredContent: details,
        };
    }));
}


export function RegisterRenderingCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const { run, writeAnnotations } = CreateCommandContext(bus, permission);

    server.registerTool('material_assign', {
        description: 'Assigns a material asset to a GameObject. Adds a MaterialComponent if there is none.',
        inputSchema: { id: NodeIdSchema, path: z.string().min(1) },
        annotations: writeAnnotations,
    }, ({ id, path }) => run({ t: 'material.assign', id, path }));

    server.registerTool('material_set_parameter', {
        description: 'Overrides material values per GameObject. Follow writable/type/components of shader_inspect: arrays in element order, matrices row-major, bool as 0/1. Mismatched types, element counts and ranges are rejected.',
        inputSchema: {
            id: NodeIdSchema,
            parameter: z.string().min(1).max(128),
            value: z.array(z.number().finite()).min(1).max(16384),
        },
        annotations: writeAnnotations,
    }, ({ id, parameter, value }) => run({ t: 'material.override', id, parameter, value }));

    server.registerTool('material_set_shader', {
        description: 'Changes the shader path referenced by a .mat asset in the project.',
        inputSchema: { path: z.string().min(1), shaderPath: z.string().min(1) },
        annotations: writeAnnotations,
    }, ({ path, shaderPath }) => run({ t: 'material.asset.setShader', path, shaderPath }));

    server.registerTool('viewport_camera_set', {
        description: 'Moves the Scene View camera to a coordinate and makes it look at a coordinate or a NodeId.',
        inputSchema: {
            position: Vec3Schema.optional(),
            lookAt: Vec3Schema.optional(),
            targetId: NodeIdSchema.optional(),
        },
        annotations: writeAnnotations,
    }, ({ position, lookAt, targetId }) => run({
        t: 'viewport.camera',
        ...(position === undefined ? {} : { position }),
        ...(lookAt === undefined ? {} : { lookAt }),
        ...(targetId === undefined ? {} : { targetId }),
    }));
}
