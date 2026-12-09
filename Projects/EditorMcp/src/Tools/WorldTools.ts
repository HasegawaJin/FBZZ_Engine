/// @file    WorldTools.ts
/// @brief   地形・NavMesh・環境・Audio・UI の MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { NodeIdSchema, TerrainSculptOpSchema, Vec3Schema } from '../editorContracts.js';
import { TextResult, Safely, CreateCommandContext } from './ToolSupport.js';

export function RegisterWorldQueryTools(server: McpServer, bus: EditorBus): void {
    server.registerTool('terrain_inspect', {
        description: 'Returns the terrain grid resolution, cell size, maximum height, material assignments of the layers (variable count), and height / splat statistics. '
            + 'layers has as many entries as layers, stats.layerCoverage is the average weight per layer [0,1], and holeCount is the number of hole cells. '
            + 'The raw heightData (4225 values for 65x65) is not returned; read actual values at specific points by specifying points with terrain_sample. '
            + 'stats.flat=true means a flat plane that has never been sculpted yet.',
        inputSchema: { id: NodeIdSchema.optional().describe('All Terrains if omitted') },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id }) => Safely(async () => TextResult(await bus.Query({
        t: 'terrain.inspect', ...(id === undefined ? {} : { id }),
    }))));

    server.registerTool('terrain_sample', {
        description: 'Returns the terrain height, normal, slope, layer weights and whether it is a hole at the specified world coordinates. '
            + 'layerWeights is [{layer, weight}] of the nearest vertex (the top 4 layers with weight, in descending weight), and hole is true when on a hole cell. '
            + 'points may be either [x,y,z] or [x,z] (y is not used since only the height is asked). '
            + 'If you measure the same point before and after terrain_sculpt, you can confirm by numbers rather than images whether it moved by the intended amount. '
            + 'slopeDegrees is directly tied to whether the NavMesh judges it walkable.',
        inputSchema: {
            points: z.array(z.array(z.number().finite()).min(2).max(3)).min(1).max(256),
            id: NodeIdSchema.optional().describe('When limiting to a specific Terrain'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ points, id }) => Safely(async () => TextResult(await bus.Query({
        t: 'terrain.sample', points, ...(id === undefined ? {} : { id }),
    }))));

    server.registerTool('navmesh_get_state', {
        description: 'Returns the bake settings, state, polygon count and walkable bounds of NavMesh Surfaces, and the runtime state of Agents. '
            + 'Start isolating \'enemies do not come\' here; if the agentTypeId of the Surface and the Agent differ, a path can never be drawn. '
            + 'Unless bakeState=done and polygonCount>0, navmesh_find_path fails. '
            + 'stale=true is the state where the terrain, a Modifier or the settings changed after baking; a path can be drawn but does not match the current state (navmesh_bake is needed). '
            + 'When polygonCount=0, failReason and bake.{tooSteep,tooHighStep,obstructed,eroded} hold the breakdown of the cell judgments, so '
            + 'you can identify whether Max Slope / Max Climb / Agent Radius / a NotWalkable Modifier caused the failure without trying them all.',
        inputSchema: { id: NodeIdSchema.optional() },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id }) => Safely(async () => TextResult(await bus.Query({
        t: 'navmesh.state', ...(id === undefined ? {} : { id }),
    }))));

    server.registerTool('navmesh_find_path', {
        description: 'Draws a path between two points with the same A* + Funnel that the NavMeshAgent uses at runtime. '
            + 'It is the only way to check \'can it walk there\' without Play; with Play you can only observe that it \'does not go\', and '
            + 'you cannot tell whether it cannot go or does not try to (look at the latter with bt_runtime_state). '
            + 'from/to can be specified by coordinates or by NodeId (fromId/toId). If fromId is an Agent, agentTypeId and areaMask are inherited from that Agent. '
            + 'The reason of found=false is START_OR_GOAL_OFF_NAVMESH (a point is outside the surface) or NO_PATH (unreachable or blocked by areaMask). '
            + 'Whether it is blocked by areaMask can be isolated by redrawing with areaMask=-1. '
            + 'The larger detourRatio is, the longer the detour = it goes around obstacles or holes.',
        inputSchema: {
            from: Vec3Schema.optional(),
            to: Vec3Schema.optional(),
            fromId: NodeIdSchema.optional(),
            toId: NodeIdSchema.optional(),
            surfaceId: NodeIdSchema.optional().describe('If omitted, selects a baked Surface whose agentTypeId matches'),
            agentTypeId: z.number().int().min(0).max(31).optional(),
            areaMask: z.number().int().optional().describe('-1 = all areas passable'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ from, to, fromId, toId, surfaceId, agentTypeId, areaMask }) => Safely(async () => TextResult(await bus.Query({
        t: 'navmesh.path',
        ...(from === undefined ? {} : { from }),
        ...(to === undefined ? {} : { to }),
        ...(fromId === undefined ? {} : { fromId }),
        ...(toId === undefined ? {} : { toId }),
        ...(surfaceId === undefined ? {} : { surfaceId }),
        ...(agentTypeId === undefined ? {} : { agentTypeId }),
        ...(areaMask === undefined ? {} : { areaMask }),
    }))));

    server.registerTool('navmesh_sample', {
        description: 'Judges whether the specified point is on the NavMesh, and returns the height if on the surface, or the coordinates snapped to the nearest polygon if outside. '
            + 'Use it when deciding enemy spawn positions or patrol points; an Agent placed outside the surface teleports at its first step.',
        inputSchema: {
            points: z.array(z.array(z.number().finite()).length(3)).min(1).max(256),
            surfaceId: NodeIdSchema.optional(),
            agentTypeId: z.number().int().min(0).max(31).optional(),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ points, surfaceId, agentTypeId }) => Safely(async () => TextResult(await bus.Query({
        t: 'navmesh.sample', points,
        ...(surfaceId === undefined ? {} : { surfaceId }),
        ...(agentTypeId === undefined ? {} : { agentTypeId }),
    }))));

    server.registerTool('environment_inspect', {
        description: 'Returns environment components such as sky, sun / moon, atmospheric scattering, ambient light (IBL), volumetric clouds and post-processing, and '
            + 'the settings of all lights, in one call. It is the entry point for investigating why this picture has this brightness. '
            + 'The returned fields correspond one to one with the field definitions of editor_catalog, so they can be written back as is with component_set. '
            + 'The target is the whole Environment category of ComponentRegistry, so new environment components are included automatically.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'environment.inspect' }))));

    server.registerTool('audio_inspect', {
        description: 'Returns the settings of AudioSource (clipPath / volume / spatialBlend / distance attenuation / busName) and its playback state, '
            + 'the list of AudioListeners, and the configuration of the mixer buses. '
            + 'runtime.playing is not saved, so it does not appear in component queries; whether it is sounding can be confirmed only here. '
            + 'If there are 0 AudioListeners, distance attenuation of 3D sound has no effect (shown in warning). '
            + 'busName accepts only names in buses[].name, and an unknown name silently falls back to Master. '
            + 'The reverb of AudioReverbZone applies only to sounds sent to buses whose buses[].reverb is true. '
            + 'If activeVoices sticks to voiceLimit, sounds are folded starting from those with a low AudioSource priority. '
            + 'Creating and adjusting procedural sound effects (.synth) is done with the sfx.* Operators (editor_op_invoke / editor_op_query).',
        inputSchema: { id: NodeIdSchema.optional() },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id }) => Safely(async () => TextResult(await bus.Query({
        t: 'audio.inspect', ...(id === undefined ? {} : { id }),
    }))));

    server.registerTool('ui_inspect', {
        description: 'Returns the UI tree rooted at a UI Canvas, together with the component values of each element. '
            + 'UI positions are decided by rectangles, not by the Transform, so the hierarchy of scene_get_tree alone does not tell where on the screen it appears. '
            + 'The size of gameViewport is also returned, so you can match the picture of viewport_capture(view="game") with the coordinates. ',
        inputSchema: { id: NodeIdSchema.optional().describe('All Canvases if omitted') },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id }) => Safely(async () => TextResult(await bus.Query({
        t: 'ui.inspect', ...(id === undefined ? {} : { id }),
    }))));
}


export function RegisterWorldCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const { run, writeAnnotations } = CreateCommandContext(bus, permission);

    server.registerTool('terrain_sculpt', {
        description: 'Sculpts the terrain height with a brush. It goes through the same brush kernel as the Terrain Tool that people use, so '
            + 'specifying the same radius / strength gives the same result as manual work. '
            + 'position is in world coordinates and affects all Terrains overlapping the brush range at once (no step is left at the boundary). '
            + 'iterations corresponds to the number of times the mouse is held down; smooth and flatten do not converge in one pass, so '
            + 'specify about 10 to 30 (throwing the same request many times pollutes the Undo history). '
            + 'If targetHeight of flatten is omitted, the current height at the brush center is the reference (same meaning as \'the height first clicked\' of the interactive tool). '
            + 'noise adds fBm noise (noiseScale / noiseOctaves / seed), thermalErosion collapses slopes steeper than the angle of repose talus [degrees], '
            + 'hydraulicErosion carves with droplets water droplets and carries material to low places (deterministic by seed and iteration number), and terrace snaps to steps of terraceStep [m]. '
            + 'After sculpting, the NavMesh keeps its old shape, so be sure to run navmesh_bake. '
            + 'The result can be confirmed numerically with terrain_sample. The whole operation is reverted with a single Undo.',
        inputSchema: {
            position: Vec3Schema.describe('Brush center (world coordinates)'),
            op: TerrainSculptOpSchema.default('raise'),
            radius: z.number().finite().gt(0).max(500).default(5).describe('Brush radius [m]'),
            strength: z.number().finite().gt(0).max(1).default(0.05).describe('Maximum amount of change per pass'),
            falloff: z.enum(['linear', 'smooth', 'gaussian']).default('smooth'),
            iterations: z.number().int().min(1).max(64).default(1).describe('Number of times the brush is applied'),
            targetHeight: z.number().finite().optional().describe('Reference height of flatten (world Y)'),
            id: NodeIdSchema.optional().describe('When limiting to a specific Terrain only'),
            noiseScale: z.number().finite().gt(0).max(1000).optional().describe('noise: period of the coarsest octave [m] (default 8)'),
            noiseOctaves: z.number().int().min(1).max(8).optional().describe('noise: number of octaves (default 4)'),
            seed: z.number().int().min(0).max(4294967295).optional().describe('Random seed of noise / hydraulicErosion (default 1)'),
            terraceStep: z.number().finite().gt(0).max(1000).optional().describe('terrace: step height [m] (default 2)'),
            terraceSharpness: z.number().finite().min(0).max(1).optional().describe('terrace: 0 = no change, 1 = vertical steps (default 0.5)'),
            talus: z.number().finite().gt(0).lt(90).optional().describe('thermalErosion: angle of repose [degrees] (default 35)'),
            droplets: z.number().int().min(1).max(4096).optional().describe('hydraulicErosion: number of droplets dropped per pass (default 48)'),
        },
        annotations: writeAnnotations,
    }, ({ position, op, radius, strength, falloff, iterations, targetHeight, id,
        noiseScale, noiseOctaves, seed, terraceStep, terraceSharpness, talus, droplets }) => run({
            t: 'terrain.sculpt', position, op, radius, strength, falloff, iterations,
            ...(targetHeight === undefined ? {} : { targetHeight }),
            ...(id === undefined ? {} : { id }),
            ...(noiseScale === undefined ? {} : { noiseScale }),
            ...(noiseOctaves === undefined ? {} : { noiseOctaves }),
            ...(seed === undefined ? {} : { seed }),
            ...(terraceStep === undefined ? {} : { terraceStep }),
            ...(terraceSharpness === undefined ? {} : { terraceSharpness }),
            ...(talus === undefined ? {} : { talus }),
            ...(droplets === undefined ? {} : { droplets }),
        }));

    server.registerTool('terrain_paint', {
        description: 'Paints the terrain splat (the numbers and weights of the top 4 layers per vertex) with a brush. '
            + 'The integer sum of the weights is always kept at 255, so increasing one layer decreases the others while keeping their ratios, and the 5th and later layers are discarded. '
            + 'layer is 0 to layerCount-1 (check layerCount with terrain_inspect). Out of range is an error. '
            + 'Before painting, check layers[].material with terrain_inspect; painting an empty layer does not change the look '
            + '(in that case assign a .mat with terrain_set_layer_material).',
        inputSchema: {
            position: Vec3Schema.describe('Brush center (world coordinates)'),
            layer: z.number().int().min(0).max(254).describe('Layer index to paint (0 to layerCount-1)'),
            radius: z.number().finite().gt(0).max(500).default(5),
            strength: z.number().finite().gt(0).max(1).default(0.5),
            falloff: z.enum(['linear', 'smooth', 'gaussian']).default('smooth'),
            iterations: z.number().int().min(1).max(64).default(1),
            id: NodeIdSchema.optional(),
        },
        annotations: writeAnnotations,
    }, ({ position, layer, radius, strength, falloff, iterations, id }) => run({
        t: 'terrain.paint', position, layer, radius, strength, falloff, iterations,
        ...(id === undefined ? {} : { id }),
    }));

    server.registerTool('terrain_set_layer_material', {
        description: 'Assigns a .mat to a Terrain layer (an empty string clears it). If layer == layerCount, a layer is added at the end '
            + ' (Undo removes the added layer). '
            + 'Painting with terrain_paint while the layer is empty does not change the look, so decide the contents here before painting.',
        inputSchema: {
            id: NodeIdSchema,
            layer: z.number().int().min(0).max(254).describe('0 to layerCount (add with layerCount)'),
            material: z.string().max(512).describe('.mat path relative to projectRoot (an empty string clears it)'),
        },
        annotations: writeAnnotations,
    }, ({ id, layer, material }) => run({ t: 'terrain.setLayerMaterial', id, layer, material }));

    server.registerTool('terrain_ramp', {
        description: 'Makes a slope inclined at a constant gradient from the start point to the end point. start / end are world coordinates, and y is the height at each end of the slope. '
            + 'Within radius of the line segment, the terrain is pulled to the slope height with falloff, and with strength=1 it matches the slope on the segment. '
            + 'It completes in one pass, so there is no iterations. It affects all overlapping Terrains at once and is reverted with a single Undo. '
            + 'After creating, run navmesh_bake and check the heights at both ends and the midpoint with terrain_sample.',
        inputSchema: {
            start: Vec3Schema.describe('Start point of the slope (world coordinates, y is the height)'),
            end: Vec3Schema.describe('End point of the slope (world coordinates, y is the height)'),
            radius: z.number().finite().gt(0).max(500).default(3).describe('Half width of the slope [m]'),
            strength: z.number().finite().gt(0).max(1).default(1),
            falloff: z.enum(['linear', 'smooth', 'gaussian']).default('smooth'),
            id: NodeIdSchema.optional().describe('When limiting to a specific Terrain only'),
        },
        annotations: writeAnnotations,
    }, ({ start, end, radius, strength, falloff, id }) => run({
        t: 'terrain.ramp', start, end, radius, strength, falloff,
        ...(id === undefined ? {} : { id }),
    }));

    server.registerTool('terrain_hole', {
        description: 'Opens holes in the terrain (erase=true closes them). Cells whose center falls inside the brush circle are targeted, and '
            + 'a hole cell produces no triangles for rendering, physics or the NavMesh (for cave entrances etc.). '
            + 'If no cell changes, it is a NO_CHANGE error. After opening, run navmesh_bake. '
            + 'Confirm with hole of terrain_sample and holeCount of terrain_inspect. It is reverted with a single Undo.',
        inputSchema: {
            position: Vec3Schema.describe('Brush center (world coordinates)'),
            radius: z.number().finite().gt(0).max(500).default(2).describe('Brush radius [m]'),
            erase: z.boolean().default(false).describe('true closes the holes'),
            id: NodeIdSchema.optional().describe('When limiting to a specific Terrain only'),
        },
        annotations: writeAnnotations,
    }, ({ position, radius, erase, id }) => run({
        t: 'terrain.hole', position, radius, erase,
        ...(id === undefined ? {} : { id }),
    }));

    server.registerTool('navmesh_bake', {
        description: 'Requests a re-bake of NavMesh Surfaces. If id is omitted, all enabled Surfaces are targeted. '
            + 'Be sure to run it after terrain_sculpt or adding / removing colliders; if you draw a path on a stale NavMesh, '
            + 'a path that goes through walls is returned, and that path is also used at runtime. '
            + 'The bake runs on a background thread, so it does not complete immediately. Confirm bakeState=done with navmesh_get_state.',
        inputSchema: { id: NodeIdSchema.optional() },
        annotations: writeAnnotations,
    }, ({ id }) => run({ t: 'navmesh.bake', ...(id === undefined ? {} : { id }) }));

    server.registerTool('audio_control', {
        description: 'Plays / stops / pauses / resumes an AudioSource. It is executed by the AudioSystem on the next frame, and '
            + 'the result is confirmed with runtime.playing of audio_inspect. Undo performs the opposite operation.',
        inputSchema: { id: NodeIdSchema, action: z.enum(['play', 'stop', 'pause', 'resume']) },
        annotations: writeAnnotations,
    }, ({ id, action }) => run({ t: 'audio.control', id, action }));
}
