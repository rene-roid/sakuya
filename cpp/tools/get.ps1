# Puts the published Sakuya of this checkout's version in bin\. Does nothing when bin\ has it already.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'  # it makes Invoke-WebRequest many times slower
Set-Location (Join-Path $PSScriptRoot '..\..')
$version = (Get-Content package.json -Raw | ConvertFrom-Json).version
if ((Test-Path bin\.from) -and ((Get-Content bin\.from) -eq $version)) { exit 0 }

$name = "Sakuya-server-$version-win32-x64"
$temp = Join-Path ([IO.Path]::GetTempPath()) "sakuya-$PID"
try {
    New-Item -ItemType Directory $temp | Out-Null
    Write-Host "Downloading Sakuya $version..."
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Invoke-WebRequest -UseBasicParsing "https://github.com/rene-roid/sakuya/releases/download/v$version/$name.zip" -OutFile "$temp\sakuya.zip"
    Expand-Archive "$temp\sakuya.zip" $temp
    if (Test-Path bin) { Remove-Item bin -Recurse -Force }  # fails while Sakuya runs
    Move-Item "$temp\$name" bin
    Set-Content bin\.from $version
} catch {
    Write-Host "Could not install Sakuya ${version}: $($_.Exception.Message)"
    Write-Host 'Close Sakuya if it is running. If this version has no published build, see cpp\README.md to compile it.'
    exit 1
} finally {
    if (Test-Path $temp) { Remove-Item $temp -Recurse -Force }
}
