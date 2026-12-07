/// @file    IRayTracingDevice.hpp
/// @brief   加速構造 (BLAS / TLAS) の生成と構築を表す、レイトレーシング用のデバイス機能。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 開発保留中の RayTracing の入口を、描画・資源生成のインターフェースから切り離した 1 つ。
/// @note IRenderer の束ねには含める (呼び出し側の `renderer.BuildAccelerationStructure(...)` を変えないため)。
/// @note 未対応のバックエンドは既定の実装 (構築しない・作らない) のままでよい。
/// @note 構築の入力 (AccelerationStructureDesc) は前方宣言だけにし、中身を使う側が RayTracing ディレクトリの AccelerationStructure.hpp を include する。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include "Graphics/Renderer/Resources/IAccelerationStructure.hpp"
#include "Graphics/Renderer/Resources/ResourceHandle.hpp"
#include <memory>

namespace fbzz::renderer {

class BufferStore;
class ResourceManager;
struct AccelerationStructureDesc;

class IRayTracingDevice {
public:
    virtual ~IRayTracingDevice() = default;

    /// @note フレーム内の DIRECT キューに 1 回だけ記録する。非同期コンピュート中やコンピュートバッチ内では呼ばない。
    /// @return 入力が無効、ハードウェアが未対応、または構造が構築済みの場合は false を返し、構築を記録しない。
    virtual bool BuildAccelerationStructure(ResourceHandle<AccelerationStructureTag>, ResourceManager&) { return false; }

private:
    friend class BufferStore;
    friend class ThreadedRendererResources;
    friend struct RendererInterfaceProbe; ///< 表の各行がこのインターフェースの宣言であることを確かめるテスト用。

    /// @note 生成の入口は BufferStore だけが呼べる。入力は生成時に複製する。
    virtual std::unique_ptr<IAccelerationStructure> CreateNativeAccelerationStructure(
        const AccelerationStructureDesc&, ResourceManager&) { return nullptr; }
};

} // namespace fbzz::renderer
