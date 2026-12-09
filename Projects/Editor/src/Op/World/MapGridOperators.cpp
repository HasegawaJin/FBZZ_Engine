/// @file    MapGridOperators.cpp
/// @brief   地形グリッドの生成・セル編集・照会を直接操作する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include <Editor/Panels/Authoring/MapEditorPanel.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <cmath>
namespace fbzz::editor {
void MapEditorPanel::OnRegisterOperators(OperatorRegistry& registry)
{
    for (const char* action : {"inspect", "create", "configure", "cell", "fill"}) {
        EditorOperator op;
        const std::string name = action;
        op.id = "map.grid." + name;
        op.label = op.id;
        op.category = "Map";
        op.kind = name == "inspect" ? OpKind::Query : OpKind::Action;
        op.desc = "Direct operations on the terrain grid. cell is create/remove/select/focus. remove only unassigns. fill creates new terrain in empty cells. configure rejects changes that would put used cells out of range. Terrain files are saved under Assets/Terrain/Grid.";
        OpParam node;
        node.name = "node";
        node.type = OpParamType::NodeId;
        node.required = false;
        op.params.push_back(node);
        if (name == "configure") {
            OpParam p;
            p.name = "settings";
            p.type = OpParamType::Data;
            op.params.push_back(p);
        }
        if (name == "cell") {
            OpParam p;
            p.name = "action";
            p.enumValues = {"create", "remove", "select", "focus"};
            op.params.push_back(p);
            for (const char* key : {"x", "z"}) {
                OpParam coordinate;
                coordinate.name = key;
                coordinate.type = OpParamType::Int;
                op.params.push_back(coordinate);
            }
        }
        op.poll = [name](const OpContext& context, const OpArgs&) { return context.ctx.activeScene && (name == "inspect" || !context.ctx.playMode || context.ctx.playMode->IsInEditor()); };
        op.exec = [this, name](OpContext& context, const OpArgs& args) {
            auto& ctx = context.ctx;
            auto& scene = *ctx.activeScene;
            const auto requested = args.GetString("node");
            auto* go = requested.empty() ? nullptr : scene.FindByGuid(requested);
            if (!requested.empty() && !go) {
                return OpResult::Err("NO_NODE", "Grid not found.");
            }
            if (!go && name != "create") {
                const auto nodes = scene.GetEntities<scene::TerrainGridComponent>();
                if (!nodes.empty()) {
                    go = scene.GetGameObject(nodes.front());
                }
            }
            if (name == "create") {
                if (!requested.empty()) {
                    return OpResult::Err("BAD_ARG", "Do not specify an existing node for create.");
                }
                go = scene.TryCreateGameObject("TerrainGrid");
                if (!go) {
                    return OpResult::Err("CAPACITY", "Cannot create the object.");
                }
                go->AddComponent<scene::TerrainGridComponent>();
                if (ctx.markSceneDirty) {
                    ctx.markSceneDirty();
                }
            }
            auto* grid = go ? go->GetComponent<scene::TerrainGridComponent>() : nullptr;
            if (!grid) {
                return OpResult::Err("NO_GRID", "Specify a TerrainGrid.");
            }
            const auto gridId = go->GetID();
            if (grid->cellCountX < 1 || grid->cellCountX > 16 || grid->cellCountZ < 1 || grid->cellCountZ > 16) {
                return OpResult::Err("BAD_GRID", "Grid dimensions must be 1..16.");
            }
            int created = 0;
            if (name == "configure") {
                const auto* patch = args.GetData("settings");
                if (!patch || !patch->IsObject()) {
                    return OpResult::Err("BAD_ARG", "settings");
                }
                auto next = *grid;
                for (const auto& [key, value] : patch->AsObject()) {
                    if (key == "defaultCellSize") {
                        const double number = value.IsFloat() ? value.AsDouble() : value.IsInt() ? static_cast<double>(value.AsInt64()) : -1;
                        if (!std::isfinite(number) || number < 0.01 || number > 1000) {
                            return OpResult::Err("BAD_ARG", key);
                        }
                        next.defaultCellSize = static_cast<float>(number);
                    } else {
                        int number = 0;
                        if (!value.TryGetInt32(number)) {
                            return OpResult::Err("BAD_ARG", key);
                        }
                        if (key == "cellCountX" && number >= 1 && number <= 16) {
                            next.cellCountX = number;
                        } else if (key == "cellCountZ" && number >= 1 && number <= 16) {
                            next.cellCountZ = number;
                        } else if (key == "defaultColumns" && number >= 2 && number <= 1025) {
                            next.defaultColumns = number;
                        } else if (key == "defaultRows" && number >= 2 && number <= 1025) {
                            next.defaultRows = number;
                        } else if (key == "defaultChunkSize" && number >= 1 && number <= 128) {
                            next.defaultChunkSize = number;
                        } else {
                            return OpResult::Err("BAD_ARG", key);
                        }
                    }
                }
                next.cells.assign(static_cast<std::size_t>(next.cellCountX * next.cellCountZ), scene::EntityID::INVALID);
                for (int z = 0; z < grid->cellCountZ; ++z) {
                    for (int x = 0; x < grid->cellCountX; ++x) {
                        const auto cell = grid->GetCell(x, z);
                        if (x >= next.cellCountX || z >= next.cellCountZ) {
                            if (scene.IsValid(cell)) {
                                return OpResult::Err("OCCUPIED_CELL", "Remove the cells that would fall out of range first.");
                            }
                        } else {
                            next.SetCell(x, z, cell);
                        }
                    }
                }
                *grid = std::move(next);
                RefreshGrid(ctx, gridId);
                if (ctx.markSceneDirty) {
                    ctx.markSceneDirty();
                }
            } else if (name == "fill" || name == "cell") {
                const int x = args.GetInt("x", -1), z = args.GetInt("z", -1);
                const auto action = args.GetString("action");
                if (name == "cell" && (x < 0 || x >= grid->cellCountX || z < 0 || z >= grid->cellCountZ)) {
                    return OpResult::Err("BAD_ARG", "Cell coordinates are out of range.");
                }
                if (name == "fill" || action == "create") {
                    if (ctx.projectRoot.empty()) {
                        return OpResult::Err("NO_PROJECT", "A save location for the terrain asset is required.");
                    }
                    int needed = name == "cell" ? 1 : 0;
                    if (name == "cell" && scene.IsValid(grid->GetCell(x, z))) {
                        return OpResult::Err("OCCUPIED_CELL", "The cell already has terrain.");
                    }
                    if (name == "fill") {
                        for (int cz = 0; cz < grid->cellCountZ; ++cz) {
                            for (int cx = 0; cx < grid->cellCountX; ++cx) {
                                if (!scene.IsValid(grid->GetCell(cx, cz))) {
                                    ++needed;
                                }
                            }
                        }
                    }
                    if (!scene.CanCreateGameObjects(static_cast<std::size_t>(needed))) {
                        return OpResult::Err("CAPACITY", "No capacity to fill the empty cells.");
                    }
                    const int width = grid->cellCountX, height = grid->cellCountZ;
                    for (int cz = 0; cz < height; ++cz) {
                        for (int cx = 0; cx < width; ++cx) {
                            if (name == "cell" && (cx != x || cz != z)) {
                                continue;
                            }
                            grid = scene.GetComponent<scene::TerrainGridComponent>(gridId);
                            if (!scene.IsValid(grid->GetCell(cx, cz))) {
                                if (!scene.IsValid(CreateGridTerrain(ctx, gridId, cx, cz))) {
                                    return OpResult::Err("CREATE_FAILED", "Cannot create the terrain.");
                                }
                                ++created;
                            }
                        }
                    }
                    RefreshGrid(ctx, gridId);
                    if (ctx.markSceneDirty) {
                        ctx.markSceneDirty();
                    }
                } else {
                    const auto cell = grid->GetCell(x, z);
                    auto* target = scene.GetGameObject(cell);
                    if (!target) {
                        return OpResult::Err("EMPTY_CELL", "The cell is empty.");
                    }
                    m_gridSelectedX = x;
                    m_gridSelectedZ = z;
                    if (action == "remove") {
                        DetachGridCell(ctx, gridId, x, z);
                        if (ctx.markSceneDirty) {
                            ctx.markSceneDirty();
                        }
                    } else if (action == "select") {
                        SelectEntity(ctx, cell);
                    } else if (action == "focus") {
                        const auto* terrain = target->GetComponent<scene::TerrainComponent>();
                        ctx.focusTargetPosition = target->transform.worldPosition;
                        ctx.focusTargetRadius = terrain ? static_cast<float>(terrain->columns - 1) * terrain->cellSize * 0.6f : 1;
                        ctx.requests.Post(request::FocusOnSelected{});
                    }
                }
            }
            grid = scene.GetComponent<scene::TerrainGridComponent>(gridId);
            go = scene.GetGameObject(gridId);
            if (name != "inspect") {
                grid->SyncInstanceIds(scene);
            }
            OpData data = OpData::MakeObject(), cells = OpData::MakeArray(), settings = OpData::MakeObject();
            for (int z = 0; z < grid->cellCountZ; ++z) {
                for (int x = 0; x < grid->cellCountX; ++x) {
                    const auto* target = scene.GetGameObject(grid->GetCell(x, z));
                    OpData row = OpData::MakeObject();
                    row.Set("x", OpData(x));
                    row.Set("z", OpData(z));
                    row.Set("node", OpData(target ? target->instanceId : ""));
                    cells.Push(std::move(row));
                }
            }
            settings.Set("cellCountX", OpData(grid->cellCountX));
            settings.Set("cellCountZ", OpData(grid->cellCountZ));
            settings.Set("defaultColumns", OpData(grid->defaultColumns));
            settings.Set("defaultRows", OpData(grid->defaultRows));
            settings.Set("defaultCellSize", OpData(grid->defaultCellSize));
            settings.Set("defaultChunkSize", OpData(grid->defaultChunkSize));
            data.Set("node", OpData(go->instanceId));
            data.Set("cells", std::move(cells));
            data.Set("settings", std::move(settings));
            data.Set("created", OpData(created));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
