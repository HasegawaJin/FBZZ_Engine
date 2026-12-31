# @file    AgentBuild.ps1
# @brief   C++ と C# のビルド・検証を直列実行し、診断を file:line の 1 行へ畳む。
# @author  Hasegawa Jin
# @date    2026-09-17
#
# @note 人用の VcBuild.ps1 とは別。AI は生の MSBuild ログを文脈に入れるとエラーを見失うため要約と終了コードを返す。
# @note 終了コード: 0 = 成功 / 1 = コードのエラー (コンパイル・リンク・テスト失敗) / 2 = 環境の失敗・BUSY。
# @note VS 環境の作り方は VsEnvironment.ps1 と共有し、VS の場所を知るのは 1 か所に保つ。
# @see Docs/design/ai-verification-loop.md

# @note check <file...> [-Preset <p>]: 変更したファイルだけコンパイルする (リンクしない)。
# @note tidy <file...> は選んだ翻訳単位の可読性を clang-tidy で検査する。
# @note build <target...> [-Preset <p>] [-BuildDirectory <dir>]: エンジンまたは構成済み SDK consumer をビルドする。
# @note test [-Filter <regex>] [-Preset <p>]: ctest を回す。
# @note configure [-Preset <p>]: CMake を作り直す (GLOB に新規ファイルを載せる)。
# @note managed-build <csproj> [-ManagedOutputDirectory <dir>]: C# だけをビルドし、必要時は候補世代へ配置する。
# @note managed-test [csproj]: NuGet を使わない managed 検証 runner をビルドして実行する。
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [ValidateSet('check', 'tidy', 'build', 'test', 'configure', 'managed-build', 'managed-test')]
    [string] $Verb,

    [Parameter(Position = 1, ValueFromRemainingArguments = $true)]
    [string[]] $Items = @(),

    # @note 省略時は Visual Studio ビルドツリーの Development 構成を使う。
    [string] $Preset = '',

    # @note build のみ。リポジトリ内の構成済み Visual Studio consumer のビルド先を指定する。
    [string] $BuildDirectory = '',

    # @note managed-build のみ。Editor はロード中の DLL を上書きしない固有の世代ディレクトリを指定する。
    [string] $ManagedOutputDirectory = '',

    # @note ゲーム csproj の FbzzScriptApiPath を、Editor と共有する ScriptApi DLL へ固定する。
    [string] $ManagedApiPath = '',

    # @note 成功した MSBuild の評価済み入力を atomic replace し、Editor の依存監視へ渡す。
    [string] $ManagedInputManifest = '',

    # @note managed の調査時だけ MSBuild task / target 所要時間を全文ログへ追加する。
    [switch] $ManagedProfile,

    [string] $Filter = '',

    # @note 既定は警告の件数だけを出す。
    [switch] $ShowWarnings,

    # @note 超えた分の診断は件数だけ出す。
    [int] $MaxDiagnostics = 40
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$RepositoryRoot = Split-Path -Parent $PSScriptRoot
$IsInstalledSdk = Test-Path -LiteralPath (Join-Path $RepositoryRoot 'fbzz-sdk.toml') -PathType Leaf

# @note 日本語版 VS の CP932 出力は PowerShell 5.1 のパイプで化けるため、診断本文を英語へ固定する。
$env:VSLANG = '1033'
$env:DOTNET_CLI_UI_LANGUAGE = 'en'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

# @note CMakePresets.json の build preset に対応する。asan 以外の 3 構成は configure を共有する。
$BuildConfigurations = @{
    'development' = 'Development'
    'debug'       = 'Debug'
    'release'     = 'Release'
    'asan'        = 'Development'
}

function Write-Line([string] $text) { [Console]::Out.WriteLine($text) }

# @note 公開 SDK の同じ入口は外部ゲームの managed project だけを扱う。native 開発の configure/check/build はソースツリーに残す。
if ($IsInstalledSdk -and $Verb -notin @('managed-build', 'managed-test')) {
    Write-Line 'RESULT env-error native build/check/configure requires the FBZZ Engine source tree; the installed SDK supports managed-build/managed-test'
    exit 2
}
if ($IsInstalledSdk -and $Items.Count -ne 1) {
    Write-Line 'RESULT env-error installed SDK managed-build/managed-test requires one game csproj'
    exit 2
}

# @brief リポジトリ内の実在ディレクトリを絶対解決する。リンク経由の外部参照も拒否する。
function Resolve-RepositoryDirectory([string] $path, [ref] $reason) {
    try {
        $candidate = if ([System.IO.Path]::IsPathRooted($path)) { $path } else { Join-Path $RepositoryRoot $path }
        $resolved = [System.IO.Path]::GetFullPath($candidate).TrimEnd([char[]]'\/')
        $root = [System.IO.Path]::GetFullPath($RepositoryRoot).TrimEnd([char[]]'\/')
        if (-not ($resolved.Equals($root, [System.StringComparison]::OrdinalIgnoreCase) -or
            $resolved.StartsWith($root + [System.IO.Path]::DirectorySeparatorChar, [System.StringComparison]::OrdinalIgnoreCase))) {
            $reason.Value = "directory is outside repository: $resolved"
            return ''
        }
        if (-not (Test-Path -LiteralPath $resolved -PathType Container)) {
            $reason.Value = "directory is missing: $resolved"
            return ''
        }
        $directory = Get-Item -LiteralPath $resolved -Force
        while ($null -ne $directory) {
            if (($directory.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -ne 0) {
                $reason.Value = "linked directory is not supported: $($directory.FullName)"
                return ''
            }
            if ($directory.FullName.Equals($root, [System.StringComparison]::OrdinalIgnoreCase)) { return $resolved }
            $directory = $directory.Parent
        }
        $reason.Value = "directory does not resolve inside repository: $resolved"
    }
    catch { $reason.Value = "invalid directory '$path': $($_.Exception.Message)" }
    return ''
}

# @brief 使う preset を決める。明示された preset が未知なら exit 2。
function Resolve-Preset {
    if ([string]::IsNullOrWhiteSpace($Preset)) {
        return 'development'
    }

    $key = $Preset.ToLowerInvariant()
    if (-not $BuildConfigurations.ContainsKey($key)) {
        Write-Line "RESULT env-error unknown preset '$Preset' (known: $($BuildConfigurations.Keys -join ', '))"
        exit 2
    }
    return $key
}

$PresetKey = Resolve-Preset
$Configuration = $BuildConfigurations[$PresetKey]
# @note asan はメモリ破壊の検査つき。普段の成果物や SDK へ検査つきの DLL が混ざらないよう、ビルド先ごと分ける。
$UsesAddressSanitizer = $PresetKey -eq 'asan'
$ConfigurePreset = if ($UsesAddressSanitizer) { 'asan' } else { 'vs2026' }
$BinaryDirectory = Join-Path $RepositoryRoot $(if ($UsesAddressSanitizer) { 'build/AddressSanitizer' } else { 'build/VisualStudio' })

# @note consumer の指定は既存キャッシュの検査だけで受理し、Engine の自動 configure へ流さない。
$UsesBuildDirectory = $PSBoundParameters.ContainsKey('BuildDirectory')
if ($UsesBuildDirectory) {
    if ($Verb -ne 'build' -or [string]::IsNullOrWhiteSpace($BuildDirectory)) {
        Write-Line 'RESULT env-error -BuildDirectory requires build and a configured directory'
        exit 2
    }
    $directoryReason = ''
    $resolvedBuildDirectory = Resolve-RepositoryDirectory $BuildDirectory ([ref] $directoryReason)
    if ([string]::IsNullOrEmpty($resolvedBuildDirectory)) {
        Write-Line "RESULT env-error $directoryReason"
        exit 2
    }
    $cachePath = Join-Path $resolvedBuildDirectory 'CMakeCache.txt'
    if (-not (Test-Path -LiteralPath $cachePath -PathType Leaf) -or
        ((Get-Item -LiteralPath $cachePath -Force).Attributes -band [System.IO.FileAttributes]::ReparsePoint) -ne 0) {
        Write-Line "RESULT env-error configured CMakeCache.txt is missing or linked: $cachePath"
        exit 2
    }
    try { $cacheText = [System.IO.File]::ReadAllText($cachePath) }
    catch { Write-Line "RESULT env-error cannot read CMakeCache.txt: $cachePath"; exit 2 }
    $sourceMatch = [regex]::Match($cacheText, '(?m)^CMAKE_HOME_DIRECTORY:INTERNAL=([^\r\n]+)\r?$')
    $cacheDirectoryMatch = [regex]::Match($cacheText, '(?m)^CMAKE_CACHEFILE_DIR:INTERNAL=([^\r\n]+)\r?$')
    $generatorMatch = [regex]::Match($cacheText, '(?m)^CMAKE_GENERATOR:INTERNAL=([^\r\n]+)\r?$')
    $configurationMatch = [regex]::Match($cacheText, '(?m)^CMAKE_CONFIGURATION_TYPES:STRING=([^\r\n]+)\r?$')
    if (-not $sourceMatch.Success -or -not $cacheDirectoryMatch.Success -or
        -not $generatorMatch.Success -or -not $configurationMatch.Success) {
        Write-Line "RESULT env-error incomplete Visual Studio CMakeCache.txt: $cachePath"
        exit 2
    }
    $resolvedSourceDirectory = Resolve-RepositoryDirectory $sourceMatch.Groups[1].Value ([ref] $directoryReason)
    if ([string]::IsNullOrEmpty($resolvedSourceDirectory)) {
        Write-Line "RESULT env-error CMAKE_HOME_DIRECTORY $directoryReason"
        exit 2
    }
    $resolvedCacheDirectory = Resolve-RepositoryDirectory $cacheDirectoryMatch.Groups[1].Value ([ref] $directoryReason)
    if ([string]::IsNullOrEmpty($resolvedCacheDirectory) -or
        -not $resolvedCacheDirectory.Equals($resolvedBuildDirectory, [System.StringComparison]::OrdinalIgnoreCase)) {
        Write-Line 'RESULT env-error CMAKE_CACHEFILE_DIR does not match -BuildDirectory'
        exit 2
    }
    if ($generatorMatch.Groups[1].Value -notmatch '^Visual Studio \d+ ') {
        Write-Line 'RESULT env-error -BuildDirectory requires a Visual Studio CMake generator'
        exit 2
    }
    if ($Configuration -notin ($configurationMatch.Groups[1].Value -split ';')) {
        Write-Line "RESULT env-error configuration '$Configuration' is not configured in $resolvedBuildDirectory"
        exit 2
    }
    $BinaryDirectory = $resolvedBuildDirectory
}

$AgentDirectory = Join-Path $RepositoryRoot 'build/agent'
if ($IsInstalledSdk) {
    # @note SDK 自体を読み取り専用で配布できるよう、ログは対象ゲームの Library に置く。
    $sdkGameProject = if ([System.IO.Path]::IsPathRooted($Items[0])) { $Items[0] } else { Join-Path $RepositoryRoot $Items[0] }
    $sdkGameProject = [System.IO.Path]::GetFullPath($sdkGameProject)
    if ([System.IO.Path]::GetExtension($sdkGameProject) -ne '.csproj' -or -not (Test-Path -LiteralPath $sdkGameProject -PathType Leaf)) {
        Write-Line "RESULT env-error managed project is missing: $sdkGameProject"
        exit 2
    }
    $AgentDirectory = Join-Path ([System.IO.Path]::GetDirectoryName($sdkGameProject)) 'Library/ManagedBuild/agent'
}
New-Item -ItemType Directory -Force -Path $AgentDirectory | Out-Null
# @note ログは実行ごとに別ファイル。同じログを別プロセスが掴むと Set-Content で落ちるため。
# @note 最新の 1 本は last-<verb>.txt が指す。
$LogPath = Join-Path $AgentDirectory ("{0}-{1:yyyyMMdd-HHmmss}-{2}.log" -f $Verb, (Get-Date), $PID)
Set-Content -LiteralPath (Join-Path $AgentDirectory "last-$Verb.txt") -Value $LogPath -Encoding UTF8 -ErrorAction SilentlyContinue
Set-Content -LiteralPath $LogPath -Value "[AgentBuild] $Verb preset=$PresetKey $(Get-Date -Format o)" -Encoding UTF8

if ($Verb -notin @('managed-build', 'managed-test')) {
    . (Join-Path $PSScriptRoot 'VsEnvironment.ps1')
    try {
        Import-VisualStudioEnvironment
    }
    catch {
        Write-Line "RESULT env-error $($_.Exception.Message)"
        exit 2
    }
}
Set-Location -LiteralPath $RepositoryRoot

# @name 実行と診断の収集

$script:Errors = New-Object System.Collections.Generic.List[string]
$script:Warnings = New-Object System.Collections.Generic.List[string]
$script:Seen = New-Object 'System.Collections.Generic.HashSet[string]'
$script:EditorLocked = $false
$script:TreeContended = $false

function ConvertTo-RepoPath([string] $path) {
    $normalized = $path.Trim().Replace('\', '/')
    $root = $RepositoryRoot.Replace('\', '/').TrimEnd('/') + '/'
    if ($normalized.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $normalized.Substring($root.Length)
    }
    return $normalized
}

function Add-Diagnostic([string] $severity, [string] $text) {
    if (-not $script:Seen.Add("$severity|$text")) { return }
    if ($severity -eq 'ERROR') { $script:Errors.Add($text) } else { $script:Warnings.Add($text) }
}

# @brief managed stamp/receipt を streaming SHA256 で検証する。
# @note Editor child の PSModulePath/autoload に依存しない。入力の日時・内容は変更せず、読めない入力を hash 不一致として許可しない。
function Get-ManagedContentHash([string] $path) {
    $stream = $null
    $algorithm = $null
    try {
        $stream = [System.IO.File]::Open($path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::Read)
        $algorithm = [System.Security.Cryptography.SHA256]::Create()
        return [System.BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-', '')
    }
    catch {
        Add-Diagnostic 'ERROR' "$(ConvertTo-RepoPath $path) FBZZ0102 Managed input could not be hashed: $($_.Exception.Message)"
        return $null
    }
    finally {
        if ($null -ne $algorithm) { $algorithm.Dispose() }
        if ($null -ne $stream) { $stream.Dispose() }
    }
}

$script:CompiledNames = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)

# @brief 全 verb と外部コマンドの入口で test 診断の一時文脈を初期化する。
function Reset-TestDiagnosticContext {
    $script:ActiveTestName = ''
    $script:InCtestFailureFooter = $false
}
Reset-TestDiagnosticContext

# @brief MSVC / MSBuild / CMake / gtest の 1 行を分類する。対象外の行は捨てる。
function Read-DiagnosticLine([string] $line) {
    # @note 末尾の .vcxproj 注記はプロジェクトごとに同じ診断を重複させるので落とす。
    $text = $line -replace '\s+\[[^\]]+\.(vcxproj|csproj)\]\s*$', ''
    if ($Verb -eq 'tidy' -and $text -match '^\s*(?<file>.+?):(?<line>\d+):(?<col>\d+): (?<sev>warning|(?:fatal )?error): (?<msg>.*) \[(?<check>[^\]]+)\]$') {
        $location = "$(ConvertTo-RepoPath $Matches.file):$($Matches.line):$($Matches.col)"
        $severity = if ($Matches.sev -eq 'warning') { 'WARN' } else { 'ERROR' }
        Add-Diagnostic $severity "$location $($Matches.check) $($Matches.msg)"
        return
    }
    # @note abort は gtest FAILED 行まで到達しない。実行中の test と ctest failure footer も記録する。
    if ($text -match '^\s*(?:\[\s*RUN\s*\]\s+|Start\s+\d+:\s+)(?<name>\S+)') {
        $script:ActiveTestName = $Matches.name
        return
    }
    if ($text -match '^\s*The following tests FAILED:') { $script:InCtestFailureFooter = $true; return }
    if ($script:InCtestFailureFooter -and $text -match '^\s*\d+\s*-\s*(?<name>.+?)\s+\((?<status>[^)]+)\)') {
        if ($Matches.status -notmatch '^(Passed|Skipped)$') { Add-Diagnostic 'ERROR' "test FAILED $($Matches.name.Trim())" }
        return
    }
    if ($text -match '^\s*Assertion failed:\s*(?<expression>.*),\s*file\s+(?<file>.+),\s*line\s+(?<line>\d+)\s*$') {
        Add-Diagnostic 'ERROR' "$(ConvertTo-RepoPath $Matches.file):$($Matches.line) ASSERT $($Matches.expression)"
        if ($script:ActiveTestName) { Add-Diagnostic 'ERROR' "test FAILED $script:ActiveTestName" }
        return
    }
    if ($text -match '^\s*Assertion failed:\s*(?<expression>.+)$') {
        Add-Diagnostic 'ERROR' "native ASSERT $($Matches.expression)"
        if ($script:ActiveTestName) { Add-Diagnostic 'ERROR' "test FAILED $script:ActiveTestName" }
        return
    }

    # @note 別のビルドと出力を奪い合った印。分類はこの後も通常どおり続ける。
    # @note C1083 は include 欠落と同じ番号なので Permission denied のときだけ拾う。
    if ($text -match 'being used by another process|\b(C1041|MSB3491|MSB3026|MSB3027|LNK1104)\b|C1083.*Permission denied') {
        $script:TreeContended = $true
    }

    # @note /v:m の MSBuild は TU 名を 1 行ずつ出す。check が何もコンパイルせず成功しないための照合に使う。
    if ($text -match '^\s+(?<name>[\w.\-]+\.(cpp|cxx|cc|c))\s*$') {
        [void]$script:CompiledNames.Add($Matches.name)
        return
    }

    if ($text -match '^\s*(?<file>[A-Za-z]:[^()]+?)\((?<line>\d+)(,(?<col>\d+))?\)\s*:\s*(?<sev>fatal error|error|warning)\s+(?<code>[A-Z]+\d+)\s*:\s*(?<msg>.*)$') {
        $location = "$(ConvertTo-RepoPath $Matches.file):$($Matches.line)"
        if ($Matches.ContainsKey('col')) { $location += ":$($Matches.col)" }
        $severity = if ($Matches.sev -eq 'warning') { 'WARN' } else { 'ERROR' }
        Add-Diagnostic $severity "$location $($Matches.code) $($Matches.msg.Trim())"
        return
    }
    # @note gtest の失敗位置: "C:\...\FooTests.cpp(42): error: Expected equality ..."
    if ($text -match '^\s*(?<file>[A-Za-z]:[^()]+?)\((?<line>\d+)\)\s*:\s*error:\s*(?<msg>.*)$') {
        Add-Diagnostic 'ERROR' "$(ConvertTo-RepoPath $Matches.file):$($Matches.line) TEST $($Matches.msg.Trim())"
        return
    }
    # @note リンカー: "Foo.obj : error LNK2019: ..." / "LINK : fatal error LNK1168: ..."
    if ($text -match '^\s*(?<obj>[^:]+?)\s*:\s*(?<sev>fatal error|error|warning)\s+(?<code>LNK\d+)\s*:\s*(?<msg>.*)$') {
        if ($Matches.code -eq 'LNK1168') { $script:EditorLocked = $true }
        $severity = if ($Matches.sev -eq 'warning') { 'WARN' } else { 'ERROR' }
        Add-Diagnostic $severity "$([System.IO.Path]::GetFileName($Matches.obj.Trim())) $($Matches.code) $($Matches.msg.Trim())"
        return
    }
    if ($text -match '^\s*(?<file>[^:]+)\s*:\s*(fatal error|error)\s+(?<code>(C|D|MSB)\d+)\s*:\s*(?<msg>.*)$') {
        Add-Diagnostic 'ERROR' "$(ConvertTo-RepoPath $Matches.file) $($Matches.code) $($Matches.msg.Trim())"
        return
    }
    if ($text -match '^\s*(?<file>.+?)\s*:\s*(?<sev>error|warning)\s+(?<code>(CS|NETSDK|MSB|NU|FBZZ)\d+)\s*:\s*(?<msg>.*)$') {
        $severity = if ($Matches.sev -eq 'warning') { 'WARN' } else { 'ERROR' }
        Add-Diagnostic $severity "$(ConvertTo-RepoPath $Matches.file) $($Matches.code) $($Matches.msg.Trim())"
        return
    }
    # @note custom MSBuild task は code を付けない診断も出す。MSBUILD は分類名で、元ログに無い error code を捏造しない。
    if ($text -match '^\s*(?<file>.+?)(?:\((?<line>\d+)(?:,(?<col>\d+))?\))?\s*:\s*(?<sev>error|warning)\s*:\s*(?<msg>.*)$') {
        $location = ConvertTo-RepoPath $Matches.file.Trim()
        if ($Matches.ContainsKey('line')) { $location += ":$($Matches.line)" }
        if ($Matches.ContainsKey('col')) { $location += ":$($Matches.col)" }
        $severity = if ($Matches.sev -eq 'warning') { 'WARN' } else { 'ERROR' }
        Add-Diagnostic $severity "$location MSBUILD $($Matches.msg.Trim())"
        return
    }
    if ($text -match '^\[FAIL\]\s*(?<msg>.+)$') {
        Add-Diagnostic 'ERROR' "managed TEST $($Matches.msg)"
        return
    }
    if ($text -match '^CMake Error at (?<where>[^:]+):(?<line>\d+)') {
        Add-Diagnostic 'ERROR' "$(ConvertTo-RepoPath $Matches.where):$($Matches.line) CMAKE $text"
        return
    }
    if ($text -match '^\[\s+FAILED\s+\]\s+(?<name>\S+\.\S+)') {
        Add-Diagnostic 'ERROR' "test FAILED $($Matches.name)"
        return
    }
}

# @brief 外部コマンドを回し、全行をログへ、診断行を分類器へ流す。
# @return 外部コマンドの終了コード。
function Invoke-Logged([string] $exe, [string[]] $arguments) {
    Reset-TestDiagnosticContext
    Add-Content -LiteralPath $LogPath -Value "> $exe $($arguments -join ' ')" -Encoding UTF8
    $writer = New-Object System.IO.StreamWriter($LogPath, $true, (New-Object System.Text.UTF8Encoding($false)))
    # @note PowerShell 5.1 は Stop のまま native の stderr を 2>&1 で拾うと最初の 1 行で例外にする。
    $ErrorActionPreference = 'Continue'
    try {
        & $exe @arguments 2>&1 | ForEach-Object {
            $line = "$_"
            $writer.WriteLine($line)
            Read-DiagnosticLine $line
        }
    }
    finally {
        $writer.Dispose()
    }
    return $LASTEXITCODE
}

function Invoke-Configure {
    Write-Line "[AgentBuild] configure preset=$PresetKey"
    return (Invoke-Logged 'cmake' @('--preset', $ConfigurePreset))
}

# @brief 収集した診断と HINT を出し、最後に RESULT 行を 1 行出す。
# @param extra RESULT 行へ足す key=value (stage= / units= / targets=)。
function Write-Summary([int] $exitCode, [string] $extra = '') {
    $shown = 0
    foreach ($entry in $script:Errors) {
        if ($shown -ge $MaxDiagnostics) { break }
        Write-Line "ERROR $entry"
        $shown++
    }
    if ($script:Errors.Count -gt $shown) { Write-Line "... $($script:Errors.Count - $shown) more errors (see log)" }
    if ($ShowWarnings -or $Verb -eq 'tidy') {
        $shownWarnings = 0
        foreach ($entry in $script:Warnings) {
            if ($shownWarnings -ge $MaxDiagnostics) { break }
            Write-Line "WARN $entry"
            $shownWarnings++
        }
    }
    if ($script:EditorLocked) {
        Write-Line 'HINT LNK1168: a running FBZZEditor / test exe holds the output file. Use check (compile only) or ask the user to close it'
    }
    if ($script:TreeContended) {
        Write-Line 'HINT CONTENDED: another build probably contended for the same output. Do not change the code. Ask the user to check the running build, and rerun the same command once after it finishes'
    }
    $status = if ($exitCode -eq 0 -and $script:Errors.Count -eq 0) { 'ok' } else { 'failed' }
    Write-Line "RESULT $status errors=$($script:Errors.Count) warnings=$($script:Warnings.Count) preset=$PresetKey $extra log=$(ConvertTo-RepoPath $LogPath)"
}

# @name check: ファイル → 所有 .vcxproj → ClCompile

# @brief 生成済み .vcxproj を走査し、小文字化した TU の絶対パス → 所有 .vcxproj の表を作る。
function Get-ProjectIndex {
    $index = @{}
    $projects = Get-ChildItem -LiteralPath $BinaryDirectory -Recurse -Filter '*.vcxproj' -File |
        Where-Object { $_.BaseName -notin @('ALL_BUILD', 'ZERO_CHECK', 'INSTALL', 'RUN_TESTS', 'PACKAGE') }
    foreach ($project in $projects) {
        $content = [System.IO.File]::ReadAllText($project.FullName)
        foreach ($match in [regex]::Matches($content, '<ClCompile Include="([^"]+)"')) {
            $key = $match.Groups[1].Value.Replace('/', '\').ToLowerInvariant()
            if (-not $index.ContainsKey($key)) { $index[$key] = $project.FullName }
        }
    }
    return $index
}

# @brief ヘッダーを include している .cpp を Projects/ から探す。
# @return 同名 .cpp を優先した最大 3 本の絶対パス。
function Find-Includers([string] $headerPath) {
    $relative = ConvertTo-RepoPath $headerPath
    $specs = New-Object System.Collections.Generic.List[string]
    if ($relative -match '/include/(?<spec>.+)$') { $specs.Add($Matches.spec) }
    if ($relative -match '/src/(?<spec>.+)$') { $specs.Add($Matches.spec) }
    $specs.Add([System.IO.Path]::GetFileName($relative))

    $sameName = [System.IO.Path]::ChangeExtension($headerPath, '.cpp')
    $result = New-Object System.Collections.Generic.List[string]
    if (Test-Path -LiteralPath $sameName) { $result.Add((Resolve-Path -LiteralPath $sameName).Path) }

    $pattern = '#\s*include\s*[<"]([^<>"]*/)?(' + (($specs | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')[>"]'
    $candidates = Get-ChildItem -LiteralPath (Join-Path $RepositoryRoot 'Projects') -Recurse -Filter '*.cpp' -File |
        Where-Object { $_.FullName -notmatch '\\node_modules\\|\\dist\\|\\out\\' }
    foreach ($candidate in $candidates) {
        if ($result.Count -ge 3) { break }
        if ($result -contains $candidate.FullName) { continue }
        if (Select-String -LiteralPath $candidate.FullName -Pattern $pattern -Quiet) { $result.Add($candidate.FullName) }
    }
    return , $result
}

# @brief 生成済みプロジェクトの定義と include パスを使い、指定した翻訳単位だけを解析する。
# @see https://learn.microsoft.com/cpp/code-quality/clang-tidy Visual Studio の Clang-Tidy
function Invoke-ClangTidy([string] $project, $units) {
    $result = 0
    foreach ($unit in $units) {
        Write-Line "[AgentBuild] clang-tidy $(ConvertTo-RepoPath $unit)"
        $arguments = @($project, '/t:SelectClCompile;ClangTidy', "/p:SelectedFiles=$unit",
            "/p:Configuration=$Configuration", '/p:Platform=x64', '/p:SelectedFilesBuildPCH=false',
            '/p:ClangTidyChecks=', '/nologo', '/v:m', '/m:1')
        if ((Invoke-Logged 'msbuild' $arguments) -ne 0) { $result = 1 }
    }
    return $result
}

# @note check は従来どおり対象外をスキップする。明示した解析対象が欠けた tidy は成功扱いにしない。
function Write-SkippedUnit([string] $path, [string] $reason) {
    if ($Verb -eq 'tidy') { Add-Diagnostic 'ERROR' "$path NOT-ANALYZED $reason" }
    else { Write-Line "SKIP $path ($reason)" }
}

# @brief 指定ファイルを所有プロジェクトに対応付け、コンパイルまたは静的解析を実行する。
function Invoke-Check {
    if ($Items.Count -eq 0) {
        Write-Line "RESULT env-error $Verb requires files"
        exit 2
    }
    if (-not (Test-Path -LiteralPath (Join-Path $BinaryDirectory 'CMakeCache.txt'))) {
        if ((Invoke-Configure) -ne 0) { Write-Summary 1 'stage=configure'; exit 2 }
    }

    $units = New-Object System.Collections.Generic.List[string]
    $unitPaths = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($item in $Items) {
        $full = if ([System.IO.Path]::IsPathRooted($item)) { $item } else { Join-Path $RepositoryRoot $item }
        if (-not (Test-Path -LiteralPath $full -PathType Leaf)) { Write-SkippedUnit $item 'not found'; continue }
        $full = (Resolve-Path -LiteralPath $full).Path
        $extension = [System.IO.Path]::GetExtension($full).ToLowerInvariant()
        if ($extension -in @('.cpp', '.cc', '.cxx', '.c')) {
            if ($unitPaths.Add($full)) { $units.Add($full) }
        }
        elseif ($extension -in @('.hpp', '.h', '.inl')) {
            $includers = Find-Includers $full
            if ($includers.Count -eq 0) { Write-SkippedUnit $item 'no .cpp includes it'; continue }
            foreach ($unit in $includers) {
                if ($unitPaths.Add($unit)) { $units.Add($unit) }
            }
            Write-Line "[AgentBuild] $(ConvertTo-RepoPath $full) -> $(( $includers | ForEach-Object { ConvertTo-RepoPath $_ }) -join ', ')"
        }
        else {
            Write-SkippedUnit $item 'not a C++ source'
        }
    }
    if ($units.Count -eq 0) {
        Write-Summary 0 'units=0'
        if ($script:Errors.Count -gt 0) { exit 1 }
        exit 0
    }

    $index = Get-ProjectIndex
    $missing = @($units | Where-Object { -not $index.ContainsKey($_.ToLowerInvariant()) })
    if ($missing.Count -gt 0) {
        # @note GLOB_RECURSE CONFIGURE_DEPENDS は configure し直すまで新規ファイルを知らない。
        Write-Line "[AgentBuild] $($missing.Count) file(s) not in any project; re-configuring"
        if ((Invoke-Configure) -ne 0) { Write-Summary 1 'stage=configure'; exit 1 }
        $index = Get-ProjectIndex
    }

    $byProject = @{}
    foreach ($unit in $units) {
        $key = $unit.ToLowerInvariant()
        if (-not $index.ContainsKey($key)) { Write-SkippedUnit (ConvertTo-RepoPath $unit) 'not compiled by any target'; continue }
        $project = $index[$key]
        if (-not $byProject.ContainsKey($project)) { $byProject[$project] = New-Object System.Collections.Generic.List[string] }
        $byProject[$project].Add($unit)
    }

    $exitCode = 0
    foreach ($project in $byProject.Keys) {
        if ($Verb -eq 'tidy') {
            $code = Invoke-ClangTidy $project $byProject[$project]
            if ($code -ne 0) { $exitCode = 1 }
            continue
        }
        $selected = New-Object System.Collections.Generic.List[string]
        $selected.AddRange($byProject[$project])
        # @note PCH がまだ無いツリーでは、PCH 生成用の TU も先頭に選ばないと C1083 で止まる。
        $projectName = [System.IO.Path]::GetFileNameWithoutExtension($project)
        $pchOutput = Join-Path (Split-Path -Parent $project) "$projectName.dir/$Configuration/cmake_pch.pch"
        if (-not (Test-Path -LiteralPath $pchOutput)) {
            $content = [System.IO.File]::ReadAllText($project)
            foreach ($match in [regex]::Matches($content, '<ClCompile Include="([^"]+cmake_pch\.cxx)"')) {
                $selected.Insert(0, $match.Groups[1].Value)
            }
        }
        Write-Line "[AgentBuild] compile $projectName ($($byProject[$project].Count) file(s)) config=$Configuration"
        # @note SelectedFiles は応答ファイル経由で渡す。コマンドラインの /p: は ';' をプロパティ区切りと読み (MSB1006)、
        # @note %3B も解かれず 1 本の存在しないパスになる。応答ファイル内の引用符付きの値だけが ';' 区切りで渡る。
        $responseFile = Join-Path $AgentDirectory "check-$projectName.rsp"
        $responseLines = @(
            "`"$project`"", '/t:ClCompile', "/p:Configuration=$Configuration", '/p:Platform=x64',
            "/p:SelectedFiles=`"$($selected -join ';')`"", '/nologo', '/v:m', '/m:1')
        [System.IO.File]::WriteAllLines($responseFile, $responseLines, (New-Object System.Text.UTF8Encoding($false)))
        # @note Only this project's invocation can prove its requested units compiled.
        $script:CompiledNames.Clear()
        $code = Invoke-Logged 'msbuild' @("@$responseFile")
        if ($code -ne 0) { $exitCode = 1 }
        foreach ($unit in $byProject[$project]) {
            if (-not $script:CompiledNames.Contains([System.IO.Path]::GetFileName($unit))) {
                Add-Diagnostic 'ERROR' "$(ConvertTo-RepoPath $unit) NOT-COMPILED MSBuild did not select this TU (unity build / exclusion settings / path mismatch)"
                $exitCode = 1
            }
        }
    }
    Write-Summary $exitCode "units=$($units.Count)"
    if ($exitCode -ne 0 -or $script:Errors.Count -gt 0) { exit 1 }
    exit 0
}

# @name build / test / configure

# @brief Items のターゲットを cmake --build でビルドする (リンクまで行う)。
function Invoke-Build {
    if ($Items.Count -eq 0) {
        Write-Line 'RESULT env-error build requires a target (for example FBZZEditorLauncher)'
        exit 2
    }
    if (-not (Test-Path -LiteralPath (Join-Path $BinaryDirectory 'CMakeCache.txt'))) {
        if ($UsesBuildDirectory) {
            Write-Line 'RESULT env-error consumer CMakeCache.txt disappeared; configure it before building'
            exit 2
        }
        if ((Invoke-Configure) -ne 0) { Write-Summary 1 'stage=configure'; exit 2 }
    }
    $arguments = New-Object System.Collections.Generic.List[string]
    $arguments.AddRange([string[]]@('--build', $BinaryDirectory, '--config', $Configuration, '--parallel', '1'))
    foreach ($target in $Items) { $arguments.AddRange([string[]]@('--target', $target)) }
    $arguments.AddRange([string[]]@('--', '/nologo', '/v:m'))
    Write-Line "[AgentBuild] build $($Items -join ' ') config=$Configuration"
    $code = Invoke-Logged 'cmake' $arguments.ToArray()
    Write-Summary $code "targets=$($Items -join ',')"
    if ($code -ne 0 -or $script:Errors.Count -gt 0) { exit 1 }
    exit 0
}

function Invoke-Test {
    $arguments = New-Object System.Collections.Generic.List[string]
    # @note 検査つきのナビメッシュの生成は 1 件で数分かかる (Release は 20 秒)。上限を延ばし、テストごとに別プロセスなので並列で走らせる。
    $timeoutSeconds = if ($UsesAddressSanitizer) { '900' } else { '60' }
    $arguments.AddRange([string[]]@('--test-dir', $BinaryDirectory, '-C', $Configuration, '--output-on-failure', '--timeout', $timeoutSeconds, '--no-tests=error'))
    # @note ビルド道具と C# の検査は C++ のメモリを使わない。普段の構成で確かめるので、検査つきでは繰り返さない。
    if ($UsesAddressSanitizer) { $arguments.AddRange([string[]]@('--parallel', '8', '--label-exclude', '^(Build|Managed)$')) }
    if (-not [string]::IsNullOrWhiteSpace($Filter)) { $arguments.AddRange([string[]]@('-R', $Filter)) }
    Write-Line "[AgentBuild] ctest config=$Configuration filter=$Filter"
    $code = Invoke-Logged 'ctest' $arguments.ToArray()
    Write-Summary $code
    if ($code -ne 0 -or $script:Errors.Count -gt 0) { exit 1 }
    exit 0
}

# @brief SDK の workload resolver を使わず、通常の SDK-style C# プロジェクトをビルドする。
# @note 内容 stamp を CoreCompile の入力へ足し、mtime を保持した変更でも通常の増分ビルドを無効化する。
# @see https://learn.microsoft.com/dotnet/core/tools/dotnet-build dotnet build
# @see https://github.com/dotnet/roslyn/blob/main/src/Compilers/Core/MSBuildTask/Microsoft.CSharp.Core.targets CoreCompile / CustomAdditionalCompileInputs
function Invoke-ManagedBuild([string] $project, [string] $outputDirectory = '') {
    $arguments = New-Object System.Collections.Generic.List[string]
    $managedConfiguration = if ($Configuration -eq 'Release') { 'Release' } else { 'Debug' }
    $arguments.AddRange([string[]]@('build', $project, '--configuration', $managedConfiguration,
        '--nologo', '--verbosity', 'minimal', '-m:1', '-nodeReuse:false',
        '-p:MSBuildEnableWorkloadResolver=false', '-p:UseSharedCompilation=false', '-p:Platform=AnyCPU'))
    $arguments.Add("-p:FbzzBuildConfiguration=$Configuration")
    if ($ManagedProfile) { $arguments.Add('-clp:PerformanceSummary') }
    if (-not [string]::IsNullOrWhiteSpace($ManagedApiPath)) {
        $apiPath = [System.IO.Path]::GetFullPath($ManagedApiPath)
        if (-not (Test-Path -LiteralPath $apiPath -PathType Leaf)) {
            Write-Line "RESULT env-error managed ScriptApi is missing: $apiPath"
            exit 2
        }
        $arguments.Add("-p:FbzzScriptApiPath=$apiPath")
    }
    $env:MSBuildEnableWorkloadResolver = 'false'
    $env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
    Write-Line "[AgentBuild] managed-build $(ConvertTo-RepoPath $project) config=$managedConfiguration"
    # @note Roslyn analyzer と compiler は同じ固定 SDK で動かす。ゲーム csproj は絶対パスのまま渡す。
    $sdkSelectionDirectory = Join-Path $RepositoryRoot 'Projects/Managed'
    if (-not (Test-Path -LiteralPath (Join-Path $sdkSelectionDirectory 'global.json') -PathType Leaf)) {
        Write-Line 'RESULT env-error managed SDK selection global.json is missing from the FBZZ package'
        return 2
    }
    Push-Location $sdkSelectionDirectory
    try {
        $stageWatch = [System.Diagnostics.Stopwatch]::StartNew()
        $taskAssembly = Join-Path $RepositoryRoot "bin/$Configuration/Managed/Fbzz.ManagedBuildTasks.dll"
        if (-not $IsInstalledSdk) {
            $taskProject = Join-Path $sdkSelectionDirectory 'Fbzz.ManagedBuildTasks/Fbzz.ManagedBuildTasks.csproj'
            $taskOutput = Join-Path $AgentDirectory "ManagedBuildTasks/$managedConfiguration"
            $taskAssembly = Join-Path $taskOutput 'Fbzz.ManagedBuildTasks.dll'
            $taskStamp = Join-Path $taskOutput 'inputs.txt'
            $taskInputs = @(Get-ChildItem -LiteralPath (Split-Path -Parent $taskProject) -File | Where-Object { $_.Extension -in @('.cs', '.csproj', '.targets') } | Sort-Object FullName)
            $taskInputs += Get-Item -LiteralPath (Join-Path $sdkSelectionDirectory 'Directory.Build.props'), (Join-Path $sdkSelectionDirectory 'global.json')
            $taskInputs += Get-Item -LiteralPath (Join-Path $sdkSelectionDirectory 'Authoring/ManagedStarter/Fbzz.ScriptBuild.props')
            $taskVersions = New-Object 'System.Collections.Generic.List[string]'
            foreach ($taskInput in $taskInputs) {
                $hash = Get-ManagedContentHash $taskInput.FullName
                if ($null -eq $hash) { return 1 }
                $taskVersions.Add("$($taskInput.FullName)|$hash")
            }
            $taskVersion = [string]::Join("`n", $taskVersions.ToArray())
            if (-not [System.IO.File]::Exists($taskAssembly) -or -not [System.IO.File]::Exists($taskStamp) -or [System.IO.File]::ReadAllText($taskStamp) -cne $taskVersion) {
                # @note task の obj は C++ ビルドの FBZZManagedHost と共有する。作り直すときだけ共有の入口を取る。
                if (Test-GameManagedBuild) { Enter-SharedBuild }
                Write-Line 'STAGE managed-build-tasks state=running'
                $bootstrapCode = Invoke-Logged 'dotnet' @('build', $taskProject, '--configuration', $managedConfiguration,
                    '--output', $taskOutput, '--no-incremental', '--nologo', '--verbosity', 'minimal', '-m:1', '-nodeReuse:false',
                    '-p:MSBuildEnableWorkloadResolver=false', '-p:UseSharedCompilation=false', '-p:Platform=AnyCPU')
                if ($bootstrapCode -ne 0) { return $bootstrapCode }
                [System.IO.File]::WriteAllText($taskStamp, $taskVersion, (New-Object System.Text.UTF8Encoding($false)))
                Write-Line 'STAGE managed-build-tasks state=completed'
            }
        }
        if (-not [System.IO.File]::Exists($taskAssembly)) {
            Add-Diagnostic 'ERROR' "managed BUILD_TASKS_MISSING SDK build task assembly is missing: $taskAssembly"
            return 2
        }
        $targetsPath = Join-Path ([System.IO.Path]::GetDirectoryName($taskAssembly)) 'ManagedIncremental.targets'
        if (-not [System.IO.File]::Exists($targetsPath)) {
            Add-Diagnostic 'ERROR' "managed BUILD_TARGETS_MISSING SDK incremental targets are missing: $targetsPath"
            return 2
        }
        $inputsPath = [System.IO.Path]::ChangeExtension($LogPath, '.managed.inputs')
        $receiptPath = [System.IO.Path]::ChangeExtension($LogPath, '.managed.receipt')
        # @note targets 自身の内容と日時は固定し、ビルドごとの候補パスで CoreCompile を無効化しない。

        $arguments.Add("-p:CustomAfterMicrosoftCommonTargets=$targetsPath")
        $arguments.Add("-p:FbzzManagedBuildTasksPath=$taskAssembly")
        $arguments.Add("-p:FbzzManagedInputManifest=$inputsPath")
        $arguments.Add("-p:FbzzManagedInputReceipt=$receiptPath")
        $arguments.Add("-p:FbzzManagedRootProject=$project")
        $candidateDirectory = if ([string]::IsNullOrWhiteSpace($outputDirectory)) { '' } else { $outputDirectory + '.pending' }
        if (-not [string]::IsNullOrWhiteSpace($outputDirectory) -and
            ((Test-Path -LiteralPath $outputDirectory) -or (Test-Path -LiteralPath $candidateDirectory))) {
            Add-Diagnostic 'ERROR' "managed CANDIDATE_EXISTS Candidate directory must be new: $outputDirectory"
            return 1
        }
        $arguments.Add("-p:FbzzManagedCandidateDirectory=$candidateDirectory")
        Write-Line 'STAGE managed-compile state=running'
        $code = Invoke-Logged 'dotnet' $arguments.ToArray()
        Write-Line "STAGE managed-compile state=completed elapsedMs=$($stageWatch.ElapsedMilliseconds) exitCode=$code"
        if ($code -eq 0) {
            Write-Line 'STAGE managed-verify-inputs state=running'
            if (-not [System.IO.File]::Exists($receiptPath)) { $code = 1 }
            else {
                foreach ($line in [System.IO.File]::ReadAllLines($receiptPath) | Sort-Object -Unique) {
                    $parts = $line.Split('|')
                    if ($parts.Count -lt 2) { $code = 1; break }
                    if ($parts[0] -eq 'M') {
                        if ([System.IO.File]::Exists($parts[1])) { $code = 1; break }
                    } elseif ($parts[0] -eq 'H' -and $parts.Count -eq 3) {
                        if (-not [System.IO.File]::Exists($parts[1]) -or (Get-ManagedContentHash $parts[1]) -cne $parts[2]) { $code = 1; break }
                    } else { $code = 1; break }
                }
            }
            if ($code -ne 0) { Add-Diagnostic 'ERROR' 'managed FBZZ0102 Managed inputs changed during compilation; retry the latest source version.' }
            Write-Line "STAGE managed-verify-inputs state=completed exitCode=$code"
        }
        if ($code -eq 0 -and -not [string]::IsNullOrWhiteSpace($candidateDirectory)) {
            [System.IO.Directory]::Move($candidateDirectory, $outputDirectory)
        }
        if ($code -ne 0 -and -not [string]::IsNullOrWhiteSpace($candidateDirectory) -and [System.IO.Directory]::Exists($candidateDirectory)) {
            # @note 自分が作成した候補の staging だけを消し、最終成果物や既存世代へ再帰操作をしない。
            $resolvedCandidate = [System.IO.Path]::GetFullPath($candidateDirectory)
            $expectedCandidate = [System.IO.Path]::GetFullPath($outputDirectory) + '.pending'
            if ($resolvedCandidate.Equals($expectedCandidate, [System.StringComparison]::OrdinalIgnoreCase) -and
                -not $resolvedCandidate.Equals([System.IO.Path]::GetPathRoot($resolvedCandidate), [System.StringComparison]::OrdinalIgnoreCase)) {
                Remove-Item -LiteralPath $resolvedCandidate -Recurse -Force
            }
        }
        if ($code -eq 0 -and -not [string]::IsNullOrWhiteSpace($ManagedInputManifest)) {
            if (-not (Test-Path -LiteralPath $inputsPath -PathType Leaf)) {
                Add-Diagnostic 'ERROR' 'managed INPUT_MANIFEST_MISSING MSBuild did not report evaluated inputs'
                return 1
            }
            $manifestPath = [System.IO.Path]::GetFullPath($ManagedInputManifest)
            [void][System.IO.Directory]::CreateDirectory([System.IO.Path]::GetDirectoryName($manifestPath))
            $pendingManifest = $manifestPath + '.pending'
            [System.IO.File]::WriteAllLines($pendingManifest, [string[]]([System.IO.File]::ReadAllLines($inputsPath) | Sort-Object -Unique), (New-Object System.Text.UTF8Encoding($false)))
            # @note 派生 manifest は pending と同じ親の権限を使い、sandbox が拒む ACL metadata の merge を要求しない。
            # @see https://learn.microsoft.com/dotnet/api/system.io.file.replace ignoreMetadataErrors
            if ([System.IO.File]::Exists($manifestPath)) { [System.IO.File]::Replace($pendingManifest, $manifestPath, [NullString]::Value, $true) }
            else { [System.IO.File]::Move($pendingManifest, $manifestPath) }
        }
        return $code
    }
    finally { Pop-Location }
}

# @brief managed project の検証と実行を既存の診断・排他契約へ接続する。
function Invoke-Managed {
    if ($null -eq (Get-Command 'dotnet' -ErrorAction SilentlyContinue)) {
        Write-Line 'RESULT env-error .NET SDK is missing; install the SDK required by the managed project'
        exit 2
    }
    $project = if ($Items.Count -eq 0 -and $Verb -eq 'managed-test') {
        Join-Path $RepositoryRoot 'Projects/Managed/Fbzz.ManagedTests/Fbzz.ManagedTests.csproj'
    } elseif ($Items.Count -eq 1) {
        $Items[0]
    } else {
        Write-Line 'RESULT env-error managed-build requires one csproj; managed-test accepts zero or one csproj'
        exit 2
    }
    $project = Resolve-ManagedProject $project
    if ([System.IO.Path]::GetExtension($project) -ne '.csproj' -or -not (Test-Path -LiteralPath $project -PathType Leaf)) {
        Write-Line "RESULT env-error managed project is missing: $project"
        exit 2
    }
    if ($Verb -ne 'managed-build' -and -not [string]::IsNullOrWhiteSpace($ManagedOutputDirectory)) {
        Write-Line 'RESULT env-error -ManagedOutputDirectory requires managed-build'
        exit 2
    }
    $outputDirectory = ''
    if (-not [string]::IsNullOrWhiteSpace($ManagedOutputDirectory)) {
        $outputDirectory = [System.IO.Path]::GetFullPath($ManagedOutputDirectory)
    }
    $code = Invoke-ManagedBuild $project $outputDirectory
    if ($code -eq 0 -and $Verb -eq 'managed-test') {
        $managedConfiguration = if ($Configuration -eq 'Release') { 'Release' } else { 'Debug' }
        $code = Invoke-Logged 'dotnet' @('run', '--project', $project, '--configuration', $managedConfiguration,
            '--no-build', '--no-restore', '-p:MSBuildEnableWorkloadResolver=false', '-p:Platform=AnyCPU')
    }
    Write-Summary $code "project=$(ConvertTo-RepoPath $project)"
    if ($code -ne 0 -or $script:Errors.Count -gt 0) { exit 1 }
    exit 0
}

# @name 他のビルドとの重なり

# @brief 走っている cl / link / MSBuild / cmake / ctest / dotnet のビルドを返す。
# @note 同じツリーの奪い合いは C1041 / C1083 / LNK1104 / MSB3491 とコードのエラーの顔で落ち、AI が正しいコードを壊す。
# @note 別ツリーでも断る。cl.exe は 1 本 1〜2GB 使い、並列の 2 本でメモリを使い切る。
# @note 上書きの引数は意図して持たない。逃げ道があると AI は BUSY のたびにそれを使う。
function Get-ConcurrentBuild {
    $names = "Name='cl.exe' OR Name='link.exe' OR Name='MSBuild.exe' OR Name='cmake.exe' OR Name='ctest.exe' OR Name='dotnet.exe'"
    try { $processes = @(Get-CimInstance Win32_Process -Filter $names -ErrorAction Stop) }
    catch {
        # @note CIM が制限されたホストでは名前による列挙へ戻す。コマンド行を読めない MSBuild / dotnet も競合として扱い、排他を弱めない。
        $processes = @(Get-Process -ErrorAction Stop | Where-Object {
            $_.ProcessName -in @('cl', 'link', 'MSBuild', 'cmake', 'ctest', 'dotnet')
        } | ForEach-Object {
            [pscustomobject]@{ Name = $_.ProcessName + '.exe'; ProcessId = $_.Id; CommandLine = '[CIM unavailable]' }
        })
    }
    $found = @()
    foreach ($process in $processes) {
        $commandLine = [string]$process.CommandLine
        # @note /nodemode: はノード再利用で待機しているだけのワーカー。実ビルド中は親の MSBuild / cl.exe が別にいる。
        if ($process.Name -in @('MSBuild.exe', 'dotnet.exe') -and $commandLine -match '/nodemode:') { continue }
        # @note Editor の .NET host と待機中の compiler server はビルドではない。
        if ($process.Name -eq 'dotnet.exe' -and $commandLine -ne '[CIM unavailable]' -and $commandLine -notmatch '\s(build|publish|test|run|msbuild)\b|MSBuild\.dll') { continue }
        $found += $process
    }
    return $found
}

# @brief csproj の指定を絶対パスにする。相対パスはリポジトリを基準にする。
function Resolve-ManagedProject([string] $path) {
    if (-not [System.IO.Path]::IsPathRooted($path)) { $path = Join-Path $RepositoryRoot $path }
    return [System.IO.Path]::GetFullPath($path)
}

# @brief ゲームの C# ビルドかを返す。真なら C++ のビルドと出力を共有しないので、並行して進められる。
# @note Projects/ 以下の csproj と managed-test は、C++ ビルドの FBZZManagedHost / FBZZManagedTests と同じ bin / obj へ書くため含めない。
function Test-GameManagedBuild {
    if ($Verb -ne 'managed-build' -or $Items.Count -ne 1) { return $false }
    $engineProjects = [System.IO.Path]::GetFullPath((Join-Path $RepositoryRoot 'Projects')) + [System.IO.Path]::DirectorySeparatorChar
    return -not (Resolve-ManagedProject $Items[0]).StartsWith($engineProjects, [System.StringComparison]::OrdinalIgnoreCase)
}

# @brief ゲームの C# ビルドと同じファイルへ書くプロセスだけを返す。
# @note 待つのは、同じ csproj かこのエンジンの C# をビルドする dotnet と、この SDK を書き換える cmake --install。どちらも短時間で終わる。
# @note C++ のコンパイルまで待つと、ビルドが続く間は Editor の C# ビルドが 1 度も始まらない。
# @note dotnet build は -m:1 の 1 本だけなので、cl.exe の並列のようにメモリを使い切らない。
# @note コマンド行を読めない dotnet / cmake は対象を見分けられないため、競合として扱う。
function Select-GameBuildConflict($processes) {
    $targets = @((Resolve-ManagedProject $Items[0]), $RepositoryRoot) | ForEach-Object { $_.Replace('\', '/').TrimEnd('/') }
    foreach ($process in $processes) {
        if ($process.Name -notin @('dotnet.exe', 'cmake.exe')) { continue }
        $commandLine = ([string]$process.CommandLine).Replace('\', '/')
        if ($commandLine -eq '[CIM unavailable]') { $process; continue }
        if ($process.Name -eq 'cmake.exe' -and $commandLine -notmatch '\s--install\s') { continue }
        foreach ($target in $targets) {
            if ($commandLine.IndexOf($target, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) { $process; break }
        }
    }
}

# @brief 競合するプロセスがあれば一覧を出し、BUSY で終了する。
function Exit-WhenBusy($running) {
    if ($running.Count -eq 0) { return }
    foreach ($process in $running) {
        $commandLine = [string]$process.CommandLine
        if ($commandLine.Length -gt 160) { $commandLine = $commandLine.Substring(0, 160) + '...' }
        Write-Line "BUSY pid=$($process.ProcessId) $($process.Name) $commandLine"
    }
    Write-Line 'HINT BUSY: another build is running (a human task / GameHub + SDK / another agent). Do not stop or kill it. Wait for it to finish or ask the user'
    Write-Line "RESULT busy running=$($running.Count) preset=$PresetKey log=$(ConvertTo-RepoPath $LogPath)"
    exit 2
}

# @brief リポジトリごとの mutex を待たずに取る。ほかのビルドが持っていれば BUSY で終了する。
# @note プロセス走査だけでは同時開始を防げないため、走査の前に取る。取った mutex は末尾の finally で返す。
$script:HeldMutexes = New-Object 'System.Collections.Generic.List[System.Threading.Mutex]'
function Enter-BuildMutex([string] $name) {
    $hashAlgorithm = [System.Security.Cryptography.SHA256]::Create()
    try {
        $rootBytes = [System.Text.Encoding]::UTF8.GetBytes([System.IO.Path]::GetFullPath($RepositoryRoot).ToLowerInvariant())
        $rootHash = [System.BitConverter]::ToString($hashAlgorithm.ComputeHash($rootBytes)).Replace('-', '')
    }
    finally { $hashAlgorithm.Dispose() }
    $mutex = New-Object System.Threading.Mutex($false, "Local\$name-$rootHash")
    $owned = $false
    try { $owned = $mutex.WaitOne(0) }
    catch [System.Threading.AbandonedMutexException] { $owned = $true }
    if ($owned) {
        $script:HeldMutexes.Add($mutex)
        return
    }
    $mutex.Dispose()
    Write-Line "RESULT busy running=1 preset=$PresetKey log=$(ConvertTo-RepoPath $LogPath)"
    exit 2
}

# @brief C++ のビルドと共有する入口を取る。VcBuild.ps1 も同じ名前の mutex を使う。
function Enter-SharedBuild {
    Enter-BuildMutex 'FBZZAgentBuild'
    Exit-WhenBusy @(Get-ConcurrentBuild)
}

try {
# @note C# どうしは、ビルド用 task とゲームの obj を共有するので常に 1 本ずつ実行する。
if ($Verb -in @('managed-build', 'managed-test')) { Enter-BuildMutex 'FBZZManagedBuild' }
if (Test-GameManagedBuild) { Exit-WhenBusy @(Select-GameBuildConflict @(Get-ConcurrentBuild)) }
else { Enter-SharedBuild }

switch ($Verb) {
    'check'     { Invoke-Check }
    'tidy'      { Invoke-Check }
    'build'     { Invoke-Build }
    'test'      { Invoke-Test }
    'managed-build' { Invoke-Managed }
    'managed-test'  { Invoke-Managed }
    'configure' {
        $code = Invoke-Configure
        Write-Summary $code
        if ($code -ne 0) { exit 1 }
        exit 0
    }
}
}
finally {
    foreach ($mutex in $script:HeldMutexes) {
        $mutex.ReleaseMutex()
        $mutex.Dispose()
    }
}
