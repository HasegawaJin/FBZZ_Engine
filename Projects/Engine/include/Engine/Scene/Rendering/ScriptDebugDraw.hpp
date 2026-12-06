/// @file    ScriptDebugDraw.hpp
/// @brief   Script が要求する診断描画コマンドの値型。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note コマンド型だけを使う側が SceneRenderState の全体を読み込まずに済むよう、保持側から分けている。
#pragma once
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>

namespace fbzz::scene {

/// @brief Script から要求されたデバッグ描画の形状種別。
/// @note Managed bridge と Scene scheduler の間で共有する値。既存の数値はシリアライズ契約のため変更しない。
enum class ScriptDebugDrawType {
    Line,
    Sphere,
    Box,
    Ray,
    Arrow,       ///< 始点 a、終点 b、矢尻の長さ radius、矢尻の半径 halfExtents.x。
    Cone,        ///< 頂点 a、方向 b、高さ halfExtents.x、底面半径 radius。
    OrientedBox, ///< 中心 a、各軸の半幅 halfExtents、回転 rotation。
    Capsule,     ///< 中心 a、半径 radius、半高 halfExtents.x。回転前の軸はローカル Y。
    Circle,      ///< 中心 a、法線 b、半径 radius。
    Arc,         ///< 中心 a、法線 b、開始方向 halfExtents、半径 radius、角度 angle [rad]。
};

/// @brief OnUpdate など任意のタイミングで発行されたデバッグ描画要求。
/// @note DebugDraw は描画パスの区間でしか使えないので、Script は要求を積むだけにする。
struct ScriptDebugDrawCommand {
    ScriptDebugDrawType type = ScriptDebugDrawType::Line; ///< 描画する形状。共用の形状引数の解釈を決める。
    math::Vector3 a = math::Vector3::ZERO; ///< 形状の中心、線の始点、または円錐の頂点のワールド位置 [m]。
    math::Vector3 b = math::Vector3::ZERO; ///< 形状に応じたワールド終点 [m]、方向、または法線。
    math::Vector3 halfExtents = math::Vector3::ZERO; ///< 箱の半幅 [m]、弧の開始方向など、形状ごとの補助パラメーター。
    math::Vector4 color = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< 診断描画に渡す RGBA 色。
    float radius = 0.0f; ///< 球・円などの半径、または矢印の矢尻の長さ [m]。
    float duration = 0.0f; ///< 表示を維持する残り時間 [s]。0 でも発行フレーム中は表示する。
    uint64_t frameCreated = 0; ///< 同じフレーム内の各ビューへ表示できるよう記録する発行フレーム番号。
    math::Quaternion rotation = math::Quaternion::Identity(); ///< 向き付きの形状に適用するワールド回転。
    float angle = 0.0f; ///< 弧の開始方向からの角度 [rad]。
    bool depthTest = false; ///< true ならシーン深度で遮蔽される (HDR 段で描く)。
};

} // namespace fbzz::scene
