/// @file    PassPartSource.hpp
/// @brief   Plan / Inputs (const 参照だけを持つ構造体) の各メンバーへ、型から「部品」を取り出して詰める。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note 部品とは、パスが読む入力の 1 かたまり。取り出し先は別の対応表を持たず、既にある保存先をそのまま引く。
/// @note   (a) 入力の基底型 (RenderViewLayout・派生入力が足した SceneViewState など) … static_cast (Graphics が派生側を知らずに Engine の部品を読む拡張口)
/// @note   (b) 資源の持ち主 (IGpuResourceOwner の派生)           … ResourceLifetime::AcquireOwnedSystem (型ごとの番号で O(1))
/// @note   (c) ビューごとの資源 (RenderViewResources)             … 入力の viewResources (ViewPipeline が組み立て時に代入する借用ポインター) の指す先
/// @note   (d) 設定の節 (ShadowSettings など)                     … 設定の節の一覧 (RENDER_SETTINGS_SECTIONS) から型で探す
/// @note   (e) 共通部分 ViewCore                                  … 呼び出しごとに 1 つ作って渡す
/// @note 取り出しの経路はこのファイルの ResolvePart 1 つだけ。RenderPassWith (Plan / Inputs) も、
/// @note IRenderPass を直接実装する古い形のパスや補助関数 (ReadPart) も、同じ関数を通る。
#pragma once
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>

#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>
#include <utility>

namespace fbzz::renderer {

/// @brief RenderPassWith と ReadPart が使う設定の節の取り出し口。設定の節の一覧 (RENDER_SETTINGS_SECTIONS) から型で引く。
/// @note 取り出し口は 2 つの約束を満たす型 (RenderSettingsSections が満たす)。差し替えるときは同じ形で書く。
/// @note   `template<class T> static constexpr bool HAS` … T が設定の節なら true。
/// @note   `template<class T> static const T& Get(const RenderSettings&)` … 設定から T を取り出す。HAS が true の型でだけ呼ばれる。
using DefaultSettingsSections = RenderSettingsSections;

namespace pass_part_detail {

/// @brief 常に false の値。static_assert を「その型が実際に使われたときだけ」失敗させるために使う。
/// @tparam T 型引数に依存させるためだけの型。
template<class T>
inline constexpr bool ALWAYS_FALSE = false;

/// @brief 入力 Ctx が、型 T (RenderViewResources) のビューごとの資源を指すポインターを viewResources として持っているか。
/// @tparam T 取り出したい型。
/// @tparam Ctx 入力の型。
/// @note 型の一致だけを見る。T は前方宣言のままでもよい (完全な型は、部品を使うパスの .cpp でだけ要る)。
template<class T, class Ctx>
concept HasViewResource = requires(const Ctx& ctx) {
    ctx.viewResources;
    requires std::is_same_v<std::remove_cv_t<std::remove_pointer_t<decltype(ctx.viewResources)>>, T>;
};

/// @brief 型 T が、入力 Ctx の基底型 (RenderViewLayout など) として取り出せるか。
/// @note 入力全体 (RenderViewInputs) と、settings・handles を含む RenderPassBinding は取り出せない型として別に扱う。
template<class T, class Ctx>
concept IsInputBase = std::is_base_of_v<T, Ctx> && !std::is_same_v<T, Ctx> && !std::is_same_v<T, RenderViewInputs>
    && !std::is_same_v<T, RenderPassBinding>;

/// @brief 型 T の部品を 1 つ取り出す。部品でない型は static_assert で分かりやすく止める。
/// @tparam T 取り出す部品の型。
/// @tparam Settings 設定の節の取り出し口 (HAS<T> と Get<T>(settings) を持つ型。既定は RenderSettingsSections)。
/// @tparam Ctx 入力の型。通常は RenderViewInputs。
/// @param[in] ctx このビューの入力。
/// @param[in] core ctx から作った共通部分。ViewCore を求められたときにこれを返す。
/// @return 部品への参照。ctx と core が生きている間だけ有効。
template<class T, class Settings, class Ctx>
const T& ResolvePart([[maybe_unused]] const Ctx& ctx, [[maybe_unused]] const ViewCore& core)
{
    // どの種類の部品かは型だけで決まるので、if constexpr で選ばれなかった枝はコンパイルされない (実行時の分岐にならない)。
    if constexpr (std::is_same_v<T, ViewCore>) {
        return core;
    } else if constexpr (std::is_same_v<T, RenderViewInputs>) {
        static_assert(ALWAYS_FALSE<T>, "RenderViewInputs 全体は部品にできない。必要な基底型 (RenderViewLayout など) か ViewCore を書くこと。");
    } else if constexpr (std::is_same_v<T, RenderPassBinding>) {
        static_assert(ALWAYS_FALSE<T>, "RenderPassBinding は settings (設定全体) と handles を含むので部品にできない。共通部分は ViewCore を使うこと。");
    } else if constexpr (IsInputBase<T, Ctx>) {
        // (a) 入力が継承している基底型は、派生から基底への変換で取り出す。コピーも検索も無い。
        return static_cast<const T&>(ctx);
    } else if constexpr (HasViewResource<T, Ctx>) {
        // (c) ビューごとの資源。入力が持つポインターの指す先を返す。ViewPipeline (BuildViewPipeline) が組み立て時に代入する。
        // 入力が viewResources を持たない (ViewPipeline を通らない単体テストなど) ときは、何も用意していない空の資源を返す。
        // 以前の «ハンドル表が空なら何も束縛しない» と同じ振る舞いを保つため。書き込める取り出し (ResolveWritablePart) は、書き込み先が要るので null を許さない。
        if (ctx.viewResources == nullptr) {
            static const T EMPTY_VIEW_RESOURCES{};
            return EMPTY_VIEW_RESOURCES;
        }
        return *ctx.viewResources;
    } else if constexpr (Settings::template HAS<T>) {
        // (d) 設定の節。設定は入力の設定全体 (今は RenderPassBinding::settings) から取り出す。
        return Settings::template Get<T>(static_cast<const RenderPassBinding&>(ctx).settings);
    } else if constexpr (std::is_base_of_v<IGpuResourceOwner, T>) {
        // (b) 資源の持ち主。Manager が型ごとに 1 つ持つものを、型ごとの番号 (配列の添字) で引く。
        return ctx.resources.Lifetime().template AcquireOwnedSystem<T>();
    } else {
        static_assert(ALWAYS_FALSE<T>,
            "Plan / Inputs のメンバーの型が部品ではない。使える型は、RenderViewInputs の基底型 (RenderViewLayout など)・"
            "ViewCore・資源の持ち主 (IGpuResourceOwner の派生)・設定の節・ビューごとの資源 (RenderViewResources)。"
            "型名はこのメッセージの上にある ResolvePart<...> の T を見ること。");
    }
}

/// @brief 書き込める部品 (ビューごとの資源 RenderViewResources だけ) を 1 つ取り出す。
/// @tparam T 取り出す部品の型。RenderViewResources 以外は static_assert で止める。
/// @tparam Ctx 入力の型。
/// @param[in] ctx このビューの入力。入力は const でも、viewResources は非 const の借用ポインターなので、指す先は書き換えられる。
/// @return 部品への非 const 参照。ctx が生きている間だけ有効。
/// @note 書き込める部品を認めるのは、パスの実行中にビュー専用の描画先を作る (Ensure)・水中媒質の失敗を記録する、といった「ビューが持つ作業用の資源」だけ。
/// @note 入力の基底型・設定・持ち主は const のまま (パスが書く結果は RenderPassOutputs とブラックボードへ)。
template<class T, class Ctx>
T& ResolveWritablePart(const Ctx& ctx)
{
    static_assert(HasViewResource<T, Ctx>,
        "書き込める部品にできるのは、ビューごとの資源 (RenderViewResources) だけ。入力の基底型・設定・持ち主は const の参照 (const X&) で受けること。");
    assert(ctx.viewResources != nullptr && "viewResources が設定されていない (ViewPipeline を通らない入力は、自分で代入すること)");
    return *ctx.viewResources;
}

/// @brief 部品の中身を記録しない (Plan / Inputs を作るだけの通常の取り出し)。
struct NoSnapshot {
    /// @brief 何もしない。
    template<class T>
    void Add(const T& /*part*/) {}
};

/// @brief 取り出した部品の中身を、順にバイト列へ並べる。足りない分は書かずに必要な量だけ数える。
/// @note snprintf と同じ約束: Needed() が出力の大きさより大きければ、書き切れていない。
class SnapshotWriter {
public:
    /// @param[out] out 書き込み先。
    explicit SnapshotWriter(std::span<std::byte> out) : m_out(out) {}

    /// @brief 部品 1 つの中身を末尾へ足す。
    /// @tparam T 部品の型。trivially copyable であること (そうでないとバイト列の比較が意味を持たない)。
    /// @param[in] part 写す部品。
    template<class T>
    void Add(const T& part)
    {
        static_assert(std::is_trivially_copyable_v<T>,
            "Plan の部品は trivially copyable (中身をそのままバイト列へ写せる型) だけ。std::vector・std::string・shared_ptr・仮想関数を持つ型は Plan に入れず、Inputs へ移すこと。");
        static_assert(!std::is_same_v<T, ViewCore>,
            "Plan に ViewCore は書けない。ViewCore は入力へのポインターで、中身が毎フレーム変わるように見えて計画の省略が効かなくなる。必要な部分 (RenderViewLayout など) を個別に書くこと。");
        // 書ける所まで書く。足りなくても必要な大きさは数え続け、呼び出し側が大きくして呼び直せるようにする。
        if (m_needed + sizeof(T) <= m_out.size()) {
            std::memcpy(m_out.data() + m_needed, &part, sizeof(T));
        }
        m_needed += sizeof(T);
    }

    /// @return 全部を書くのに必要なバイト数。
    [[nodiscard]] size_t Needed() const { return m_needed; }

private:
    std::span<std::byte> m_out; ///< 書き込み先。
    size_t m_needed = 0; ///< ここまでに足した部品の合計バイト数。
};

/// @brief どの部品へも参照として変換できる「万能変換子」。Plan / Inputs の集成体初期化に並べて使う。
/// @tparam Ctx 入力の型。
/// @tparam Settings 設定の節の取り出し口。
/// @tparam Sink 部品を取り出すたびに呼ぶ記録先 (NoSnapshot か SnapshotWriter)。
/// @note 集成体初期化 `Plan{ source, source }` は、メンバーごとに `const X& m = source;` を行う。
/// @note そのたびにコンパイラーが `operator const T&` の T をメンバーの型 X に決めるので、型を書かなくても部品が詰まる。
/// @see https://en.cppreference.com/w/cpp/language/cast_operator Conversion function (テンプレートの変換関数と型の推論)
/// @see https://en.cppreference.com/w/cpp/language/aggregate_initialization Aggregate initialization (参照メンバーの集成体の初期化)
template<class Ctx, class Settings, class Sink>
class PartSource {
public:
    PartSource(const Ctx& ctx, const ViewCore& core, Sink& sink) : m_ctx(ctx), m_core(core), m_sink(sink) {}

    /// @brief メンバーの型 T に合う部品を取り出す。
    /// @tparam T 受け取るメンバーが参照する型 (const は付けない)。
    template<class T>
    operator const T&() const
    {
        const T& part = ResolvePart<T, Settings>(m_ctx, m_core);
        m_sink.Add(part);
        return part;
    }

    /// @brief 書き込めるメンバー (`RenderViewResources&`) の型 T に合う部品を取り出す。Inputs だけに書ける (Plan は const のみ)。
    /// @tparam T 受け取るメンバーが参照する型 (const なし)。const の型は上の変換子が受ける。
    template<class T>
        requires(!std::is_const_v<T>)
    operator T&() const
    {
        static_assert(!std::is_same_v<Sink, SnapshotWriter>,
            "Plan のメンバーは const 参照 (const X&) だけ。書き込める部品は計画に置けない (計画は読むだけで、中身を前回と比べて省略する)。Inputs へ移すこと。");
        return ResolveWritablePart<T>(m_ctx);
    }

private:
    const Ctx& m_ctx; ///< 部品の取り出し元。
    const ViewCore& m_core; ///< ViewCore を求められたときに返す共通部分。
    Sink& m_sink; ///< 取り出した部品を渡す先。
};

/// @brief 初期化子として並べるだけの、中身のない変換子。どの `const U&` メンバーへも参照として変換できる。
/// @note 宣言だけで定義しない。メンバー数を数える式の型検査にだけ使い、実行はしない。
struct AnyPart {
    template<class U>
    operator const U&() const;
    template<class U>
        requires(!std::is_const_v<U>)
    operator U&() const;
};

/// @brief Parts を、初期化子 AnyPart を Index の個数だけ並べて作れるか。
/// @note 参照メンバーは初期化子を省けず、余分な初期化子も置けないので、作れるのはメンバー数ちょうどのときだけ。
/// @note Core/Util/AggregateMemberCount.hpp と同じ考え方。あちらは値のメンバー向けで、参照メンバーの集成体は数えられないため、ここに別に置く。
template<class Parts, size_t... Index>
constexpr bool CanBuildWithAnyParts(std::index_sequence<Index...>)
{
    return requires { Parts{(static_cast<void>(Index), AnyPart{})...}; };
}

/// @brief Parts のメンバー数を、0 から順に試して最初に作れた個数として返す。
/// @tparam Parts const 参照だけを持つ集成体。
/// @tparam Count 今試している個数。
template<class Parts, size_t Count = 0>
constexpr size_t CountPartMembers()
{
    static_assert(Count <= 64, "Plan / Inputs のメンバーが 64 を超えた、またはメンバーが const 参照だけの集成体になっていない。");
    if constexpr (CanBuildWithAnyParts<Parts>(std::make_index_sequence<Count>{})) {
        return Count;
    } else {
        return CountPartMembers<Parts, Count + 1>();
    }
}

/// @brief 初期化子を Count 個並べて Parts を作る (index_sequence で並べる数を作る)。
template<class Parts, class Source, size_t... Index>
Parts BuildParts(const Source& source, std::index_sequence<Index...>)
{
    // (void(Index), source) はカンマ式で、Index を使いながら値は source になる。これで source が Count 個並ぶ。
    return Parts{(static_cast<void>(Index), source)...};
}

} // namespace pass_part_detail

/// @brief 古い形のコード (IRenderPass を直接実装するパス・補助関数) が、入力 ctx から部品を 1 つ読む。
/// @tparam T 取り出す部品の型。RenderPassWith の Plan / Inputs に書ける型と同じ (ViewCore は参照で返せないので除く)。
/// @tparam Settings 設定の節の取り出し口。
/// @param[in] ctx このビューの入力。
/// @return 部品への参照。ctx が生きている間だけ有効。
/// @note RenderPassWith の取り出し (MakeParts) と同じ ResolvePart を通る。取り出しの経路を二重に書かないための窓口。
/// @note 例: `const auto& view = ReadPart<RenderViewResources>(ctx);` / `ReadPart<CommonRenderResources>(ctx).causticsPSO`
/// @note 移行前のパスがここを使い、移行後は Plan / Inputs の型に書き換える (読む部品の宣言が 1 か所になる)。
template<class T, class Settings = DefaultSettingsSections, class Ctx>
[[nodiscard]] const T& ReadPart(const Ctx& ctx)
{
    static_assert(!std::is_same_v<T, ViewCore>, "ViewCore は参照で返せない。`const ViewCore core{ctx};` と書くこと。");
    const ViewCore core{ctx};
    return pass_part_detail::ResolvePart<T, Settings>(ctx, core);
}

/// @brief ReadPart の書き込み版。ビューごとの資源 (RenderViewResources) だけを、非 const 参照で取り出す。
/// @tparam T RenderViewResources。それ以外は static_assert で止まる。
/// @param[in] ctx このビューの入力。
/// @return 部品への非 const 参照。ctx が生きている間だけ有効。
/// @note RenderPassWith では Inputs の `RenderViewResources& view` と書くのと同じ。ビュー専用の描画先の確保 (Ensure) のような書き込みだけに使う。
template<class T, class Ctx>
[[nodiscard]] T& WritePart(const Ctx& ctx)
{
    return pass_part_detail::ResolveWritablePart<T>(ctx);
}

/// @brief Parts (const 参照だけを持つ集成体) の各メンバーへ、型から部品を取り出して詰めて返す。
/// @tparam Parts Plan または Inputs。メンバーはすべて `const X&`。
/// @tparam Settings 設定の節の取り出し口。
/// @tparam Ctx 入力の型。
/// @tparam Sink 取り出した部品の記録先。
/// @param[in] ctx このビューの入力。
/// @param[in] core ctx から作った共通部分。Parts より長く生きること。
/// @param[in,out] sink 部品を取り出すたびに Add が呼ばれる。中身を使わないときは NoSnapshot。
/// @return 部品への参照を詰めた Parts。ctx と core が生きている間だけ有効。
template<class Parts, class Settings = DefaultSettingsSections, class Ctx, class Sink>
[[nodiscard]] Parts MakeParts(const Ctx& ctx, const ViewCore& core, Sink& sink)
{
    static_assert(std::is_aggregate_v<Parts>, "Plan / Inputs は集成体 (コンストラクターも基底クラスも仮想関数も持たない構造体) にすること。");
    // メンバー数をコンパイル時に数え、その数だけ万能変換子を並べる。
    constexpr size_t MEMBER_COUNT = pass_part_detail::CountPartMembers<Parts>();
    // const 参照以外のメンバー (値・ポインター・非 const 参照) が混じると、数えた個数より大きさが大きくなる (値やポインターは初期化子を省けるので数えから漏れる)。
    // 完全な検出ではなく、典型的な書き間違いの安全網。メンバーが 0 個なら空の構造体であること。
    static_assert(MEMBER_COUNT == 0 ? std::is_empty_v<Parts> : sizeof(Parts) == MEMBER_COUNT * sizeof(const void*),
        "Plan / Inputs のメンバーは const 参照 (const X&) だけにすること。値やポインターを持たせると、部品の取り出しと計画の省略が成り立たない。");
    const pass_part_detail::PartSource<Ctx, Settings, Sink> source{ctx, core, sink};
    return pass_part_detail::BuildParts<Parts>(source, std::make_index_sequence<MEMBER_COUNT>{});
}

}
