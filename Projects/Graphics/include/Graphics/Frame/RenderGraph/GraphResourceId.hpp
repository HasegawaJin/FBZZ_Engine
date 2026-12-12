/// @file    GraphResourceId.hpp
/// @brief   描画グラフの資源を種別つきで指す ID と、番号付きの名前の並び・前後のフレームの組・申告の目的の型。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note 種別は実体のハンドルと同じタグ (RenderTargetTag など) で表す。申告の口と実体の取り出し口は、種別に合う ID だけを受ける。
/// @note グラフの内部 (宣言・計画・構成テキスト) はこれまでどおり名前で照合する。ID から名前を取り出す口は Name() だけ。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphAccess.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

#include <cstddef>
#include <string_view>
#include <type_traits>

namespace fbzz::renderer {

/// @brief タグが描画グラフの資源の種別か (描画先・テクスチャ・バッファ・構造化バッファ・加速構造)。
template<class Tag>
inline constexpr bool IS_GRAPH_RESOURCE_TAG = std::is_same_v<Tag, RenderTargetTag> || std::is_same_v<Tag, TextureTag>
    || std::is_same_v<Tag, BufferTag> || std::is_same_v<Tag, StructuredBufferTag> || std::is_same_v<Tag, AccelerationStructureTag>;

/// @brief 描画グラフの資源を 1 つ指す ID。資源名と、資源の種別 (Tag) を持つ。
/// @tparam Tag 資源の種別。実体のハンドル `ResourceHandle<Tag>` と同じタグ。
/// @note 名前を借りるだけで持たない (std::string_view と同じ)。定数は文字列リテラルから、番号付きの名前は GraphResourceSeries::At から作るので、どちらもプロセスの終わりまで生きる。
/// @note 外部から受け取った文字列 (Render Pass Viewer の選択など) から作るときは、その場で使い切り、ID を保存しない。
template<class Tag>
class GraphResourceId {
    static_assert(IS_GRAPH_RESOURCE_TAG<Tag>, "描画グラフの資源の種別ではないタグ");

public:
    using HandleTag = Tag; ///< 実体のハンドルの種別。PassResources はこの種別のハンドルを返す。

    /// @param[in] name 資源名。グラフの構成テキストと Render Pass Viewer に出る。
    constexpr explicit GraphResourceId(std::string_view name) : m_name(name) {}

    /// @brief 資源名を返す。グラフの内部の照合と、名前で扱う外部 (Render Pass Viewer・撮影・診断の表示) が使う唯一の口。
    [[nodiscard]] constexpr std::string_view Name() const { return m_name; }

    /// @brief 同じ資源を指すか (名前が同じか)。
    friend constexpr bool operator==(const GraphResourceId& left, const GraphResourceId& right) = default;

private:
    std::string_view m_name; ///< 資源名。指す文字列の持ち主は ID の外 (リテラルか、番号付きの名前の表)。
};

using GraphTargetId = GraphResourceId<RenderTargetTag>; ///< 描画先 (色の面と深度の面を持つ)。描画の出力にできるのはこれだけ。
using GraphTextureId = GraphResourceId<TextureTag>; ///< Compute が読み書きする 2D テクスチャ、または読むだけのテクスチャ。
using GraphBufferId = GraphResourceId<BufferTag>; ///< 生のバッファ (頂点・インデックス・bindless の読み取り元)。
using GraphStructuredBufferId = GraphResourceId<StructuredBufferTag>; ///< 同じ形の要素が並ぶ構造化バッファ。
using GraphAccelId = GraphResourceId<AccelerationStructureTag>; ///< レイ追跡の加速構造 (acceleration structure。BLAS と TLAS)。

/// @brief 前置きと番号から資源名 ("BloomChain" と 3 → "BloomChain3") を作り、プロセスの終わりまで生きる表へ登録して返す。
/// @param[in] prefix 番号を除いた名前。GraphResourceSeries の前置き。
/// @param[in] index 番号。
/// @return 登録した名前。同じ前置きと番号には同じ文字列を返す。
/// @note どのスレッドから呼んでもよい (表は排他で守る)。
[[nodiscard]] FBZZ_GRAPHICS_API std::string_view InternIndexedGraphResourceName(std::string_view prefix, size_t index);

/// @brief 番号付きの資源の並び ("BloomChain0"、"BloomChain1"、…)。実行時に数が決まる資源 (ブルームの段・レイの読み取り元・BLAS など) を指す。
/// @tparam Tag 並びの各資源の種別。
/// @note 番号ごとに別の資源としてグラフへ宣言・申告する (宣言の数は番号の数と同じ)。
template<class Tag>
class GraphResourceSeries {
    static_assert(IS_GRAPH_RESOURCE_TAG<Tag>, "描画グラフの資源の種別ではないタグ");

public:
    /// @param[in] prefix 番号を除いた名前。文字列リテラルを渡す。
    constexpr explicit GraphResourceSeries(std::string_view prefix) : m_prefix(prefix) {}

    /// @brief index 番目の資源の ID を返す。ID の名前はプロセスの終わりまで生きるので、保存してよい。
    /// @param[in] index 番号。
    [[nodiscard]] GraphResourceId<Tag> At(size_t index) const
    {
        return GraphResourceId<Tag>(InternIndexedGraphResourceName(m_prefix, index));
    }

private:
    std::string_view m_prefix; ///< 番号を除いた名前。文字列リテラルを指す。
};

/// @brief フレームをまたいで受け渡す資源の組。今フレームに書く面 (Current) と、前フレームに書いた面 (Previous) を持つ。
/// @tparam Tag 両方の面の種別。
/// @note 2 つは別の資源としてグラフへ宣言する。毎フレームの入れ替えは実体の持ち主 (各機能の状態) が行い、名前は入れ替えない。
template<class Tag>
class GraphHistoryId {
public:
    /// @param[in] current 今フレームに書く面。
    /// @param[in] previous 前フレームに書いた面。今フレームは読むだけ。
    constexpr GraphHistoryId(GraphResourceId<Tag> current, GraphResourceId<Tag> previous) : m_current(current), m_previous(previous) {}

    /// @brief 今フレームに書く面。
    [[nodiscard]] constexpr GraphResourceId<Tag> Current() const { return m_current; }
    /// @brief 前フレームに書いた面。
    [[nodiscard]] constexpr GraphResourceId<Tag> Previous() const { return m_previous; }

private:
    GraphResourceId<Tag> m_current; ///< 今フレームに書く面。
    GraphResourceId<Tag> m_previous; ///< 前フレームに書いた面。
};

/// @brief 申告の目的 1 つを型にしたもの。目的ごとに型が違うので、種別に合わない組み合わせをコンパイル時に止められる。
/// @tparam Value グラフへ記録する目的の値。
template<RenderResourceAccessPurpose Value>
struct GraphAccessPurpose {
    static constexpr RenderResourceAccessPurpose VALUE = Value; ///< グラフへ記録する目的の値。
};

/// @brief 申告の目的の一覧。PassBuilder::Purpose::SHADER_READ のように書く。各目的に使える種別は IsGraphAccessAllowed が決める。
struct GraphAccessPurposes {
    static constexpr GraphAccessPurpose<RenderResourceAccessPurpose::SHADER_READ> SHADER_READ{}; ///< シェーダーが読む (SRV)。描画先・テクスチャ・バッファ。描画先は色と深度の両方の面。
    static constexpr GraphAccessPurpose<RenderResourceAccessPurpose::COLOR_READ> COLOR_READ{}; ///< 描画先の色の面だけをシェーダーが読む。深度の面は切り替えない。描画先だけ。
    static constexpr GraphAccessPurpose<RenderResourceAccessPurpose::DEPTH_READ> DEPTH_READ{}; ///< 描画先の深度の面だけをシェーダーが読む。色の面は切り替えない。描画先だけ。
    static constexpr GraphAccessPurpose<RenderResourceAccessPurpose::UAV> UAV{}; ///< Compute が書く (UAV)。テクスチャ・バッファ。
    static constexpr GraphAccessPurpose<RenderResourceAccessPurpose::TRACE_READ> TRACE_READ{}; ///< レイを飛ばして読む。加速構造だけ。
    static constexpr GraphAccessPurpose<RenderResourceAccessPurpose::AS_WRITE> AS_WRITE{}; ///< 構築して書く。加速構造だけ。
    static constexpr GraphAccessPurpose<RenderResourceAccessPurpose::BUILD_INPUT> BUILD_INPUT{}; ///< 加速構造の構築の入力として読む。頂点・インデックスのバッファと、TLAS が読む BLAS。
};

/// @brief 種別 Tag の資源を、読み書きの向き usage と目的 purpose で申告してよいか。
/// @param[in] usage 読む・書く・読み書きの別。
/// @param[in] purpose 申告の目的。UNSPECIFIED は目的を書かない申告。
/// @return 組み合わせが正しければ true。
template<class Tag>
[[nodiscard]] constexpr bool IsGraphAccessAllowed(RenderResourceUsage usage, RenderResourceAccessPurpose purpose)
{
    // 種別と向きを、判定に使う形へ分ける。
    const bool writes = usage != RenderResourceUsage::Read;
    const bool isAccel = std::is_same_v<Tag, AccelerationStructureTag>;
    const bool isTarget = std::is_same_v<Tag, RenderTargetTag>;
    const bool isTexture = std::is_same_v<Tag, TextureTag>;
    const bool isBuffer = std::is_same_v<Tag, BufferTag> || std::is_same_v<Tag, StructuredBufferTag>;

    // 加速構造は、構築 (書く) か追跡・構築の入力 (読む) かで GPU 上の扱いが違うので、目的を必ず書かせる。
    switch (purpose) {
    case RenderResourceAccessPurpose::UNSPECIFIED:
        return !isAccel;
    case RenderResourceAccessPurpose::SHADER_READ:
        return !writes && !isAccel;
    case RenderResourceAccessPurpose::COLOR_READ:
    case RenderResourceAccessPurpose::DEPTH_READ:
        // 面を選んで読めるのは、色と深度の 2 つの面を持つ描画先だけ。
        return !writes && isTarget;
    case RenderResourceAccessPurpose::UAV:
        return writes && (isTexture || isBuffer);
    case RenderResourceAccessPurpose::TRACE_READ:
        return !writes && isAccel;
    case RenderResourceAccessPurpose::AS_WRITE:
        return usage == RenderResourceUsage::Write && isAccel;
    case RenderResourceAccessPurpose::BUILD_INPUT:
        return !writes && (isBuffer || isAccel);
    case RenderResourceAccessPurpose::OPTIONAL_READ:
        // 書き手が居なくてもよい読みは、ブラックボード (PassBuilder::ReadBlackboardIfWritten) だけが使う。
        return false;
    }
    return false;
}

/// @brief 種別 Tag の資源を、向き Usage と目的 Purpose で申告してよいことを表す制約。PassBuilder の申告の口が使う。
template<class Tag, RenderResourceUsage Usage, RenderResourceAccessPurpose Purpose>
concept GraphAccessFits = IsGraphAccessAllowed<Tag>(Usage, Purpose);

} // namespace fbzz::renderer
