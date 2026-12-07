/// @file    RenderPipelineAssetCodec.hpp
/// @brief   描画設定アセットの TOML 読み込み (型・版・値域の厳格な検査) と書き出し (未知の項目の保持) を行う非公開の境界。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>
#include <toml++/toml.hpp>

namespace fbzz::asset {

/// @note キーと配置は RenderPipelineAsset::Reflect が唯一の定義。ここは Reflect を TomlReadReflector / TomlWriteReflector で駆動し、読み込みの拒否と未知の項目の保持だけを足す。
struct RenderPipelineAssetCodec {
    /// @brief 文書を読み込む。型違い・未知の列挙名・値域外・未対応の版のいずれかがあれば拒否する。
    /// @param[in]  table 読み込む文書。
    /// @param[out] out   成功した場合だけ設定と未知の項目の控えを置き換える。
    /// @return 拒否した場合は false で、out は変更しない。
    FBZZ_ENGINE_API static bool Load(const toml::table& table, RenderPipelineAsset& out);
    /// @brief 設定を文書へ書き出す。読み込み時に控えた未知の項目は残す。
    /// @return 編集値が不正な場合は out を変更せず、ディスク上の有効なアセットを上書きできない。
    FBZZ_ENGINE_API static bool Save(const RenderPipelineAsset& asset, toml::table& out);
};

/// @brief 描画設定が値域内かを検査する。読み込み・保存・解決が共通に使う。
/// @param[in] value 検査する設定。
/// @return 全項目が値域内なら true。
bool IsRenderSettingsValid(const renderer::RenderSettings& value);

} // namespace fbzz::asset
