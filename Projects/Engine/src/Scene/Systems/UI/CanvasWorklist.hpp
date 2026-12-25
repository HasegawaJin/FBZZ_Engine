/// @file    CanvasWorklist.hpp
/// @brief   現在の Canvas の要素をシーン階層の走査順で集める。
/// @author  Hasegawa Jin
/// @date    2026-10-18
#pragma once
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

namespace fbzz::scene::ui_detail {
/// @note 採集後にシーン状態を保持しない。UISystem が sortOrder でソートする前の深さ優先順を保つ。
inline std::vector<EntityID> CollectCanvasEntities(Scene& scene)
{
    std::vector<EntityID> entities;
    for (const auto id : scene.GetEntities<UICanvas>()) {
        const auto* object = scene.GetGameObject(id);
        const auto* canvas = scene.GetComponent<UICanvas>(id);
        if (object && object->activeInHierarchy() && canvas && canvas->enabled) {
            entities.push_back(id);
        }
    }
    if (entities.size() < 2) {
        return entities;
    }

    struct OrderedCanvas {
        EntityID entity;
        std::vector<int> path;
        EntityID root;
        size_t rootOrder = 0;
    };
    std::vector<OrderedCanvas> ordered;
    ordered.reserve(entities.size());
    std::vector<EntityID> roots;
    for (const auto id : entities) {
        const auto* object = scene.GetGameObject(id);
        OrderedCanvas entry{id, {}, {}};
        while (const auto* parent = object->GetParent()) {
            entry.path.push_back(object->GetSiblingIndex());
            object = parent;
        }
        // 解決不能な親を持つ個体はルートではないので、その下の Canvas は描かない。
        if (object->HasParentId()) {
            continue;
        }
        entry.root = object->GetID();
        if (std::find(roots.begin(), roots.end(), entry.root) == roots.end()) {
            roots.push_back(entry.root);
        }
        std::reverse(entry.path.begin(), entry.path.end());
        ordered.push_back(std::move(entry));
    }
    // ルートの前後は Scene の所有順で決まる。Canvas を持つルートだけを並べ、シーン全体は走査しない。
    scene.SortEntitiesBySceneOrder(roots);
    for (auto& entry : ordered) {
        entry.rootOrder = static_cast<size_t>(std::distance(roots.begin(), std::find(roots.begin(), roots.end(), entry.root)));
    }
    // 同じルートでは、親の短いキーを子孫のキーより前に置いて深さ優先順を再現する。
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        if (a.rootOrder != b.rootOrder) {
            return a.rootOrder < b.rootOrder;
        }
        return a.path < b.path;
    });
    entities.clear();
    for (const auto& entry : ordered) {
        entities.push_back(entry.entity);
    }
    return entities;
}
}
