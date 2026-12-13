/// @file    RenderGraphDeclaration.cpp
/// @brief   RenderGraphDeclaration の実装 (パス・出力・資源の登録)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note レンダーグラフの「宣言」段階の実装。1 フレームの流れでは、各描画機能が「このパスはこのリソースを読み、これを書く」と
/// @note 登録していく最初の段で、ここに溜めた情報を Plan (実行順の決定) と Execute (実行) が後で使う。
#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>

#include <utility>

namespace fbzz::renderer {


void RenderGraphDeclaration::Clear()
{
    // 前フレームの宣言を全部捨てる。毎フレーム宣言し直す作りなので、フレームの先頭で呼ぶ。
    m_passes.clear();
    m_outputs.clear();
    m_resources.clear();
}

void RenderGraphDeclaration::AddPass(std::string_view name,
                                     std::initializer_list<std::string_view> reads,
                                     std::initializer_list<std::string_view> writes,
                                     RenderGraphExecuteFn execute)
{
    // パスを登録する短縮形 (読むリソース名の並びと書くリソース名の並び)。カリング可能なパスとして登録する。

    // allowCulling = true: どこにも使われない出力しか作らないパスは、Plan で実行から外してよい。
    AddPass(name, reads, writes, std::move(execute), true);
}

void RenderGraphDeclaration::AddPass(std::string_view name,
                                     std::initializer_list<std::string_view> reads,
                                     std::initializer_list<std::string_view> writes,
                                     RenderGraphExecuteFn execute,
                                     bool allowCulling)
{
    // 読み・書きの名前リストから、リソースの使い方 (アクセス) の一覧を組み立てて登録する版。
    // allowCulling が false のパスは、出力が使われなくても必ず実行される。
    std::vector<RenderResourceAccess> accesses;
    // push_back のたびに配列が拡張されないよう、必要な個数を先に確保する。
    accesses.reserve(reads.size() + writes.size());
    // 読むリソースを Read として、書くリソースを Write として並べる。
    for (std::string_view read : reads) {
        accesses.push_back({ std::string(read), RenderResourceUsage::Read });
    }
    for (std::string_view write : writes) {
        accesses.push_back({ std::string(write), RenderResourceUsage::Write });
    }
    // 組み立てたアクセス一覧で、本体の AddPass (一番下の版) に渡す。
    AddPass(name, std::move(accesses), std::move(execute), allowCulling);
}

void RenderGraphDeclaration::AddPass(std::string_view name,
                                     std::initializer_list<RenderResourceAccess> accesses,
                                     RenderGraphExecuteFn execute,
                                     bool allowCulling)
{
    // ReadWrite など、アクセスの種類を個別に指定したいときの版。initializer_list を vector に変えて本体へ渡すだけ。
    AddPass(name, std::vector<RenderResourceAccess>(accesses.begin(), accesses.end()),
            std::move(execute), allowCulling);
}

void RenderGraphDeclaration::AddPass(std::string_view name,
                                     std::vector<RenderResourceAccess> accesses,
                                     RenderGraphExecuteFn execute,
                                     bool allowCulling,
                                     GraphQueue queue)
{
    // 本体。パス名・リソースの使い方・実行関数・望むキューをまとめて 1 つのパスとして m_passes に積む。
    // 積んだ順が宣言順になり、Plan が依存関係を見て実行順を決めるときの元になる。
    RenderGraphPass pass;
    pass.name = name;
    pass.accesses = std::move(accesses);
    pass.execute = std::move(execute);
    pass.allowCulling = allowCulling;
    pass.queue = queue;
    m_passes.push_back(std::move(pass));
}

void RenderGraphDeclaration::DeclareResource(std::string_view name, const RenderGraphResourceDesc& desc)
{
    // リソース (テクスチャやバッファ) の性質を名前付きで登録する。パスのアクセス一覧に出てくる名前の実体の説明にあたる。
    // 同じ名前で呼ぶと上書きされる。
    RenderGraphResourceDesc stored = desc;
    // 加速構造 (レイトレーシング用のデータ構造) は、他のリソースとメモリを使い回す (エイリアシング) 対象にしない。
    if (stored.kind == RenderGraphResourceKind::AccelerationStructure) {
        stored.allowAliasing = false;
    }
    m_resources[std::string(name)] = stored;
}

void RenderGraphDeclaration::SetOutputs(std::initializer_list<std::string_view> outputs)
{
    // このフレームの最終出力 (画面に出すもの) のリソース名を、まとめて置き換えて指定する。
    // Plan は、ここから逆にたどって「最終結果に必要なパス」だけを残す。
    m_outputs.clear();
    m_outputs.reserve(outputs.size());
    for (std::string_view output : outputs) {
        m_outputs.push_back(std::string(output));
    }
}

void RenderGraphDeclaration::AddOutput(std::string_view name)
{
    // 最終出力のリソース名を 1 つ追加する。
    m_outputs.emplace_back(name);
}

bool RenderGraphDeclaration::IsImportedResource(const std::string& name) const
{
    // 名前のリソースが、グラフの外から持ち込まれたものか (外部リソースか、フレームをまたいで残るもの) を返す。
    // グラフ内のパス間だけで使う一時リソース (transient で external でない) は false。
    // 持ち込みのものは「フレーム開始時から中身がある」ものとして扱われ、書き手が居なくても読める (Planner の依存解析で使う)。
    auto it = m_resources.find(name);
    return it != m_resources.end() && (it->second.external || !it->second.transient);
}

} // namespace fbzz::renderer
