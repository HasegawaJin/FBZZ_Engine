/// @file    AnimationTools.ts
/// @brief   Animator・Layer・AvatarMask の MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { NodeIdSchema } from '../editorContracts.js';
import { NameSchema, TextResult, Safely, CreateCommandContext } from './ToolSupport.js';

/// @note ステート/遷移/Motion 編集の対象グラフを選ぶ。省略で Base Layer。
/// @note 上半身レイヤーに独自の遷移グラフを組むには、既存の編集ツールが
/// @note      「どのレイヤーのグラフか」を受け取れる必要がある。
const LayerOptionSchema = z.string().min(1).max(128).optional()
    .describe('Target layer name. Defaults to the Base Layer. Specify it to edit the own state machine of a layer created with animation_add_layer');

export function RegisterAnimationQueryTools(server: McpServer, bus: EditorBus): void {
    server.registerTool('animation_get_state', {
        description: 'Gets whether the Animator is playing / stopped, the clip, the time in seconds and normalized, the transition state, and the list of loaded clips.',
        inputSchema: { id: NodeIdSchema },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id }) => Safely(async () => TextResult(await bus.Query({ t: 'animation.state', id }))));

    server.registerTool('animation_get_graph', {
        description: 'Gets the structure of the Animator state machine (states / transitions / parameters, BlendTree driving parameters, anyState transitions, transition conditions) together with the live parameter values and the current state. layers always includes the layer list (weight / mode / maskPath / current state / Slot state) and baseLayerMaskPath, so this one tool also covers checking the configuration of an upper-body layer. The layer argument lets you look into the own state machine of that layer.',
        inputSchema: {
            id: NodeIdSchema,
            layer: z.string().min(1).max(128).optional()
                .describe('Layer name. If specified, returns the own state machine of that layer. Defaults to the Base Layer'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id, layer }) => Safely(async () => TextResult(await bus.Query({
        t: 'animation.graph', id, ...(layer === undefined ? {} : { layer }),
    }))));

    server.registerTool('animation_get_blend_tree', {
        description: 'Drills into the BlendTree configuration of the specified state and returns the driving parameters and their live values, the source / clip / threshold (1D) or posX / posY (2D) / speed / IK of each Motion, and the runtime Weight of the latest frame. A Clip state or a missing state is an error.',
        inputSchema: {
            id: NodeIdSchema,
            state: z.string().min(1).max(128).describe('BlendTree state name returned by animation_get_graph'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id, state }) => Safely(async () => TextResult(await bus.Query({ t: 'animation.blendTree', id, state }))));

    server.registerTool('animation_get_pose', {
        description: 'Gets the Skeleton pose evaluated in the latest frame as node names, parent indices, bone indices and 4x4 global matrices.',
        inputSchema: { id: NodeIdSchema, limit: z.number().int().min(1).max(512).default(128) },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ id, limit }) => Safely(async () => TextResult(await bus.Query({ t: 'animation.pose', id, limit }))));
}


export function RegisterAnimationCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    // BlendTree ステートを追加する際の駆動パラメーターと座標系スキーマ (add/set 共通)。
    const StateModeSchema = z.enum(['clip', 'blendTree1D', 'blendTree2D']);
    // Animator のレイヤー名はレイヤー編集と Slot の操作で共通に使う。
    // 上半身だけ・下半身だけといった部分制御はレイヤーが入口になる。
    // レイヤーを作る → マスクを割り当てる → そのレイヤーにステートを足す、の順で使う。
    const LayerNameSchema = z.string().min(1).max(128);

    const { dryRun, run, writeAnnotations } = CreateCommandContext(bus, permission);

    server.registerTool('animation_control', {
        description: 'Plays an Animator clip / state, pauses, stops, and seeks to a position in seconds or frames.',
        inputSchema: {
            id: NodeIdSchema,
            action: z.enum(['play', 'pause', 'stop', 'seek']),
            clipName: z.string().min(1).max(128).optional(),
            clipIndex: z.number().int().nonnegative().optional(),
            state: z.string().min(1).max(128).optional(),
            time: z.number().finite().nonnegative().optional(),
            frame: z.number().finite().nonnegative().optional(),
        },
        annotations: writeAnnotations,
    }, ({ id, action, clipName, clipIndex, state, time, frame }) => run({
        t: 'animation.control', id, action,
        ...(clipName === undefined ? {} : { clipName }),
        ...(clipIndex === undefined ? {} : { clipIndex }),
        ...(state === undefined ? {} : { state }),
        ...(time === undefined ? {} : { time }),
        ...(frame === undefined ? {} : { frame }),
    }));

    server.registerTool('animation_set_parameter', {
        description: 'Sets an Animator parameter by name to drive transitions and BlendTrees. The value type follows the declared type (float/int = number, bool = boolean, trigger = boolean to fire/reset, fires if omitted). Check names and types with animation_get_graph.',
        inputSchema: {
            id: NodeIdSchema,
            name: z.string().min(1).max(128).describe('Parameter name returned by animation_get_graph'),
            value: z.union([z.number().finite(), z.boolean()]).optional()
                .describe('Number for float/int, boolean for bool/trigger. A trigger fires if omitted'),
        },
        annotations: writeAnnotations,
    }, ({ id, name, value }) => run({
        t: 'animation.setParameter', id, name,
        ...(value === undefined ? {} : { value }),
    }));

    server.registerTool('animation_add_transition', {
        description: dryRun
            ? 'Validates the input for adding an Animator transition.'
            : 'Adds an undoable transition between Animator states (or from Any State to a state). Omitting from makes an Any State transition. It is an error if the transition already exists. After adding, attach conditions with animation_set_condition.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            from: z.string().min(1).max(128).optional().describe('Source state name. If omitted, an Any State transition'),
            to: z.string().min(1).max(128).describe('Destination state name'),
            hasExitTime: z.boolean().optional(),
            exitTime: z.number().finite().min(0).max(1).optional().describe('0..1 normalized playback position'),
            fixedDuration: z.boolean().optional().describe('true = seconds, false = ratio of the source Length'),
            transitionDuration: z.number().finite().min(0).max(60).optional(),
        },
        annotations: writeAnnotations,
    }, ({ id, from, to, hasExitTime, exitTime, fixedDuration, transitionDuration, layer }) => run({
        t: 'animation.addTransition', id, ...(layer === undefined ? {} : { layer }), to,
        ...(from === undefined ? {} : { from }),
        ...(hasExitTime === undefined ? {} : { hasExitTime }),
        ...(exitTime === undefined ? {} : { exitTime }),
        ...(fixedDuration === undefined ? {} : { fixedDuration }),
        ...(transitionDuration === undefined ? {} : { transitionDuration }),
    }));

    server.registerTool('animation_set_condition', {
        description: dryRun
            ? 'Validates the input for editing an Animator transition condition.'
            : 'Edits the firing conditions of the specified transition in an undoable way. action=add/update/remove/clear. add/update require parameter and op (and threshold unless true/false), and update/remove require conditionIndex. transitionIndex is the order in states[].transitions or anyStateTransitions of animation_get_graph.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            from: z.string().min(1).max(128).optional().describe('Source state name. If omitted, an Any State transition'),
            transitionIndex: z.number().int().nonnegative().describe('Index within the transition list of the target source'),
            action: z.enum(['add', 'update', 'remove', 'clear']),
            parameter: z.string().min(1).max(128).optional().describe('Required for add/update. Existing parameter name'),
            op: z.enum(['greater', 'less', 'equal', 'notEqual', 'true', 'false']).optional().describe('Required for add/update'),
            threshold: z.number().finite().optional().describe('Threshold for Float/Int comparison. Ignored for true/false'),
            conditionIndex: z.number().int().nonnegative().optional().describe('Required for update/remove'),
        },
        annotations: writeAnnotations,
    }, ({ id, from, transitionIndex, action, parameter, op, threshold, conditionIndex, layer }) => run({
        t: 'animation.setCondition', id, ...(layer === undefined ? {} : { layer }), transitionIndex, action,
        ...(from === undefined ? {} : { from }),
        ...(parameter === undefined ? {} : { parameter }),
        ...(op === undefined ? {} : { op }),
        ...(threshold === undefined ? {} : { threshold }),
        ...(conditionIndex === undefined ? {} : { conditionIndex }),
    }));

    server.registerTool('animation_add_state', {
        description: dryRun
            ? 'Validates the input for adding an Animator state.'
            : 'Adds an undoable state to the Animator. If mode is omitted, clip. The first state, or one with setAsDefault, becomes the default state. For a BlendTree specify the driving parameters with blendParameter (1D) or blendParameterX/Y (2D), and add Motions with animation_add_motion.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            name: NameSchema.describe('New state name. Must not duplicate an existing one'),
            mode: StateModeSchema.optional(),
            sourcePath: z.string().min(1).max(512).optional().describe('Animation source for clip mode'),
            clipName: z.string().min(1).max(128).optional(),
            clipIndex: z.number().int().nonnegative().optional(),
            speed: z.number().finite().optional(),
            loop: z.boolean().optional(),
            ikWeight: z.number().finite().min(0).max(1).optional(),
            blendParameter: z.string().min(1).max(128).optional().describe('BlendTree1D driving parameter'),
            blendParameterX: z.string().min(1).max(128).optional().describe('BlendTree2D X-axis parameter'),
            blendParameterY: z.string().min(1).max(128).optional().describe('BlendTree2D Y-axis parameter'),
            setAsDefault: z.boolean().optional(),
        },
        annotations: writeAnnotations,
    }, ({ id, name, mode, sourcePath, clipName, clipIndex, speed, loop, ikWeight,
        blendParameter, blendParameterX, blendParameterY, setAsDefault, layer }) => run({
            t: 'animation.addState', id, ...(layer === undefined ? {} : { layer }), name,
            ...(mode === undefined ? {} : { mode }),
            ...(sourcePath === undefined ? {} : { sourcePath }),
            ...(clipName === undefined ? {} : { clipName }),
            ...(clipIndex === undefined ? {} : { clipIndex }),
            ...(speed === undefined ? {} : { speed }),
            ...(loop === undefined ? {} : { loop }),
            ...(ikWeight === undefined ? {} : { ikWeight }),
            ...(blendParameter === undefined ? {} : { blendParameter }),
            ...(blendParameterX === undefined ? {} : { blendParameterX }),
            ...(blendParameterY === undefined ? {} : { blendParameterY }),
            ...(setAsDefault === undefined ? {} : { setAsDefault }),
        }));

    server.registerTool('animation_set_state', {
        description: dryRun
            ? 'Validates the input for updating an Animator state.'
            : 'Updates properties of an existing state in an undoable way. Specify the target with state, and rename with name (all transition references and defaultState follow). mode / clip / speed / loop / ikWeight / BlendTree driving parameters / blend2DType / setAsDefault can be partially updated.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            state: z.string().min(1).max(128).describe('Current name of the state to update'),
            name: z.string().min(1).max(128).optional().describe('New name (rename; references follow)'),
            mode: StateModeSchema.optional(),
            sourcePath: z.string().min(1).max(512).optional(),
            clipName: z.string().min(1).max(128).optional(),
            clipIndex: z.number().int().nonnegative().optional(),
            speed: z.number().finite().optional(),
            loop: z.boolean().optional(),
            ikWeight: z.number().finite().min(0).max(1).optional(),
            blendParameter: z.string().min(1).max(128).optional(),
            blendParameterX: z.string().min(1).max(128).optional(),
            blendParameterY: z.string().min(1).max(128).optional(),
            blend2DType: z.enum(['simpleDirectional', 'freeformCartesian']).optional(),
            setAsDefault: z.boolean().optional(),
        },
        annotations: writeAnnotations,
    }, ({ id, state, name, mode, sourcePath, clipName, clipIndex, speed, loop, ikWeight,
        blendParameter, blendParameterX, blendParameterY, blend2DType, setAsDefault, layer }) => run({
            t: 'animation.setState', id, ...(layer === undefined ? {} : { layer }), state,
            ...(name === undefined ? {} : { name }),
            ...(mode === undefined ? {} : { mode }),
            ...(sourcePath === undefined ? {} : { sourcePath }),
            ...(clipName === undefined ? {} : { clipName }),
            ...(clipIndex === undefined ? {} : { clipIndex }),
            ...(speed === undefined ? {} : { speed }),
            ...(loop === undefined ? {} : { loop }),
            ...(ikWeight === undefined ? {} : { ikWeight }),
            ...(blendParameter === undefined ? {} : { blendParameter }),
            ...(blendParameterX === undefined ? {} : { blendParameterX }),
            ...(blendParameterY === undefined ? {} : { blendParameterY }),
            ...(blend2DType === undefined ? {} : { blend2DType }),
            ...(setAsDefault === undefined ? {} : { setAsDefault }),
        }));

    server.registerTool('animation_add_motion', {
        description: dryRun
            ? 'Validates the input for adding a BlendTree Motion.'
            : 'Adds an undoable Motion to the specified BlendTree state. 1D places it by threshold and 2D by pos X/Y. It is an error if the target is a Clip state. Check the configuration with animation_get_blend_tree.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            state: z.string().min(1).max(128).describe('BlendTree state name'),
            sourcePath: z.string().min(1).max(512).optional(),
            clipName: z.string().min(1).max(128).optional(),
            clipIndex: z.number().int().nonnegative().optional(),
            threshold: z.number().finite().optional().describe('Position in BlendTree1D'),
            posX: z.number().finite().optional().describe('X in BlendTree2D'),
            posY: z.number().finite().optional().describe('Y in BlendTree2D'),
            speed: z.number().finite().optional(),
            ikWeight: z.number().finite().min(0).max(1).optional(),
        },
        annotations: writeAnnotations,
    }, ({ id, state, sourcePath, clipName, clipIndex, threshold, posX, posY, speed, ikWeight, layer }) => run({
        t: 'animation.addMotion', id, ...(layer === undefined ? {} : { layer }), state,
        ...(sourcePath === undefined ? {} : { sourcePath }),
        ...(clipName === undefined ? {} : { clipName }),
        ...(clipIndex === undefined ? {} : { clipIndex }),
        ...(threshold === undefined ? {} : { threshold }),
        ...(posX === undefined ? {} : { posX }),
        ...(posY === undefined ? {} : { posY }),
        ...(speed === undefined ? {} : { speed }),
        ...(ikWeight === undefined ? {} : { ikWeight }),
    }));

    server.registerTool('animation_set_motion', {
        description: dryRun
            ? 'Validates the input for updating a BlendTree Motion.'
            : 'Updates, in an undoable way, the Motion of the specified BlendTree state given by motionIndex. motionIndex is the order of motions in animation_get_blend_tree.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            state: z.string().min(1).max(128),
            motionIndex: z.number().int().nonnegative().describe('Index within the motions list'),
            sourcePath: z.string().min(1).max(512).optional(),
            clipName: z.string().min(1).max(128).optional(),
            clipIndex: z.number().int().nonnegative().optional(),
            threshold: z.number().finite().optional(),
            posX: z.number().finite().optional(),
            posY: z.number().finite().optional(),
            speed: z.number().finite().optional(),
            ikWeight: z.number().finite().min(0).max(1).optional(),
        },
        annotations: writeAnnotations,
    }, ({ id, state, motionIndex, sourcePath, clipName, clipIndex, threshold, posX, posY, speed, ikWeight, layer }) => run({
        t: 'animation.setMotion', id, ...(layer === undefined ? {} : { layer }), state, motionIndex,
        ...(sourcePath === undefined ? {} : { sourcePath }),
        ...(clipName === undefined ? {} : { clipName }),
        ...(clipIndex === undefined ? {} : { clipIndex }),
        ...(threshold === undefined ? {} : { threshold }),
        ...(posX === undefined ? {} : { posX }),
        ...(posY === undefined ? {} : { posY }),
        ...(speed === undefined ? {} : { speed }),
        ...(ikWeight === undefined ? {} : { ikWeight }),
    }));

    // Animator の構造を削除する操作と、パラメーターを追加・削除する操作を登録する。
    server.registerTool('animation_remove_state', {
        description: dryRun
            ? 'Validates the input for removing an Animator state.'
            : 'Removes the specified state in an undoable way. Transitions to this state from other states / Any State are also removed, and if it was the defaultState it is reassigned to the first state.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            state: z.string().min(1).max(128).describe('Name of the state to remove'),
        },
        annotations: writeAnnotations,
    }, ({ id, state, layer }) => run({ t: 'animation.removeState', id, ...(layer === undefined ? {} : { layer }), state }));

    server.registerTool('animation_remove_transition', {
        description: dryRun
            ? 'Validates the input for removing an Animator transition.'
            : 'Removes the specified transition in an undoable way. from is the source state (Any State if omitted), and transitionIndex is the order in animation_get_graph.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            from: z.string().min(1).max(128).optional().describe('Source state name. If omitted, Any State'),
            transitionIndex: z.number().int().nonnegative().describe('Index within the transition list of the target source'),
        },
        annotations: writeAnnotations,
    }, ({ id, from, transitionIndex, layer }) => run({
        t: 'animation.removeTransition', id, ...(layer === undefined ? {} : { layer }), transitionIndex,
        ...(from === undefined ? {} : { from }),
    }));

    server.registerTool('animation_remove_motion', {
        description: dryRun
            ? 'Validates the input for removing a BlendTree Motion.'
            : 'Removes, in an undoable way, the Motion of the specified BlendTree state given by motionIndex. motionIndex is the order in animation_get_blend_tree.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerOptionSchema,
            state: z.string().min(1).max(128).describe('BlendTree state name'),
            motionIndex: z.number().int().nonnegative().describe('Index within the motions list'),
        },
        annotations: writeAnnotations,
    }, ({ id, state, motionIndex, layer }) => run({ t: 'animation.removeMotion', id, ...(layer === undefined ? {} : { layer }), state, motionIndex }));

    server.registerTool('animation_add_parameter', {
        description: dryRun
            ? 'Validates the input for adding an Animator parameter.'
            : 'Adds an Animator parameter in an undoable way. If type is omitted, float. Set the initial value with value (float/int = number, bool/trigger = boolean, default if omitted). After adding, it can be used in transition conditions with animation_set_condition.',
        inputSchema: {
            id: NodeIdSchema,
            name: NameSchema.describe('New parameter name. Must not duplicate an existing one'),
            type: z.enum(['float', 'int', 'bool', 'trigger']).optional(),
            value: z.union([z.number().finite(), z.boolean()]).optional().describe('Initial value'),
        },
        annotations: writeAnnotations,
    }, ({ id, name, type, value }) => run({
        t: 'animation.addParameter', id, name,
        ...(type === undefined ? {} : { type }),
        ...(value === undefined ? {} : { value }),
    }));

    server.registerTool('animation_remove_parameter', {
        description: dryRun
            ? 'Validates the input for removing an Animator parameter.'
            : 'Removes an Animator parameter by name in an undoable way. Transition conditions that reference this parameter remain (they just stop firing). Check the references with animation_get_graph.',
        inputSchema: {
            id: NodeIdSchema,
            name: z.string().min(1).max(128).describe('Name of the parameter to remove'),
        },
        annotations: writeAnnotations,
    }, ({ id, name }) => run({ t: 'animation.removeParameter', id, name }));

    server.registerTool('avatar_mask_get', {
        description: 'Returns the contents of a .mask asset (Avatar Mask). You get defaultInclude and the list of weight / includeChildren / blendDepth per bone. Use it to check before assigning to maskPath with animation_set_layer.',
        inputSchema: {
            path: z.string().min(1).max(512).describe('Path of the .mask asset (e.g. Assets/Animation/UpperBody.mask)'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path }) => Safely(async () => TextResult(await bus.Query({ t: 'avatarMask.get', path }))));

    server.registerTool('avatar_mask_write', {
        description: dryRun
            ? 'Validates the input for editing an Avatar Mask.'
            : 'Creates and edits a .mask asset. action=create/setBone/removeBone/clear/setDefaultInclude. For an upper-body layer the basic form is \'defaultInclude=false + setBone Spine with weight 1 / blendDepth 3\'. blendDepth is how many levels below that bone the weight ramps up, which prevents the pose from breaking at the waist seam. Not undoable (writes directly to the asset file).',
        inputSchema: {
            path: z.string().min(1).max(512).describe('Path of the .mask asset'),
            action: z.enum(['create', 'setBone', 'removeBone', 'clear', 'setDefaultInclude'])
                .describe('create = new / setBone = add or update a bone / removeBone = remove / clear = remove all / setDefaultInclude = switch the default'),
            name: z.string().min(1).max(128).optional().describe('Display name for create'),
            overwrite: z.boolean().optional().describe('Overwrite an existing one with create'),
            defaultInclude: z.boolean().optional()
                .describe('false = bones not in the list are disabled (use for enabling only the upper body) / true = bones not in the list are enabled (use for excluding only the fingers)'),
            skeletonSourcePath: z.string().min(1).max(512).optional().describe('.fbx of the reference skeleton'),
            bone: z.string().min(1).max(256).optional()
                .describe('Target of setBone/removeBone. A bone name ("Spine1") or a path ("Hips/Spine/Spine1")'),
            weight: z.number().finite().min(0).max(1).optional().describe('Weight 0..1 for setBone'),
            includeChildren: z.boolean().optional().describe('Whether setBone also applies to descendants'),
            blendDepth: z.number().int().min(0).max(8).optional()
                .describe('0 = uniform for the whole subtree. 1 or more ramps the weight up in steps from this bone downward'),
        },
        annotations: writeAnnotations,
    }, ({ path, action, name, overwrite, defaultInclude, skeletonSourcePath,
        bone, weight, includeChildren, blendDepth }) => run({
            t: 'avatarMask.write', path, action,
            ...(name === undefined ? {} : { name }),
            ...(overwrite === undefined ? {} : { overwrite }),
            ...(defaultInclude === undefined ? {} : { defaultInclude }),
            ...(skeletonSourcePath === undefined ? {} : { skeletonSourcePath }),
            ...(bone === undefined ? {} : { bone }),
            ...(weight === undefined ? {} : { weight }),
            ...(includeChildren === undefined ? {} : { includeChildren }),
            ...(blendDepth === undefined ? {} : { blendDepth }),
        }));

    server.registerTool('animation_add_layer', {
        description: dryRun
            ? 'Validates the input for adding an Animator layer.'
            : 'Adds an undoable layer to the Animator. Partial upper / lower body control starts here. Specifying a .mask asset in maskPath makes it affect only those bones. mode=additive makes it an additive layer. After adding, pass layer to animation_add_state to build a state machine dedicated to the layer.',
        inputSchema: {
            id: NodeIdSchema,
            name: NameSchema.describe('New layer name. Must not duplicate an existing one'),
            weight: z.number().finite().min(0).max(1).optional().describe('Layer application amount 0..1'),
            mode: z.enum(['override', 'additive']).optional().describe('override if omitted'),
            enabled: z.boolean().optional(),
            maskPath: z.string().min(1).max(512).optional().describe('Path of the .mask asset. Whole body if omitted'),
            stateName: z.string().min(1).max(128).optional()
                .describe('Name of the shared state to play when the layer does not use its own state machine'),
            additiveSourcePath: z.string().min(1).max(512).optional()
                .describe('Animation source that provides the reference pose for mode=additive'),
            additiveClipName: z.string().min(1).max(128).optional(),
            additiveTime: z.number().finite().min(0).optional().describe('Position of the reference pose in seconds'),
        },
        annotations: writeAnnotations,
    }, ({ id, name, weight, mode, enabled, maskPath, stateName,
        additiveSourcePath, additiveClipName, additiveTime }) => run({
            t: 'animation.addLayer', id, name,
            ...(weight === undefined ? {} : { weight }),
            ...(mode === undefined ? {} : { mode }),
            ...(enabled === undefined ? {} : { enabled }),
            ...(maskPath === undefined ? {} : { maskPath }),
            ...(stateName === undefined ? {} : { stateName }),
            ...(additiveSourcePath === undefined ? {} : { additiveSourcePath }),
            ...(additiveClipName === undefined ? {} : { additiveClipName }),
            ...(additiveTime === undefined ? {} : { additiveTime }),
        }));

    server.registerTool('animation_set_layer', {
        description: dryRun
            ? 'Validates the input for updating an Animator layer.'
            : 'Partially updates properties of an existing Animator layer in an undoable way. Specify the target with layer, and rename with name. weight / mode / enabled / maskPath / stateName / defaultStateName / the additive reference pose can be changed individually. Use it to swap the mask of an upper-body layer or adjust the fade-in amount.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerNameSchema.describe('Current name of the layer to update'),
            name: z.string().min(1).max(128).optional().describe('New name (rename)'),
            weight: z.number().finite().min(0).max(1).optional(),
            mode: z.enum(['override', 'additive']).optional(),
            enabled: z.boolean().optional(),
            maskPath: z.string().max(512).optional().describe('Path of the .mask asset. An empty string removes the mask'),
            stateName: z.string().max(128).optional(),
            defaultStateName: z.string().max(128).optional()
                .describe('Initial state of the layer\'s own state machine'),
            additiveSourcePath: z.string().max(512).optional(),
            additiveClipName: z.string().max(128).optional(),
            additiveTime: z.number().finite().min(0).optional(),
        },
        annotations: writeAnnotations,
    }, ({ id, layer, name, weight, mode, enabled, maskPath, stateName, defaultStateName,
        additiveSourcePath, additiveClipName, additiveTime }) => run({
            t: 'animation.setLayer', id, layer,
            ...(name === undefined ? {} : { name }),
            ...(weight === undefined ? {} : { weight }),
            ...(mode === undefined ? {} : { mode }),
            ...(enabled === undefined ? {} : { enabled }),
            ...(maskPath === undefined ? {} : { maskPath }),
            ...(stateName === undefined ? {} : { stateName }),
            ...(defaultStateName === undefined ? {} : { defaultStateName }),
            ...(additiveSourcePath === undefined ? {} : { additiveSourcePath }),
            ...(additiveClipName === undefined ? {} : { additiveClipName }),
            ...(additiveTime === undefined ? {} : { additiveTime }),
        }));

    server.registerTool('animation_remove_layer', {
        description: dryRun
            ? 'Validates the input for removing an Animator layer.'
            : 'Removes an Animator layer by name in an undoable way. The state machine and mask reference of that layer are removed together.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerNameSchema.describe('Name of the layer to remove'),
        },
        annotations: writeAnnotations,
    }, ({ id, layer }) => run({ t: 'animation.removeLayer', id, layer }));

    server.registerTool('animation_play_slot', {
        description: dryRun
            ? 'Validates the input for Slot playback.'
            : 'Interrupts the specified layer with a one-shot clip. For example, you can insert an attack motion on the upper body only while the lower-body locomotion keeps running. At the end of the clip it fades out automatically and returns to the original state machine output.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerNameSchema.describe('Name of the layer to interrupt'),
            sourcePath: z.string().min(1).max(512).optional().describe('Animation source'),
            clipName: z.string().min(1).max(128).optional(),
            fadeIn: z.number().finite().min(0).optional().describe('Fade-in seconds (default 0.15)'),
            fadeOut: z.number().finite().min(0).optional().describe('Fade-out seconds at the end (default 0.15)'),
            speed: z.number().finite().optional(),
            loop: z.boolean().optional().describe('If true, loops until an explicit stop'),
        },
        annotations: writeAnnotations,
    }, ({ id, layer, sourcePath, clipName, fadeIn, fadeOut, speed, loop }) => run({
        t: 'animation.playSlot', id, layer,
        ...(sourcePath === undefined ? {} : { sourcePath }),
        ...(clipName === undefined ? {} : { clipName }),
        ...(fadeIn === undefined ? {} : { fadeIn }),
        ...(fadeOut === undefined ? {} : { fadeOut }),
        ...(speed === undefined ? {} : { speed }),
        ...(loop === undefined ? {} : { loop }),
    }));

    server.registerTool('animation_stop_slot', {
        description: dryRun
            ? 'Validates the input for stopping a Slot.'
            : 'Fades out the Slot playing on the specified layer. Use it to stop a Slot that was played with loop.',
        inputSchema: {
            id: NodeIdSchema,
            layer: LayerNameSchema.describe('Target layer name'),
            fadeOut: z.number().finite().min(0).optional().describe('If omitted, the value specified at Play time'),
        },
        annotations: writeAnnotations,
    }, ({ id, layer, fadeOut }) => run({
        t: 'animation.stopSlot', id, layer,
        ...(fadeOut === undefined ? {} : { fadeOut }),
    }));
}
