/// @file    SqlTools.ts
/// @brief   Scene と既存アセット参照を読み取り専用 SQL で検索する MCP 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-06
import * as z from 'zod/v4';
import type { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import type { EditorBus } from '../busClient.js';
import { SceneSqlIndex } from '../Analysis/SceneSqlIndex.js';
import { SQL_LIMITS } from '../Analysis/SqlSchema.js';
import { Safely, TextResult } from './ToolSupport.js';

/// @note read権限でも利用できる。索引の作成とSQLはSceneやアセットの保存値を書き換えない。
export function RegisterSqlTools(server: McpServer, bus: EditorBus): void {
    const index = new SceneSqlIndex();
    const annotations = { readOnlyHint: true, openWorldHint: false };
    server.registerTool('sql_index_refresh', {
        description: 'Retrieves the current Scene snapshot into an index for SQLite search. For Script, nodes up to inspectNodeLimit are queried in order.'
            + 'referenceJobs are existing jobs of asset.references.scan. A new reference scan is not started.'
            + 'Check generation, coverage and warnings. Coverage of the whole project and dynamic references is not guaranteed.',
        inputSchema: {
            inspectNodeLimit: z.number().int().min(0).max(512).default(128),
            referenceJobs: z.array(z.number().int().positive().max(Number.MAX_SAFE_INTEGER)).max(16).optional(),
        }, annotations,
    }, ({ inspectNodeLimit, referenceJobs }) => Safely(async () => TextResult(await index.Refresh(bus, { inspectNodeLimit, referenceJobs }))));
    server.registerTool('sql_index_status', {
        description: 'Returns the index generation, source, scope, gaps and table counts of this MCP session. It is not automatically updated to the current contents.',
        inputSchema: {}, annotations,
    }, () => Safely(async () => TextResult(index.Status())));
    server.registerTool('sql_index_schema', {
        description: 'Returns the SQL tables, columns, limits and JOIN examples. Use this schema for the actual column names.',
        inputSchema: {}, annotations,
    }, () => Safely(async () => TextResult(index.Schema())));
    server.registerTool('sql_query', {
        description: 'Executes a single SELECT/CTE against the retrieved generation. Pass parameters to positional parameters (?).'
            + 'DDL/DML/PRAGMA/ATTACH/extension loading/multiple statements are rejected. Execution is within 3 seconds, and the result is at most 500 rows / 256 KiB.'
            + 'Check truncated and coverage. Staleness due to changes in Scene contents is not detected automatically.',
        inputSchema: {
            generation: z.string().uuid(),
            sql: z.string().min(1).max(SQL_LIMITS.queryBytes),
            parameters: z.array(z.union([z.string().max(SQL_LIMITS.cellBytes), z.number().finite(), z.null()])).max(128).default([]),
            maxRows: z.number().int().min(1).max(SQL_LIMITS.resultRows).default(100),
            maxBytes: z.number().int().min(1024).max(SQL_LIMITS.resultBytes).default(SQL_LIMITS.resultBytes),
        }, annotations,
    }, ({ generation, sql, parameters, maxRows, maxBytes }) => Safely(async () => TextResult(await index.Query(bus, generation, sql, parameters, maxRows, maxBytes))));
}
