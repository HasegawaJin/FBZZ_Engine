/// @file    AssetSession.hpp
/// @brief   ホストの資源所有者より先にアセットサービスを終了するスコープ。
/// @author  Hasegawa Jin
/// @date    2026-10-30
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <string>

namespace fbzz::asset {

/// @brief アセット状態 (AssetManager / AssetDatabase が持つ統合済みの状態) の寿命を区切る RAII スコープ。
/// @note コンストラクターが AssetManager::Init、デストラクターが AssetManager::UnloadAll を呼ぶ。
/// @note 所有順は ResourceManager、AssetSession、Scene／実行モジュール。破棄は逆順で、Scene の解放後に非同期候補と共有キャッシュを畳み、最後に ResourceManager を破棄する。
/// @note ResourceManager の後、Scene とホストモジュールの前に宣言し、非同期候補を Manager の生存中に破棄する。初期化失敗と早期 return でも同じ順序を守る。
/// @note 同時に生きられるのは 1 つだけ。プロジェクトを切り替えるホストは、旧セッションを破棄してから作り直す。
class FBZZ_ENGINE_API AssetSession final {
public:
    /// @brief アセット状態を初期化する。
    /// @param[in] resources アセットの GPU 資源作成に使う ResourceManager。セッションより長く生きること。
    /// @param[in] basePath プロジェクトの Assets ディレクトリ (末尾 '/' 付き)。
    /// @pre 他の AssetSession、または直接呼んだ AssetManager::Init が生きていないこと。
    explicit AssetSession(renderer::ResourceManager& resources, const std::string& basePath);

    /// @brief 非同期要求を捨て、全ストアを畳み、GUID 索引を破棄する。
    ~AssetSession();

    AssetSession(const AssetSession&) = delete;
    AssetSession& operator=(const AssetSession&) = delete;
};

} // namespace fbzz::asset
