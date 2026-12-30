/// @file    DX12ObjectNamingTests.cpp
/// @brief   実際の D3D12 オブジェクトに、調査道具が読む名前が付いていることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note 実 DX12 デバイスが要るため、通常の CTest には含めない。
#include <TestKit/TestKit.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "../../../../Graphics/src/RHI/Platform/DX12/DX12Context.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Commands/DX12StateTracker.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Resources/DX12Buffer.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Resources/DX12RenderTarget.hpp"
#include "../../../../Graphics/src/RHI/Platform/DX12/Resources/DX12Texture.hpp"
#include <d3dcommon.h>
#include <string>

namespace fbzz::tests {
namespace {
/// @brief オブジェクトに付いた名前を UTF-8 で返す。付いていなければ空。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12object-setname ID3D12Object::SetName
std::string NameOf(ID3D12Object* object)
{
    if (object == nullptr) {
        return "(null)";
    }
    UINT bytes = 0;
    if (FAILED(object->GetPrivateData(WKPDID_D3DDebugObjectNameW, &bytes, nullptr)) || bytes == 0) {
        return {};
    }
    std::wstring name(bytes / sizeof(wchar_t), L'\0');
    if (FAILED(object->GetPrivateData(WKPDID_D3DDebugObjectNameW, &bytes, name.data()))) {
        return {};
    }
    // 終端の文字が含まれることがあるので、そこで切る。
    name.resize(wcsnlen(name.c_str(), name.size()));
    return util::StringUtils::ToNarrow(name);
}

class DX12ObjectNamingTest : public testkit::Fixture {
protected:
    static constexpr uint32_t WINDOW_SIZE = 32;
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_window = CreateWindowExW(0, L"STATIC", L"Object naming", WS_POPUP,
            0, 0, WINDOW_SIZE, WINDOW_SIZE, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        ASSERT_TRUE(m_context.Initialize(m_window, WINDOW_SIZE, WINDOW_SIZE));
    }
    void TearDown() override
    {
        m_context.Shutdown();
        if (m_window) {
            DestroyWindow(m_window);
        }
        testkit::Fixture::TearDown();
    }
    HWND m_window = nullptr; ///< スワップチェーンを作るウィンドウ。
    renderer::DX12Context m_context; ///< 試験対象のデバイスとキュー。
    renderer::DX12StateTracker m_tracker; ///< 資源の状態の追跡。資源より長く生存する。
};
} // namespace

/// @brief デバイス・キュー・フレームの命令リストに、役割の名前が付く。
TEST_F(DX12ObjectNamingTest, QueueAndCommandListAreNamed)
{
    EXPECT_EQ(NameOf(m_context.GetDevice()), "FBZZ Device");
    EXPECT_EQ(NameOf(m_context.GetFrameSync().GetCommandQueue()), "Graphics Queue");
    EXPECT_EQ(NameOf(m_context.GetFrameSync().GetCommandList()), "Frame Graphics List");
}

/// @brief 描画先の色と深度は、描画先の名前に役割を足した名前になる。色を包んだ読み取り用のテクスチャは、その名前を消さない。
TEST_F(DX12ObjectNamingTest, RenderTargetPlanesKeepTheTargetName)
{
    renderer::DX12RenderTarget target;
    ASSERT_TRUE(target.Init(&m_context, &m_tracker, 8, 8, renderer::RenderTargetDesc{ 2, renderer::Format::RGBA16F, true }));
    target.SetDebugName("SceneColor");
    EXPECT_EQ(NameOf(target.GetColorResource(0)), "SceneColor Color0");
    EXPECT_EQ(NameOf(target.GetColorResource(1)), "SceneColor Color1");
    EXPECT_EQ(NameOf(target.GetDepthResource()), "SceneColor Depth");

    renderer::DX12Texture view;
    ASSERT_TRUE(view.InitFromResource(&m_context, target.GetColorResource(0), target.GetColorFormat(), 8, 8));
    view.SetDebugName("RenderTargetColorTexture");
    EXPECT_EQ(NameOf(target.GetColorResource(0)), "SceneColor Color0");
}

/// @brief 中身なしで予約したバッファは実体を後から作る。名前は、作った実体にも付く。
TEST_F(DX12ObjectNamingTest, ReservedBufferIsNamedWhenItsResourceIsCreated)
{
    renderer::DX12Buffer buffer;
    ASSERT_TRUE(buffer.Init(&m_context, nullptr, 256, 16, renderer::DX12Buffer::Kind::Vertex));
    buffer.SetDebugName("頂点 Reserved");
    ASSERT_EQ(buffer.GetResource(), nullptr);

    ASSERT_NE(buffer.EnsureResource(), nullptr);

    EXPECT_EQ(NameOf(buffer.GetResource()), "頂点 Reserved");
}

} // namespace fbzz::tests
