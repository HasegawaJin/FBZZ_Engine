/// @file    ShaderCompileDiagnostics.cpp
/// @brief   シェーダーコンパイル診断レジストリのスレッドセーフ実装。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#include <Graphics/RHI/Shaders/ShaderCompileDiagnostics.hpp>

#include <algorithm>
#include <mutex>

namespace fbzz::renderer {
namespace {

/// @note ResourceManager 生成前の起動時コンパイルも記録する必要があるため、所有者を持たないプロセス寿命の
/// @note 状態にする。パネルや ConsoleSink を所有者にすると、それらの生成前に出た最重要エラーだけが失われる。
struct ShaderCompileDiagnosticState {
    std::mutex mutex;
    std::vector<ShaderCompileDiagnostic> diagnostics;
    std::uint64_t nextSequence = 1;
};

/// @note プロセス内で共有する診断状態を、初回利用時に安全に構築して返す。
// // シェーダーのコンパイル診断 (エラー・警告) の保管場所を返す。初回呼び出しで作られ、以後は同じものを使う。
ShaderCompileDiagnosticState& GetState()
{
    static ShaderCompileDiagnosticState state;
    return state;
}

} // namespace

// シェーダーのコンパイル結果のメッセージ (エラーや警告) を 1 件、診断リストに追加する。
// エディターのパネルなどが、あとからまとめて表示するために使う。複数スレッドから呼ばれても mutex で守られる。
// 同じ内容の重複は追加せず、件数や長さにも上限を設けてメモリが増え続けないようにしている。
void ReportShaderCompileDiagnostic(const std::string& path,
                                   const std::string& entryPoint,
                                   const std::string& target,
                                   const std::string& message,
                                   bool isError)
{
    // 中身が無いメッセージは記録する意味がないので捨てる。
    if (message.empty()) {
        return;
    }
    // 1 件のメッセージは 64 KiB までにする。長すぎる出力は後ろ (最後のエラー部分) を残して前を切る。
    constexpr std::size_t MAX_MESSAGE_BYTES = 64 * 1024;
    const std::string storedMessage = message.size() <= MAX_MESSAGE_BYTES
        ? message : message.substr(message.size() - MAX_MESSAGE_BYTES);
    auto& state = GetState();
    // ここから先のリスト操作を、他のスレッドと同時に行わないようロックする。
    std::scoped_lock lock(state.mutex);
    // 同じシェーダー・同じメッセージが既にあれば追加しない。再コンパイルのたびに同じエラーが積み上がるのを防ぐ。
    const auto duplicate = std::find_if(state.diagnostics.begin(), state.diagnostics.end(),
        [&](const ShaderCompileDiagnostic& item) {
            return item.path == path && item.entryPoint == entryPoint && item.target == target
                && item.message == storedMessage && item.isError == isError;
        });
    if (duplicate != state.diagnostics.end()) {
        return;
    }

    // 診断は最大 128 件まで。超えたら一番古いものを消して、新しいものを入れる。
    constexpr std::size_t MAX_DIAGNOSTICS = 128;
    if (state.diagnostics.size() >= MAX_DIAGNOSTICS) {
        state.diagnostics.erase(state.diagnostics.begin());
    }
    // 通し番号を付けて追加する。表示側が「前回から増えたか」を番号で判断できる。
    state.diagnostics.push_back({
        state.nextSequence++, path, entryPoint, target, storedMessage, isError
    });
}

// 現在の診断リストのコピーを返す。ロック中にコピーするので、表示側が使っている最中に書き換えられても安全。
std::vector<ShaderCompileDiagnostic> GetShaderCompileDiagnostics()
{
    auto& state = GetState();
    std::scoped_lock lock(state.mutex);
    return state.diagnostics;
}

// 指定したシェーダー (パス・エントリーポイント・ターゲットが一致するもの) の診断だけを消す。
// 再コンパイルが成功したとき、古いエラーを画面から外すために呼ぶ。
void ClearShaderCompileDiagnosticsFor(const std::string& path,
                                      const std::string& entryPoint,
                                      const std::string& target)
{
    auto& state = GetState();
    std::scoped_lock lock(state.mutex);
    std::erase_if(state.diagnostics, [&](const ShaderCompileDiagnostic& item) {
        return item.path == path && item.entryPoint == entryPoint && item.target == target;
    });
}

// 診断をすべて消す。
void ClearShaderCompileDiagnostics()
{
    auto& state = GetState();
    std::scoped_lock lock(state.mutex);
    state.diagnostics.clear();
}

} // namespace fbzz::renderer
