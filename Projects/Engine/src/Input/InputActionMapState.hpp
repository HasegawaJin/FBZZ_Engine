/// @file    InputActionMapState.hpp
/// @brief   アクション・軸の定義、評価結果、リバインド待機の状態を 1 つのオブジェクトにまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note InputActionMap の static 関数は「現在の MapContext」へ転送する薄い入口で、状態そのものはここに置く。
/// @note 既定ではプロセスに 1 つの既定インスタンスが現在になる。テストは ScopedMapContext で独立した状態に切り替えられる。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Input/InputBinding.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fbzz::input::action_map_detail {

/// @brief std::string_view で unordered_map を引くための透過ハッシュ。
/// @note GetAction は 1 フレームに数十回呼ばれ、毎回 std::string を構築するとヒープ確保が
/// @note ホットパスに乗るため、C++20 の異種検索でこれを回避する。
struct TransparentStringHash {
    using is_transparent = void;
    [[nodiscard]] size_t operator()(std::string_view value) const noexcept
    {
        return std::hash<std::string_view>{}(value);
    }
    [[nodiscard]] size_t operator()(const std::string& value) const noexcept
    {
        return std::hash<std::string_view>{}(value);
    }
};

using NameIndexMap = std::unordered_map<std::string, uint16_t, TransparentStringHash, std::equal_to<>>;

/// @brief アクション 1 件の押下状態。
struct ActionRuntime {
    bool current = false;  ///< 今フレームにいずれかのバインドが押されているか。
    bool previous = false; ///< 前フレームの押下状態。開始・解除のエッジを求める基準。
};

/// @brief 軸 1 件の評価値。
struct AxisRuntime {
    float rawAnalog = 0.0f; ///< デッドゾーン適用前のアナログ生値
    float keyValue = 0.0f;  ///< デジタル入力を平滑化した値
    float value = 0.0f;     ///< 最終値
};

/// @brief ユーザーが入力を割り当てている間に保持する対象と待機状態。
struct RebindState {
    bool active = false;    ///< 次に押された入力を待っているか。
    bool isAxis = false;    ///< 変更対象が軸か。false はアクション。
    std::string targetName; ///< マップ内で変更対象を引くアクション名または軸名。
    int slot = 0;           ///< 軸内のバインド種別。0 は正方向、1 は負方向、2 はアナログ。
    int bindingIndex = 0;   ///< 変更対象のバインド配列内で置き換える添字。
    int skipFrames = 1;     ///< 開始操作のクリックを捕捉対象から外すため入力を待つ残りフレーム数。
};

/// @brief InputActionMap が保持する全ての可変状態。
struct MapContext {
    bool initialized = false;                 ///< 入力定義を読み込み、名前の索引を構築済みか。
    std::vector<InputAction> actions;         ///< 現在のアクション定義と入力バインド。
    std::vector<InputAxis> axes;              ///< 現在の軸定義と方向・アナログの入力バインド。
    std::vector<ActionRuntime> actionRuntime; ///< actions と同じ添字で引く押下・解除の状態。
    std::vector<AxisRuntime> axisRuntime;     ///< axes と同じ添字で引く評価値と平滑化の履歴。
    NameIndexMap actionIndex;                 ///< アクション名から actions の添字を引く索引。
    NameIndexMap axisIndex;                   ///< 軸名から axes の添字を引く索引。
    RebindState rebind;                       ///< 現在の入力割り当て要求と残り待機時間。
    bool rebindCompleted = false;             ///< 今フレームに新しいバインドを取り込んだか。
    bool enabled = true;                      ///< 通常のアクションと軸をフレームごとに評価するか。
};

/// @brief 現在の MapContext を返す。
/// @return SetCurrentMapContext で差し替えていなければプロセス既定のインスタンス。
FBZZ_ENGINE_API MapContext& CurrentMapContext();

/// @brief 現在の MapContext を差し替える。
/// @param[in] context 新しく現在にする状態。nullptr ならプロセス既定のインスタンスへ戻す。
/// @return 差し替え前の状態。
FBZZ_ENGINE_API MapContext* SetCurrentMapContext(MapContext* context);

/// @brief スコープの間だけ現在の MapContext を差し替える。テストで状態を独立させる用途。
class ScopedMapContext final {
public:
    explicit ScopedMapContext(MapContext& context) : m_previous(SetCurrentMapContext(&context)) {}
    ~ScopedMapContext() { SetCurrentMapContext(m_previous); }
    ScopedMapContext(const ScopedMapContext&) = delete;
    ScopedMapContext& operator=(const ScopedMapContext&) = delete;

private:
    MapContext* m_previous = nullptr; ///< 差し替え前の現在状態
};

} // namespace fbzz::input::action_map_detail
