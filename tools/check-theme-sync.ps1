# 核对 gui/idw_theme.py 记录的源文件哈希与 design-system 源文件是否一致。
# 用法：powershell -File tools/check-theme-sync.ps1
$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot
$copy = Join-Path $repo 'src\stemdeck\gui\idw_theme.py'

$header = Get-Content -LiteralPath $copy -TotalCount 8
$srcLine = $header | Where-Object { $_ -like '# 来源：*' } | Select-Object -First 1
$hashLine = $header | Where-Object { $_ -like '# 源文件 SHA256：*' } | Select-Object -First 1
if (-not $srcLine -or -not $hashLine) {
    Write-Output "FAIL 副本头注释里找不到「来源」或「源文件 SHA256」两行：$copy"
    exit 1
}

$src = $srcLine.Substring($srcLine.IndexOf('：') + 1).Trim()
$recorded = $hashLine.Substring($hashLine.IndexOf('：') + 1).Trim().ToLowerInvariant()

if (-not (Test-Path -LiteralPath $src)) {
    Write-Output "FAIL 源文件不存在：$src"
    exit 1
}

$actual = (Get-FileHash -LiteralPath $src -Algorithm SHA256).Hash.ToLowerInvariant()
if ($actual -eq $recorded) {
    Write-Output "OK 主题副本与源文件一致（$actual）"
    exit 0
}

Write-Output "DRIFT 源文件已变更，需重新复制并更新头注释"
Write-Output "  记录：$recorded"
Write-Output "  实际：$actual"
exit 1
