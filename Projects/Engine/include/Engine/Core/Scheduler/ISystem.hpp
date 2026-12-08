/// @file    ISystem.hpp
/// @brief   全 System が実装するインターフェース。SystemScheduler に登録して使う。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include "Phase.hpp"
#include "ComponentAccess.hpp"
#include "OrderingHints.hpp"
#include <string_view>

namespace fbzz {

struct SystemContext;

class ISystem {
public:
    virtual ~ISystem() = default;

    /// @brief 1 フレーム分の処理を行う。
    /// @param[in,out] ctx シーンや物理ワールドなど、システムが触れる文脈。
    virtual void Update(SystemContext& ctx) = 0;

    /// @brief システム名を返す。診断とログに使う。
    virtual std::string_view Name()       const = 0;
    /// @brief 実行するフェーズを返す。
    virtual Phase            GetPhase()   const = 0;
    /// @brief エディタの停止中・シミュレーション中のどちらで動くかを返す。既定は常時。
    virtual RunMode          GetRunMode() const { return RunMode::Always; }
    /// @note 未宣言のアクセスは全システムと競合させ、並列化には明示した読み書き契約を要求する。
    virtual ComponentAccess  GetAccess()  const { return ComponentAccess{}.Unrestricted(); }
    /// @brief 同じフェーズ内での実行順の指定を返す。既定は指定なし。
    virtual OrderingHints    GetOrder()   const { return {}; }

    /// @brief 登録後、最初の Update の前に一度だけ呼ばれる。
    virtual void OnInit()     {}
    /// @brief 登録解除またはスケジューラーの終了時に呼ばれる。
    virtual void OnShutdown() {}

    /// @brief RunIf。false を返すとそのフレームはスキップ (デフォルト常に実行)。
    virtual bool ShouldRun(const SystemContext&) const { return true; }
    /// @brief RunEvery(N)。N フレームに 1 回実行 (デフォルト毎フレーム)。
    virtual int  RunInterval() const { return 1; }
};

} // namespace fbzz
