/// @file    MaterialTransferScope.hpp
/// @brief   材質抽出中の不変転送データ共有スコープ。転送の実装は Graphics が所有する。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Graphics/Api.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
namespace fbzz::renderer {
class ResourceManager;
class IRenderer;
class Material;
namespace material_transfer_detail {
class OwnedConstantBufferData;
/// @note Graphics owns TLS; nested stack scopes restore callers and queued transfers retain only immutable bytes.
class MaterialTransferPayloadScope final {
public:
    /// @brief 材質転送のペイロードを所有するスコープを開始する。
    /// @param[in,out] resources 転送対象の資源管理器。
    FBZZ_GRAPHICS_API explicit MaterialTransferPayloadScope(ResourceManager& resources) noexcept;
    /// @brief スコープを抜けて保持していたペイロードを解放する。
    FBZZ_GRAPHICS_API ~MaterialTransferPayloadScope();
    MaterialTransferPayloadScope(const MaterialTransferPayloadScope&) = delete;
    MaterialTransferPayloadScope& operator=(const MaterialTransferPayloadScope&) = delete;
private:
    friend class fbzz::renderer::Material;
    struct Entry {
        uint64_t hash = 0;  ///< ペイロードの内容ハッシュ。
        std::shared_ptr<const OwnedConstantBufferData> payload;  ///< 所有する定数バッファのコピー。
    };
    /// @note Verify the exact live manager/facade and producer on each lookup before touching source bytes.
    [[nodiscard]] FBZZ_GRAPHICS_API static std::shared_ptr<const OwnedConstantBufferData> CopyOrReuse(
        ResourceManager& resources, std::span<const uint8_t> bytes);
    static constexpr size_t MAX_ENTRIES = 64;  ///< 保持できるペイロードの最大件数。
    static constexpr size_t MAX_PAYLOAD_BYTES = 4096;  ///< 1 件のペイロードの最大バイト数。
    static constexpr size_t MAX_SCOPE_BYTES = 64 * 1024;  ///< 1 スコープで所有できる合計バイト数の上限。
    static constexpr uint8_t MAX_DEPTH = 4;  ///< 入れ子にできるスコープの最大深さ。
    std::array<Entry, MAX_ENTRIES> m_entries{};  ///< 保持しているペイロード。
    MaterialTransferPayloadScope* m_previous = nullptr;  ///< 1 つ外側のスコープ。
    ResourceManager* m_resources = nullptr;  ///< 転送対象の資源管理器 (非所有)。
    IRenderer* m_facade = nullptr;  ///< 対象のレンダラーのファサード (非所有)。
    uint64_t m_resourceInstance = 0;  ///< 対象の資源管理器のインスタンス識別子。
    size_t m_count = 0, m_ownedBytes = 0;  ///< 保持件数と所有バイト数の合計。
    uint8_t m_depth = 1;  ///< スコープの入れ子の深さ。
    bool m_eligible = false, m_busy = false;  ///< 転送の対象になれるか・処理中か。
};

} // namespace material_transfer_detail
} // namespace fbzz::renderer
