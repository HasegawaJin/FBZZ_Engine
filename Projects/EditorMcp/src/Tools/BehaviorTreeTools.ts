/// @file    BehaviorTreeTools.ts
/// @brief   Behavior Tree の照会と編集を MCP へ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import type { PermissionMode } from '../config.js';
import { JsonValueSchema } from '../editorContracts.js';
import { TextResult, Safely, CreateCommandContext } from './ToolSupport.js';

export function RegisterBehaviorTreeQueryTools(server: McpServer, bus: EditorBus): void {
    server.registerTool('bt_inspect_tree', {
        description: 'Returns the tree structure, Blackboard and validation result of a .behaviortree. '
            + 'Nodes are returned ordered by parentId and order, so the array order is the priority as is. '
            + 'In a Selector, order is itself the \'priority of what to do\', so '
            + 'read it here instead of guessing from the shape of the tree alone.',
        inputSchema: { path: z.string().min(1).describe('.behaviortree relative to projectRoot') },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path }) => Safely(async () => TextResult(await bus.Query({ t: 'bt.tree', path }))));

    server.registerTool('bt_lint', {
        description: 'Returns configurations of a .behaviortree that \'can be saved but do not work as intended\'. '
            + 'valid=false is a fatal inconsistency that makes saving fail (0 or 2 roots, a cycle, too many children). '
            + 'Each issue comes with severity, and how to fix it as fix (the tool to call and its arguments) and '
            + 'autoFixable (whether bt_repair can fix it). '
            + 'For items with caution, check what the fix would lose before executing it. '
            + 'The most important is no-lower-priority-abort, the state where the condition guarding a high-priority branch of a Selector '
            + 'has no lowerPriority abort (the AI would not react to an enemy spotted during a patrol until it arrives). '
            + 'compileWarnings are things that pass both saving and Validate but have no effect at runtime '
            + '(such as Blackboard keys that could not be resolved), a layer that static checks alone cannot see.',
        inputSchema: { path: z.string().min(1) },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path }) => Safely(async () => TextResult(await bus.Query({ t: 'bt.lint', path }))));

    server.registerTool('bt_guide', {
        description: 'Returns the authoring conventions to read before building a Behavior Tree, '
            + 'representative skeletons (Guard / Chaser / Turret), the child count limit of every node type, and '
            + 'a list of whether abortMode can be attached. '
            + 'Be sure to read it before building a tree. In particular, without abortMode=lowerPriority '
            + 'the AI does not react to an enemy spotted during a patrol until it arrives.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'bt.guide' }))));

    server.registerTool('bt_schema', {
        description: 'Returns, per node type, the fields that runtime actually reads. '
            + 'It is the counterpart of bt_node_set_field, and lists field names, types, accepted enum values, ranges and '
            + 'the types that read the field (appliesTo). '
            + 'WHY it is needed: fields that exist but are not read by that type (range on Wait, '
            + 'duration on HasTarget) used to be accepted and saved, '
            + 'and only looked like \'I set it but the behavior does not change\'. '
            + 'If you read this before building the tree, fields are decided by reference rather than by trial and error.',
        inputSchema: {
            nodeType: z.string().min(1).max(64).optional()
                .describe('If specified, narrows to that type only. All 26 types if omitted'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ nodeType }) => Safely(async () => TextResult(await bus.Query({
        t: 'bt.schema', ...(nodeType === undefined ? {} : { nodeType }),
    }))));

    server.registerTool('bt_node_get_field', {
        description: 'Returns the current value of a node field. The read counterpart of bt_node_set_field, and '
            + 'value has the same representation as the set side, so you can read it, change only part of it, and write it back. '
            + 'If field is omitted, returns all the fields that type actually reads. '
            + 'WHY it is needed: there was a way to write but no way to read, so what is currently in '
            + 'duration or keyName could not be checked through the API '
            + '(bt_inspect_tree is a summary and does not return all fields).',
        inputSchema: {
            path: z.string().min(1), nodeId: z.number().int().min(1),
            field: z.string().min(1).max(64).optional(),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path, nodeId, field }) => Safely(async () => TextResult(await bus.Query({
        t: 'bt.nodeField', path, nodeId, ...(field === undefined ? {} : { field }),
    }))));

    server.registerTool('bt_runtime_state', {
        description: 'For an agent during Play, returns the last status of each node (DFS pre-order = priority order) and '
            + 'the actual values and last write times of the Blackboard. '
            + 'WHY the tree alone is not enough: a BT that does not work as intended has three possible causes, \'the condition stays false\', '
            + '\'it cannot interrupt\' and \'it is not reached at all\', and '
            + 'neither reading the tree nor running bt_lint can tell them apart. Even watching the enemy move with viewport_capture, '
            + 'why it chose that action does not show. A key with written=false has never been written, so '
            + 'a false condition is a problem on the perception side (PerceptionSystem / script), not in the tree. '
            + 'If path / id is omitted, it selects one running BT, and always returns the candidates in agents.',
        inputSchema: {
            path: z.string().min(1).optional().describe('Narrow to agents that use this .behaviortree'),
            id: z.string().min(1).optional().describe('Specify one agent by the instanceId of its GameObject'),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ path, id }) => Safely(async () => TextResult(await bus.Query({
        t: 'bt.runtime',
        ...(path === undefined ? {} : { path }), ...(id === undefined ? {} : { id }),
    }))));

    server.registerTool('bt_diff', {
        description: 'Returns the structural diff of two .behaviortree files. In addition to node additions, removals and '
            + 'field changes, it reports changes of parentId and order (= changes in the meaning of the tree itself) and '
            + 'additions and removals of Blackboard keys. editorX / editorY are unrelated to behavior and are not included. '
            + 'Use it to make and compare an alternative while keeping the original tree.',
        inputSchema: { base: z.string().min(1), target: z.string().min(1) },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ base, target }) => Safely(async () => TextResult(await bus.Query({
        t: 'bt.diff', base, target,
    }))));

    server.registerTool('bt_template_catalog', {
        description: 'Lists the Behavior Tree skeletons that can be imported (Assets/AI/Templates). '
            + 'The recipes of bt_guide are prose, so they do not become real trees as they are. '
            + 'If a working tree already exists, importing and fixing it with bt_template_apply is more reliable than stacking from scratch.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'bt.templateCatalog' }))));
}


export function RegisterBehaviorTreeCommandTools(server: McpServer, bus: EditorBus, permission: PermissionMode): void {
    const { run, writeAnnotations } = CreateCommandContext(bus, permission);

    // Behavior Tree の編集操作を登録する。
    server.registerTool('bt_node_add', {
        description: 'Adds a node to a Behavior Tree. Omitting parentId creates the root, and '
            + 'it is rejected if a root already exists (a tree has only one root). '
            + 'The child count limit and cycles are rejected here, so it does not become a failure you notice only at save time.',
        inputSchema: {
            path: z.string().min(1),
            nodeType: z.string().min(1).max(64)
                .describe('A type name listed in nodeTypes of bt_guide (Sequence / Selector / MoveTo ...)'),
            parentId: z.number().int().min(1).optional(),
            name: z.string().min(1).max(128).optional(),
        }, annotations: writeAnnotations,
    }, ({ path, nodeType, parentId, name }) => run({
        t: 'bt.node.add', path, nodeType,
        ...(parentId === undefined ? {} : { parentId }),
        ...(name === undefined ? {} : { name }),
    }));

    server.registerTool('bt_node_remove', {
        description: 'Deletes a node and all its descendants together. '
            + 'WHY with descendants: if only the parent is deleted, the branches are left floating and it becomes unclear what the remaining branches are for.',
        inputSchema: { path: z.string().min(1), nodeId: z.number().int().min(1) },
        annotations: writeAnnotations,
    }, ({ path, nodeId }) => run({ t: 'bt.node.remove', path, nodeId }));

    server.registerTool('bt_node_duplicate', {
        description: 'Duplicates a node together with its subtree. It works by the same rules as Duplicate Subtree in the Editor, so '
            + 'the shape does not change even if a person touches a tree the AI made. '
            + 'Omitting parentId places it as a sibling at the end of the original\'s parent (the root cannot be duplicated). '
            + 'detail of the response carries a mapping table of new ids (idMap), so '
            + 'there is no need to reread bt_inspect_tree to edit the contents right after duplicating.',
        inputSchema: {
            path: z.string().min(1), nodeId: z.number().int().min(1),
            parentId: z.number().int().min(1).optional(),
        }, annotations: writeAnnotations,
    }, ({ path, nodeId, parentId }) => run({
        t: 'bt.node.duplicate', path, nodeId,
        ...(parentId === undefined ? {} : { parentId }),
    }));

    server.registerTool('bt_node_set_parent', {
        description: 'Reparents a node. Cycles, exceeding the child count limit and attaching a child to a leaf are rejected.',
        inputSchema: {
            path: z.string().min(1), nodeId: z.number().int().min(1),
            parentId: z.number().int().min(0).describe('0 means no parent (root)'),
        }, annotations: writeAnnotations,
    }, ({ path, nodeId, parentId }) => run({ t: 'bt.node.setParent', path, nodeId, parentId }));

    server.registerTool('bt_node_set_order', {
        description: 'Changes the evaluation order (priority) within the same parent. Smaller values are evaluated first. '
            + 'In a Selector this is itself the \'priority of what to do\', and '
            + 'neglecting to reorder breaks it silently, in the form of patrol succeeding first and combat never starting.',
        inputSchema: {
            path: z.string().min(1), nodeId: z.number().int().min(1),
            order: z.number().int().min(0).max(4096),
        }, annotations: writeAnnotations,
    }, ({ path, nodeId, order }) => run({ t: 'bt.node.setOrder', path, nodeId, order }));

    server.registerTool('bt_node_set_field', {
        description: 'Changes one field of a node. '
            + 'abortMode can be set only on pure condition nodes, and passing it to any other is rejected with a reason. '
            + 'keyName / moveTargetKey accept only keys that exist in the Blackboard '
            + '(because a nonexistent name passes saving and is silently ignored at runtime).',
        inputSchema: {
            path: z.string().min(1), nodeId: z.number().int().min(1),
            field: z.string().min(1).max(64)
                .describe('A name listed in fields of bt_schema. A field that the node type does not read is '
                    + 'rejected with BT_FIELD_NOT_APPLICABLE'),
            value: JsonValueSchema,
        }, annotations: writeAnnotations,
    }, ({ path, nodeId, field, value }) => run({ t: 'bt.node.setField', path, nodeId, field, value }));

    server.registerTool('bt_blackboard_add', {
        description: 'Adds a Blackboard key. Create the key with this before a node references it.',
        inputSchema: {
            path: z.string().min(1), name: z.string().min(1).max(64),
            type: z.enum(['bool', 'int', 'float', 'vector3', 'entity', 'string']).optional(),
        }, annotations: writeAnnotations,
    }, ({ path, name, type }) => run({
        t: 'bt.blackboard.add', path, name, ...(type === undefined ? {} : { type }),
    }));

    server.registerTool('bt_blackboard_remove', {
        description: 'Deletes a Blackboard key. Reserved keys (reserved=true) are rejected.',
        inputSchema: { path: z.string().min(1), name: z.string().min(1).max(64) },
        annotations: writeAnnotations,
    }, ({ path, name }) => run({ t: 'bt.blackboard.remove', path, name }));

    server.registerTool('bt_auto_layout', {
        description: 'Rearranges the tree into columns by depth. If you call it after adding nodes, '
            + 'the layout lets a person read the structure when opening it.',
        inputSchema: { path: z.string().min(1) },
        annotations: writeAnnotations,
    }, ({ path }) => run({ t: 'bt.autoLayout', path }));

    server.registerTool('bt_repair', {
        description: 'Mechanically fixes the defects that bt_lint reported as autoFixable=true. '
            + 'It handles only those whose fix is uniquely determined and does not touch design decisions such as \'what the tree does\'. '
            + 'Targets are no-lower-priority-abort (abortMode to lowerPriority) / '
            + 'zero-cooldown / zero-duration-wait (duration to 1.0 s) / '
            + 'zero-weights (weights to equal probability) / unresolved-key (switch to the existing key with the closest spelling). '
            + 'detail of the response lists the fixed items and the issues that remained unfixed. '
            + 'All flags are enabled when omitted. Only passing false individually stops that repair.',
        inputSchema: {
            path: z.string().min(1),
            fixAborts: z.boolean().optional(), fixDurations: z.boolean().optional(),
            fixWeights: z.boolean().optional(), fixKeys: z.boolean().optional(),
        }, annotations: writeAnnotations,
    }, ({ path, fixAborts, fixDurations, fixWeights, fixKeys }) => run({
        t: 'bt.repair', path,
        ...(fixAborts === undefined ? {} : { fixAborts }),
        ...(fixDurations === undefined ? {} : { fixDurations }),
        ...(fixWeights === undefined ? {} : { fixWeights }),
        ...(fixKeys === undefined ? {} : { fixKeys }),
    }));

    server.registerTool('bt_template_apply', {
        description: 'Writes out a skeleton found with bt_template_catalog as a .behaviortree. '
            + 'path need not exist, and if it points to an existing file it is overwritten and can be restored with Undo. '
            + 'More reliable than stacking bt_node_add from scratch, and it brings over abortMode and Blackboard keys '
            + 'without omission. After importing, adjust it for your purpose with bt_lint then bt_node_set_field.',
        inputSchema: {
            template: z.string().min(1).max(260)
                .describe('A name from bt_template_catalog, or a .behaviortree path relative to projectRoot'),
            path: z.string().min(1).describe('Destination .behaviortree'),
            name: z.string().min(1).max(128).optional(),
            description: z.string().max(512).optional(),
        }, annotations: writeAnnotations,
    }, ({ template, path, name, description }) => run({
        t: 'bt.template.apply', template, path,
        ...(name === undefined ? {} : { name }),
        ...(description === undefined ? {} : { description }),
    }));
}
