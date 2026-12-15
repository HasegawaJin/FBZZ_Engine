# @file    CreateSDKPreviewTestJunction.ps1
# @brief   Create a real Windows directory redirect for SDK containment tests.
# @author  Hasegawa Jin
# @date    2026-10-05
param(
    [Parameter(Mandatory = $true)][string]$LinkPath,
    [Parameter(Mandatory = $true)][string]$TargetPath
)

$ErrorActionPreference = 'Stop'
# @note Prefer a junction. Some Windows hosts allow directory symlinks but deny junction creation.
try {
    $link = New-Item -ItemType Junction -Path $LinkPath -Target $TargetPath
}
catch [System.ComponentModel.Win32Exception], [System.UnauthorizedAccessException] {
    # @note Only ERROR_ACCESS_DENIED and ERROR_PRIVILEGE_NOT_HELD permit the alternate fixture.
    if ($_.Exception -is [System.ComponentModel.Win32Exception] -and $_.Exception.NativeErrorCode -notin 5, 1314) {
        throw
    }
    # @note Windows PowerShell 5.1 checks elevation before attempting a symlink. Let CMake request it instead.
    exit 5
}
if (-not $link.PSIsContainer -or $link.LinkType -ne 'Junction') {
    throw "Expected a directory reparse point at $LinkPath"
}
Write-Output $link.LinkType
