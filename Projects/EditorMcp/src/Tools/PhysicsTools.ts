/// @file    PhysicsTools.ts
/// @brief   物理照会の読取専用 MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import { Vec3Schema } from '../editorContracts.js';
import { TextResult, Safely } from './ToolSupport.js';

export function RegisterPhysicsQueryTools(server: McpServer, bus: EditorBus): void {
    server.registerTool('physics_raycast', {
        description: 'Performs a Raycast or SphereCast against the physics World and returns the hit position, normal, distance and NodeId as numbers.',
        inputSchema: {
            origin: Vec3Schema,
            direction: Vec3Schema.describe('May be unnormalized. A zero vector is not allowed'),
            maxDistance: z.number().finite().positive().max(100000),
            sphereRadius: z.number().finite().positive().max(10000).optional(),
        },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ origin, direction, maxDistance, sphereRadius }) => Safely(async () => TextResult(await bus.Query({
        t: 'physics.raycast', origin, direction, maxDistance,
        ...(sphereRadius === undefined ? {} : { sphereRadius }),
    }))));

    server.registerTool('physics_overlap_sphere', {
        description: 'Searches for Colliders overlapping the specified sphere and returns the list of corresponding NodeIds.',
        inputSchema: { center: Vec3Schema, radius: z.number().finite().positive().max(10000) },
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, ({ center, radius }) => Safely(async () => TextResult(await bus.Query({
        t: 'physics.overlapSphere', center, radius,
    }))));

    server.registerTool('physics_get_events', {
        description: 'Gets Collision/Trigger enter, stay and exit of the latest physics frame with NodeIds.',
        inputSchema: {},
        annotations: { readOnlyHint: true, openWorldHint: false },
    }, () => Safely(async () => TextResult(await bus.Query({ t: 'physics.events' }))));
}
