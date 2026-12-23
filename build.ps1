param(
    [string]$Zig = 'zig.exe',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'build'),
    [switch]$Test,
    [switch]$LiveTest
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$compiler = (Get-Command $Zig -CommandType Application -ErrorAction Stop).Source
if (!(Test-Path -LiteralPath $OutputDirectory)) {
    $null = New-Item -Path $OutputDirectory -ItemType Directory
}
$outputRoot = (Resolve-Path -LiteralPath $OutputDirectory).Path
$flags = @('cc','-target','x86_64-windows-gnu','-std=c++17','-fno-exceptions','-fno-rtti',
           '-Os','-s','-Wall','-Wextra','-Werror','-I',(Join-Path $PSScriptRoot 'src'))
$libs = @('-lole32','-luuid','-luser32','-lshell32','-lgdi32','-lcfgmgr32','-ladvapi32')

function Build-UR12Binary([string]$Name, [string]$Source, [switch]$Gui) {
    $sourcePath = Join-Path $PSScriptRoot $Source
    $targetPath = Join-Path $outputRoot "$Name.exe"
    $options = @()
    if ($Gui) {
        $options += '-Wl,--subsystem,windows'
        $options += (Join-Path $PSScriptRoot 'src/ur12.rc')
    }
    & $compiler @flags @options $sourcePath -o $targetPath @libs
    if ($LASTEXITCODE -ne 0) { throw "ビルドに失敗しました $Name" }
}

$appName = 'UR12 音割れ自動復旧'
Build-UR12Binary -Name $appName -Source 'src/main.cpp' -Gui
if ($Test -or $LiveTest) {
    Build-UR12Binary -Name 'decision' -Source 'tests/decision.cpp'
    & (Join-Path $outputRoot 'decision.exe')
    if ($LASTEXITCODE -ne 0) { throw '判定試験に失敗しました' }
}
if ($LiveTest) {
    foreach ($name in 'recovery','listen','playback') {
        Build-UR12Binary -Name $name -Source "tests/$name.cpp"
    }
    & (Join-Path $outputRoot 'recovery.exe')
    if ($LASTEXITCODE -ne 0) { throw '復旧の模擬試験に失敗しました' }
    & (Join-Path $outputRoot 'listen.exe')
    if ($LASTEXITCODE -eq 4) { throw 'ほかの再生、録音、制作アプリを終了してから再実行してください' }
    if ($LASTEXITCODE -ne 0) { throw "無音の測定と再生通知の検査に失敗しました。終了値 $LASTEXITCODE" }
}
Get-Item -LiteralPath (Join-Path $outputRoot "$appName.exe") | Select-Object FullName,Length
