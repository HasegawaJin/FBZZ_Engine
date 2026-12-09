/// @file    FluidTools.ts
/// @brief   流体レシピ・プレビュー・ベイクの MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { FluidEffectNameSchema, FluidFieldsSchema, FluidOperatorIndexSchema, FluidOperatorListSchema, FluidOperatorTypeSchema, FluidJobIdSchema, FluidJobStatusResultSchema, FluidPathSchema, FluidPresetSchema } from '../editorContracts.js';
import { TextResult, Safely, CreateCommandContext } from './ToolSupport.js';

/// @note 識別子は MakeFluidPreset の enum 名。括弧内は Editor の Preset メニューの表示名 (FluidPresetName)。
const FluidPresetDescription = 'Preset name. Smoke(Smoke Puff) / Fire(Fire (loop)) / Explosion / Steam(Steam (loop)) / '
    + 'DustBurst(Dust Burst) / Ink(Ink Swirl) / MagicWisp(Magic Wisp (loop)) / HeatHaze(Heat Haze (loop)) / '
    + 'WaterSplash(Water Splash) / WaterJet(Water Jet (loop)) / BloodBurst(Blood Burst) / LavaBlob(Lava Blob) / '
    + 'PlasmaBurst(Plasma Burst) / ArcHaze(Arc Haze (loop)). '
    + 'For the exact list see presets of fluid_schema. Smoke if omitted';

export function RegisterFluidQueryTools(server: McpServer, bus: EditorBus): void {
    // 流体レシピの編集項目とプレビューの取得手段を公開する。
    // 流体の見た目は数値からは予測できない (浮力を 2 倍にしても
    // 「2 倍上がる」とは限らない)。AI が自分で絵を見て直す反復が回らないと、
    // レシピを書けても狙った煙にはならない。
    server.registerTool('fluid_schema', {
        description: 'Returns the catalog of editable fields of a fluid recipe (.fluid) (types, ranges, enums), the fields per part kind (operators), '
            + 'the preset names, the bake modes (2d / 3d) and the limits (limits). '
            + 'Always read this first before creating a fluid effect; the fields of fluid_set are written with the names and nesting listed here. '
            + 'A recipe is a combination of \'parts\': emitters source (shapes sphere / box / cone / ring / texture, at most 16), forces force '
            + '(wind / attract / repulse / vortex / noise / drag, at most 8), and obstacles collider (sphere / box / plane, at most 8). '
            + 'As in operators.source.fields.cone, '
            + 'only the fields that take effect for that kind are listed per kind (other fields are also saved, but have no effect for that kind). '
            + 'A collider is a shape the fluid cannot enter, and plane is a surface through center whose normal is direction (everything on the back side is solid; walls and sloped floors). '
            + 'A moving collider pushes the fluid aside. The floor is not a collider and is held separately by gas.floor / liquid.floor. '
            + 'A source with shape="texture" emits in the shape of an image (text, logos, magic circles): put an image path relative to projectRoot in texture, '
            + 'and it pours more strongly where the image is white and opaque. If you put a Sprite reference (reference of sprite_list), only that frame is cut out. '
            + 'motion.key of a part (an array of {time, offset}, at most 8) moves the part over time. '
            + 'To change the color per emitter, set render.use_albedo_ramp=true, line up colors in render.albedo_ramp (a fixed 4-point array of {color: linear RGB, position}), '
            + 'and choose which color each source uses with its color_key (0 to 1). For gas the color is carried by the smoke and mixes, and liquid has a color per particle. '
            + 'Even in a 3d bake, loops (output.loop) and distortion (render.shading="distortion") can be baked, and all presets can be baked in 3d. '
            + 'bake.solver="gpu" can also be used for liquids (it is newer, and the more particles, the faster; if in doubt, bake with "cpu" to compare). '
            + 'Workflow: fluid_schema -> fluid_create_effect (or fluid_create) -> build parts with fluid_add_operator / fluid_set -> fluid_preview -> '
            + 'actually look at the image with fluid_job_status -> adjust with fluid_set -> repeat previews -> fluid_bake -> '
            + 'wait for done with fluid_job_status -> place the resulting .vfx with prefab_instantiate etc.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'fluid.schema' }))));

    server.registerTool('fluid_get', {
        description: 'Returns all current values of a .fluid recipe. The parts are the arrays recipe.source (emitters), recipe.force (forces) and recipe.collider (obstacles), and '
            + 'the order here is directly the "source.<index>" of fluid_set and the index of fluid_remove_operator. '
            + 'Enums are returned as numeric indices, but you may write label strings when writing. '
            + 'Use it to check the current values before writing with fluid_set, or to match the preview picture against the numbers. ',
        inputSchema: { path: FluidPathSchema.describe('.fluid path relative to projectRoot') },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path }) => Safely(async () => TextResult(await bus.Query({ t: 'fluid.get', path }))));

    server.registerTool('fluid_job_status', {
        description: 'Returns the progress of a job returned by fluid_preview / fluid_bake / fluid_create_effect. '
            + 'state goes queued -> running -> encoding -> done / failed / cancelled. Poll until it becomes done / failed / cancelled. '
            + 'If a preview is done an image is also returned, so always look at the picture before deciding the next fluid_set. '
            + 'When a bake becomes done, outputs (written textures etc.), materialPath and vfxPath are filled in. '
            + 'simulationSeconds / renderSeconds / outputSeconds, the slowest frame, and the 3D color / MV / 6-way output times let you find the bottleneck. '
            + 'fingerprint is the fingerprint of the produced picture, and if it equals the last one not a single pixel has changed (this prevents you from keep tweaking values that have no effect). '
            + 'solverUsed is the solver that actually solved ("gpu" / "cpu"), and fallbackReason is the reason it fell back to the CPU although the GPU was requested '
            + '(look here when the picture differs for the same recipe; if you do not want the fallback, use bake.solver="gpu"). '
            + 'The reason for failed is in message. Finished jobs can be retrieved for the latest 32.',
        inputSchema: {
            job: FluidJobIdSchema.describe('job in the response of fluid_preview / fluid_bake / fluid_create_effect'),
            includeImage: z.boolean().optional().describe('Default true. false omits the preview image (when you only want to see progress)'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ job, includeImage }) => Safely(async () => {
        const raw = FluidJobStatusResultSchema.parse(await bus.Query({
            t: 'fluid.jobStatus', job, ...(includeImage === undefined ? {} : { includeImage }),
        }));
        // base64 を text に残すと、同じ画像を文字列でも読ませて context を浪費する。
        const { image, ...status } = raw;
        const text = { type: 'text' as const, text: JSON.stringify(status, null, 2) };
        return {
            content: image === undefined
                ? [text]
                : [text, { type: 'image' as const, data: image.base64, mimeType: image.mimeType }],
            structuredContent: status,
        };
    }));
}


export function RegisterFluidCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const { run, writeAnnotations } = CreateCommandContext(bus, permission);

    // 流体の雛形を作る操作と、既存レシピを編集する操作を登録する。
    server.registerTool('fluid_create', {
        description: 'Creates one .fluid recipe from a preset (textures are not baked yet). '
            + 'An existing file is rejected by default (FLUID_EXISTS). '
            + 'If you want to create the recipe and the .mat / .vfx all at once, fluid_create_effect takes fewer steps. '
            + 'After creating, check the appearance with fluid_preview and then refine with fluid_set.',
        inputSchema: {
            path: FluidPathSchema.describe('Path of the .fluid to create, relative to projectRoot (e.g. Assets/VFX/Fluid/Smoke.fluid)'),
            preset: FluidPresetSchema.optional().describe(FluidPresetDescription),
            overwrite: z.boolean().optional().describe('Default false. true overwrites an existing .fluid'),
        },
        annotations: writeAnnotations,
    }, ({ path, preset, overwrite }) => run({
        t: 'fluid.create', path,
        ...(preset === undefined ? {} : { preset }),
        ...(overwrite === undefined ? {} : { overwrite }),
    }));

    server.registerTool('fluid_set', {
        description: 'Rewrites only part of a .fluid recipe. Pass fields with the same nesting as fluid_schema '
            + '(e.g. {"gas":{"buoyancy":2}} / {"bake":{"mode":"3d"}} / {"source.0.density":3} / {"force.1.type":"vortex"} / {"collider.0.shape":"plane"}). '
            + 'Parts are the arrays source (emitters), force (forces) and collider (obstacles); to fix just one, write it with an index such as "source.0.xxx". '
            + 'If you pass a whole array, the element count becomes its length (anything over the limits source 16 / force 8 / collider 8 / motion.key 8 is truncated and listed in clamped), '
            + 'and keys omitted inside an element keep their existing values. To only add, remove or reorder a part, fluid_add_operator / fluid_remove_operator / fluid_move_operator are safer. '
            + 'To move a part over time, pass [{"time":0,"offset":[0,0,0]},{"time":1,"offset":[0.5,0,0]}] to "source.0.motion.key" in ascending time. '
            + 'Enums (shape / type / shading / bake.mode, etc.) can be written as label strings (case-insensitive). '
            + 'The texture of a source with shape="texture" is an image path relative to projectRoot (e.g. "Assets/Textures/Logo.png") or '
            + 'a Sprite reference (reference of sprite_list; only that frame is cut out), and '
            + 'even if the image does not exist yet the write succeeds and "texture not found: ..." is listed in warnings of the response (outside projectRoot is BAD_PATH). '
            + 'A Sprite reference pointing to a nonexistent frame lists "sprite not found: ..." in warnings, and when baked it emits in the shape of a plate. '
            + 'Colors per emitter are written like {"render.use_albedo_ramp":true,"render.albedo_ramp":[{"color":[0.05,0.05,0.05],"position":0},'
            + '{"color":[0.3,0.3,0.3],"position":0.33},{"color":[0.6,0.35,0.1],"position":0.66},{"color":[0.9,0.5,0.1],"position":1}],'
            + '"source.1.color_key":1} (albedo_ramp is a fixed 4 points, linear RGB, ascending position; for just one point "render.albedo_ramp.2.color"). '
            + 'While use_albedo_ramp is false, color_key has no effect. '
            + 'changed in the response lists the items actually written. '
            + 'Already-baked textures do not change here. Check the appearance with fluid_preview, and re-bake with fluid_bake once it is settled. '
            + 'To bake as a volume, set bake.mode to "3d" and then run fluid_bake (loops and distortion can also be baked in 3d. '
            + 'bake.solver="gpu" is also valid for liquids).',
        inputSchema: {
            path: FluidPathSchema.describe('.fluid path relative to projectRoot'),
            fields: FluidFieldsSchema.describe('Partial recipe. Keys and types follow fields of fluid_schema'),
        },
        annotations: writeAnnotations,
    }, ({ path, fields }) => run({ t: 'fluid.set', path, fields }));

    // fluid_set で配列を渡すと «全要素を並べ直す» ことになり、
    // 触るつもりのない部品の値を書き写し間違えると黙って変わる。1 つだけ足す・消すなら他は触らない。
    server.registerTool('fluid_add_operator', {
        description: 'Adds one part to a .fluid recipe. list="source" is an emitter (gas pours density, temperature and fuel, liquid shoots particles), '
            + 'list="force" is a force acting on the flow, and list="collider" is an obstacle the fluid cannot enter (it pushes the fluid aside if moved). '
            + 'type is the shape for source (sphere / box / cone / ring / texture), the kind for force (wind / attract / repulse / vortex / noise / drag), and '
            + 'the shape for collider (sphere / box / plane). The fields that take effect for each kind are in operators.<list>.fields.<type> of fluid_schema. '
            + 'With fields you can pass the initial values of the new part in the same way as fluid_set (e.g. {"center":[0,-0.5,0],"size":[0.2,0.6,0.2]}). '
            + 'A texture emitter emits in the shape of an image: pass it like {"texture":"Assets/Textures/Logo.png","direction":[0,0,1]}, '
            + 'and it pours more strongly where the image is white and opaque (if the image does not exist it is only listed in warnings and the write still succeeds). '
            + 'With a Sprite reference (reference of sprite_list), only that frame is cut out. '
            + 'The color of a source is chosen from render.albedo_ramp by color_key (0 to 1) in fields (effective only when render.use_albedo_ramp=true. '
            + 'e.g. to add one ember-colored emitter inside the smoke, {"color_key":1}). '
            + 'The limits are source 16 / force 8 / collider 8, and when full it is OPERATOR_LIMIT. The response is {path, list, index, count, changed, warnings?}. Can be undone with Undo.',
        inputSchema: {
            path: FluidPathSchema.describe('.fluid path relative to projectRoot'),
            list: FluidOperatorListSchema.describe('"source" (emitter) / "force" (force) / "collider" (obstacle)'),
            type: FluidOperatorTypeSchema.optional().describe('Label of the shape / force kind. Default if omitted (sphere / wind / sphere)'),
            index: FluidOperatorIndexSchema.optional().describe('Insert position. The end if omitted'),
            fields: FluidFieldsSchema.optional().describe('Initial values of the new part (partial specification for one part)'),
        },
        annotations: writeAnnotations,
    }, ({ path, list, type, index, fields }) => run({
        t: 'fluid.addOperator', path, list,
        ...(type === undefined ? {} : { type }),
        ...(index === undefined ? {} : { index }),
        ...(fields === undefined ? {} : { fields }),
    }));

    server.registerTool('fluid_remove_operator', {
        description: 'Removes one part of a .fluid recipe. The indices of the following parts shift down by one. '
            + 'An out-of-range index is BAD_ARG. The response is {path, list, removed, count}. Can be undone with Undo.',
        inputSchema: {
            path: FluidPathSchema.describe('.fluid path relative to projectRoot'),
            list: FluidOperatorListSchema.describe('"source" (emitter) / "force" (force) / "collider" (obstacle)'),
            index: FluidOperatorIndexSchema.describe('Index of the part to remove (array order in recipe of fluid_get)'),
        },
        annotations: writeAnnotations,
    }, ({ path, list, index }) => run({ t: 'fluid.removeOperator', path, list, index }));

    server.registerTool('fluid_move_operator', {
        description: 'Changes the order of the parts of a .fluid recipe (takes out the part at from and inserts it at the position to). '
            + 'Emitters pour in order, so how overlapping emitters look may change. The response is {path, list, from, to}. Can be undone with Undo.',
        inputSchema: {
            path: FluidPathSchema.describe('.fluid path relative to projectRoot'),
            list: FluidOperatorListSchema.describe('"source" (emitter) / "force" (force) / "collider" (obstacle)'),
            from: FluidOperatorIndexSchema.describe('Current index of the part to move'),
            to: FluidOperatorIndexSchema.describe('Index after moving'),
        },
        annotations: writeAnnotations,
    }, ({ path, list, from, to }) => run({ t: 'fluid.moveOperator', path, list, from, to }));

    server.registerTool('fluid_preview', {
        description: 'Starts a job that simulates the .fluid on the spot and renders \'that frame\' as it would be baked into an image. No asset is written. '
            + 'Poll job of the response with fluid_job_status, and be sure to look at the returned image once it is done. '
            + '**The preview is solved through the same path as the bake, so the picture you see here is identical down to the pixel to the frame that fluid_bake produces.** '
            + 'frame is which frame of the bake (0 = first). With contactSheet=true all frames are laid out in one image in the atlas order, so '
            + 'you can see hits and misses along the time axis at once (no need to request the rise, peak and fade separately). '
            + 'variants=N lines up N variations with the seed shifted one by one; if you write the seed of a picture you like to seed with fluid_set, '
            + 'that picture can be baked the same any number of times (handle \'variation\' by choosing a seed, not by re-rolling random numbers). '
            + 'If fingerprint of the response equals the last one, not a single pixel changed (use this to judge that the changed value had no effect). '
            + 'While the same .fluid is being baked, it is rejected with FLUID_BUSY. '
            + 'In 3d (bake.mode="3d"), contactSheet / variants / seed cannot be used.',
        inputSchema: {
            path: FluidPathSchema.describe('.fluid path relative to projectRoot'),
            frame: z.number().int().min(0).max(1023).optional().describe('Which frame of the bake. Default 0'),
            time: z.number().finite().min(0).max(600).optional()
                .describe('Seconds after warmup. Used only when frame is omitted, and snaps to the nearest frame'),
            size: z.number().int().min(32).max(2048).optional()
                .describe('Length of one side of the output PNG [px]. Default 256. For contactSheet, one side of the whole sheet'),
            contactSheet: z.boolean().optional().describe('Lay out all frames (with different seeds if variants>1) in one image'),
            variants: z.number().int().min(1).max(16).optional().describe('Number of trials with the seed shifted by 1. Default 1'),
            seed: z.number().int().min(0).max(4294967295).optional()
                .describe('If non-zero, solve with this seed (the .fluid is not rewritten)'),
        },
        annotations: writeAnnotations,
    }, ({ path, frame, time, size, contactSheet, variants, seed }) => run({
        t: 'fluid.preview', path,
        ...(frame === undefined ? {} : { frame }),
        ...(time === undefined ? {} : { time }),
        ...(size === undefined ? {} : { size }),
        ...(contactSheet === undefined ? {} : { contactSheet }),
        ...(variants === undefined ? {} : { variants }),
        ...(seed === undefined ? {} : { seed }),
    }));

    server.registerTool('fluid_bake', {
        description: 'Starts a job that bakes the .fluid into a flipbook texture. It takes several seconds to tens of seconds, so it returns the job immediately '
            + '(waiting here would stop the whole Editor main thread). Poll with fluid_job_status until it becomes done / failed. '
            + 'It always creates a .mat of the same name next to the .fluid (Smoke.fluid -> Smoke.mat) / makes it follow the bake result. '
            + 'updateMaterial is accepted for compatibility with old clients, but the .mat is updated regardless of the value. '
            + 'The bake mode is decided by bake.mode of the recipe; to bake as a volume, first set {"bake":{"mode":"3d"}} with fluid_set. '
            + '**The baked outputs (textures and .mat) are not removed by Undo** (because they could overwrite existing assets of the same name). '
            + 'The outputs are always overwritten under the same names, so the target of the .mat does not shift even if you re-bake. '
            + 'With fingerprint of the response (fluid_job_status) you can check \'whether it is the same picture as last time\', and with solverUsed / fallbackReason '
            + '\'whether it was solved on the GPU or fell back to the CPU\'. '
            + 'Iterate with fluid_preview until the appearance is settled, and bake last.',
        inputSchema: {
            path: FluidPathSchema.describe('.fluid path relative to projectRoot'),
            updateMaterial: z.boolean().optional().describe('For compatibility. Even if specified, the adjacent .mat is created / updated regardless of the value'),
            seed: z.number().int().min(0).max(4294967295).optional()
                .describe('If non-zero, bake with this seed (the .fluid is not rewritten. 2d only)'),
        },
        annotations: writeAnnotations,
    }, ({ path, seed }) => run({
        t: 'fluid.bake', path,
        ...(seed === undefined ? {} : { seed }),
    }));

    server.registerTool('fluid_cancel', {
        description: 'Stops a waiting / running fluid job (preview or bake). '
            + 'If it has finished or is not found, cancelled=false. Stopping does not roll back outputs already partly written.',
        inputSchema: { job: FluidJobIdSchema },
        annotations: writeAnnotations,
    }, ({ job }) => run({ t: 'fluid.cancel', job }));

    server.registerTool('fluid_create_effect', {
        description: 'Builds a fluid effect in one call: creates <dir>/<name>.fluid, applies fields, '
            + 'and if bake=true (default) bakes it and writes the <name>.mat of the same name and a one-layer <name>.vfx that uses it. '
            + 'The bake is asynchronous, so poll job of the response with fluid_job_status until done, '
            + 'and place the resulting vfxPath into the scene with prefab_instantiate etc. '
            + 'To refine the appearance, create with bake=false, build parts with fluid_add_operator (adds emitters source / forces force / obstacles collider) and fluid_set, '
            + 'repeat fluid_preview -> fluid_set, and then run fluid_bake (baked outputs are not removed by Undo). '
            + 'To pass parts in fields, write arrays like {"source":[{"shape":"cone","direction":[0,1,0]}],"force":[{"type":"vortex"}],'
            + '"collider":[{"shape":"sphere","center":[0,0.2,0],"size":[0.2,0.2,0.2]}]} '
            + '(an array replaces the parts of the preset entirely. Limits source 16 / force 8 / collider 8), and enums may be label strings. '
            + 'A collider is an obstacle the fluid avoids (plane is a wall or sloped floor; the floor itself is gas.floor / liquid.floor), '
            + 'and a source with shape="texture" emits in the shape of texture (an image relative to projectRoot, or one frame via reference of sprite_list), '
            + 'pouring more strongly where it is white and opaque (if the image does not exist it is listed in warnings). '
            + 'To separate colors per emitter, put "render":{"use_albedo_ramp":true,"albedo_ramp":[4 points of {color, position}]} in fields, '
            + 'and give each source a color_key (0 to 1) (smoke colors mix when smoke mixes, and liquid has a color per particle). '
            + 'To bake as a volume use "bake":{"mode":"3d"} (loops and distortion can also be baked, and liquids can be solved with bake.solver="gpu").',
        inputSchema: {
            name: FluidEffectNameSchema.describe('Base of the file name (no extension). e.g. "CampfireSmoke"'),
            dir: z.string().min(1).max(1024).optional().describe('Output directory (relative to projectRoot). Default Assets/VFX/Fluid'),
            preset: FluidPresetSchema.optional().describe(FluidPresetDescription),
            fields: FluidFieldsSchema.optional().describe('Partial recipe applied on top of the preset (same form as fluid_set)'),
            bake: z.boolean().optional().describe('Default true. false creates only the recipe and postpones the bake, .mat and .vfx'),
        },
        annotations: writeAnnotations,
    }, ({ name, dir, preset, fields, bake }) => run({
        t: 'fluid.createEffect', name,
        ...(dir === undefined ? {} : { dir }),
        ...(preset === undefined ? {} : { preset }),
        ...(fields === undefined ? {} : { fields }),
        ...(bake === undefined ? {} : { bake }),
    }));
}
