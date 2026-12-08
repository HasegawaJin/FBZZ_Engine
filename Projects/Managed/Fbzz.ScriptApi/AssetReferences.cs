/// @file    AssetReferences.cs
/// @brief   Material・Texture・Model の GUID を保持する型付き値参照。
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;

namespace Fbzz;

internal interface IAssetReference { string Reference { get; } string AssetKind { get; } }
internal static class AssetReferenceGuid
{
    internal static string Canonical(string guid)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(guid);
        string value = guid.StartsWith("guid:", StringComparison.Ordinal) ? guid[5..] : guid;
        if (value.Length == 0 || value.Contains('\0') || value.Contains('/') || value.Contains('\\') || value.Contains(':'))
            throw new ArgumentException("Typed asset references require an asset GUID, not a file path.", nameof(guid));
        return "guid:" + value;
    }
}
/// @brief マテリアルアセットへの参照。GUID で指し、ファイルパスは受け付けない。default は空の参照。
public readonly struct MaterialAssetRef : IAssetReference
{
    readonly string? m_reference;
    /// @brief GUID から参照を作る。
    /// @param guid マテリアルアセットの GUID (guid: 形式でもよい)。空文字やパス形式の値は ArgumentException になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "empty_or_path_like_GUID_throws_ArgumentException", Lifetime = "managed_asset_GUID_value")]
    public MaterialAssetRef(string guid) { m_reference = AssetReferenceGuid.Canonical(guid); }
    /// @brief 正規化した "guid:" 形式の参照文字列。default では空文字。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Failure = "default_returns_empty_string", Lifetime = "managed_asset_GUID_value")]
    public string Reference => m_reference ?? "";
    /// @brief 参照が未設定か。アセットの解決はしない。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Failure = "no_asset_resolution")]
    public bool IsEmpty => string.IsNullOrEmpty(Reference);
    string IAssetReference.AssetKind => "material";
}
/// @brief テクスチャアセットへの参照。GUID で指し、ファイルパスは受け付けない。default は空の参照。
public readonly struct TextureAssetRef : IAssetReference
{
    readonly string? m_reference;
    /// @brief GUID から参照を作る。
    /// @param guid テクスチャアセットの GUID (guid: 形式でもよい)。空文字やパス形式の値は ArgumentException になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "empty_or_path_like_GUID_throws_ArgumentException", Lifetime = "managed_asset_GUID_value")]
    public TextureAssetRef(string guid) { m_reference = AssetReferenceGuid.Canonical(guid); }
    /// @brief 正規化した "guid:" 形式の参照文字列。default では空文字。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Failure = "default_returns_empty_string", Lifetime = "managed_asset_GUID_value")]
    public string Reference => m_reference ?? "";
    /// @brief 参照が未設定か。アセットの解決はしない。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Failure = "no_asset_resolution")]
    public bool IsEmpty => string.IsNullOrEmpty(Reference);
    string IAssetReference.AssetKind => "texture";
}
/// @brief モデルアセットへの参照。GUID で指し、ファイルパスは受け付けない。default は空の参照。
public readonly struct ModelAssetRef : IAssetReference
{
    readonly string? m_reference;
    /// @brief GUID から参照を作る。
    /// @param guid モデルアセットの GUID (guid: 形式でもよい)。空文字やパス形式の値は ArgumentException になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "empty_or_path_like_GUID_throws_ArgumentException", Lifetime = "managed_asset_GUID_value")]
    public ModelAssetRef(string guid) { m_reference = AssetReferenceGuid.Canonical(guid); }
    /// @brief 正規化した "guid:" 形式の参照文字列。default では空文字。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Failure = "default_returns_empty_string", Lifetime = "managed_asset_GUID_value")]
    public string Reference => m_reference ?? "";
    /// @brief 参照が未設定か。アセットの解決はしない。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public bool IsEmpty => string.IsNullOrEmpty(Reference);
    string IAssetReference.AssetKind => "model";
}
