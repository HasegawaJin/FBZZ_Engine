/// @file    WaterfallFluidClip.hpp
/// @brief   連結された滝のローカル液面をベイクし、フレーム単位でストリーミングする。
/// @author  Hasegawa Jin
/// @date    2026-11-11
#pragma once
#include <Engine/Api.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::asset {

struct WaterfallFluidObstacle {
    math::Vector3 center; ///< 障害物の中心 (ベイク立方体の正規化空間)。
    math::Vector3 halfSize; ///< 箱の半サイズ。球のときは使わない。
    math::Quaternion rotation; ///< 箱の回転。
    float sphereRadius = 0.0f; ///< 0 より大きければ箱でなく球として扱う半径。
};

/// @note 位置はベイク立方体の [-1,1] に正規化する。重力加速度は立方体の単位毎秒毎秒、速度は立方体の単位毎秒。
struct WaterfallFluidBakeInput {
    math::Vector3 inlet; ///< 水の入口の中心 (ベイク立方体の正規化空間)。
    math::Vector3 inletVelocity; ///< 入口から出る水の初速 (立方体の単位毎秒)。
    math::Vector3 inletAxis; ///< 入口の幅方向の単位ベクトル。入口の中心からこの方向へ粒子の発生源を並べる。
    float inletHalfWidth = 0.0f; ///< 入口の半幅 (正規化空間)。(0, 1] の範囲。
    float receiverHeight = 0.0f; ///< 受け皿の水面の高さ (正規化空間の Y)。これより下は水たまりとして扱う。
    float gravity = 9.81f; ///< 重力加速度 (立方体の単位毎秒毎秒)。0 より大きいこと。
    int grid = 40; ///< 地形と密度場の格子の 1 辺の分割数。
    int particlesPerSecond = 850; ///< 1 秒あたりに発生させる粒子数。
    int frameCount = 48; ///< ベイクするフレーム数。
    int framesPerSecond = 24; ///< 再生時の 1 秒あたりのフレーム数。
    std::uint64_t stamp = 0; ///< 保存ファイルに記録する入力の識別値。読み込み時に一致を確かめる。
    std::vector<float> ground; ///< XZ の [-1,1] を grid × grid でサンプルした高さ。X の添字が最も速く変化する。
    std::vector<WaterfallFluidObstacle> obstacles; ///< 水を遮る障害物の一覧。
};

struct WaterfallFluidFrame {
    struct Vertex {
        math::Vector3 position; ///< 頂点位置 (ベイク立方体の正規化空間)。
        math::Vector3 normal; ///< 法線。
        float coverage; ///< 水の存在度 [0,1]。縁や底で 0 へ近づく。
    };
    std::vector<Vertex> vertices; ///< 頂点列。
    std::vector<std::uint16_t> indices; ///< 三角形の頂点インデックス。
    int frame = -1; ///< このフレームの番号。未読み込みなら -1。
    int frameCount = 0; ///< クリップの総フレーム数。
    int framesPerSecond = 0; ///< 再生時の 1 秒あたりのフレーム数。
};

/// @brief ローカル液体の表面をシミュレーションし、クリップを保存する。
/// @param[in] input ベイク立方体に正規化した入口、地形、障害物とサンプリング設定。
/// @param[in] path 保存先の UTF-8 パス。
/// @param[in] cancel キャンセル要求を示す呼び出し元のフラグ。各フレームと保存前に読む。
/// @param[out] progress 進捗の百分率。失敗時は最後に報告した値を保ち、入力が不正な場合は書き込まない。
/// @return 成功時は空文字列。失敗やキャンセルでは既存ファイルを変更せず、理由を返す。
[[nodiscard]] FBZZ_ENGINE_API std::string BakeWaterfallFluidClip(const WaterfallFluidBakeInput& input,
    const std::string& path, const std::atomic<bool>& cancel, std::atomic<int>& progress);

/// @note インデックスと、チェックサムを検証した 1 フレームを読む。スタンプは配置とベイク設定を識別する。
[[nodiscard]] FBZZ_ENGINE_API bool LoadWaterfallFluidFrame(const std::string& path, std::uint64_t stamp,
    int requestedFrame, WaterfallFluidFrame& out);

} // namespace fbzz::asset
