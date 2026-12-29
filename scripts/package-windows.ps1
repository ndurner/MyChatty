# Run in an x64 MSVC developer shell with PowerShell 7.
param(
    [string]$Qt = 'C:\Qt\6.12.0\msvc2022_64',
    [string]$BuildDir = "$PSScriptRoot\..\build\windows-release"
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..").Path
$crt = Get-Item "$env:VCToolsRedistDir\x64\Microsoft.VC*.CRT"
$env:Path = "$Qt\bin;$env:Path"
& cmake -S $root -B $BuildDir -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$Qt"
if ($LASTEXITCODE) { throw 'Configuration failed' }
& cmake --build $BuildDir --target MyChatty mychatty-cli --parallel 8
if ($LASTEXITCODE) { throw 'Build failed' }

$version = (Get-Item "$BuildDir\bin\MyChatty.exe").VersionInfo.ProductVersion
if (!$version) { throw 'Missing executable version' }
$name = "MyChatty-$version-windows-x64"
$BuildDir = (Resolve-Path $BuildDir).Path
$id = [guid]::NewGuid().ToString('N')
$temp = Join-Path $BuildDir $id
$stage = (New-Item -ItemType Directory -Path "$temp\$name" -Force).FullName
Copy-Item "$BuildDir\bin\MyChatty.exe","$BuildDir\bin\mychatty-cli.exe" $stage
& "$Qt\bin\windeployqt.exe" --release --verbose 0 --no-compiler-runtime --qmldir "$root\src\app\qml" --include-plugins qtwebview_webview2 --exclude-plugins qopensslbackend "$stage\MyChatty.exe" "$stage\mychatty-cli.exe"
if ($LASTEXITCODE) { throw 'Qt deployment failed' }
Copy-Item "$crt\*.dll" $stage
Set-Content "$stage\qt.conf" "[Paths]`nPrefix=."
foreach ($file in 'platforms\qwindows.dll','tls\qschannelbackend.dll','webview\qtwebview_webview2.dll','vcruntime140.dll','msvcp140.dll') {
    if (!(Test-Path "$stage\$file")) { throw "Missing $file" }
}
Copy-Item "$root\THIRD_PARTY_NOTICES.md","$root\packaging\windows\*" $stage
New-Item -ItemType Directory "$stage\third_party\turndown" -Force | Out-Null
Copy-Item "$root\third_party\turndown\LICENSE*" "$stage\third_party\turndown"
@(
    "MyChatty $version (Windows 11 x64)"
    "Qt $((Get-Item "$stage\Qt6Core.dll").VersionInfo.ProductVersion)"
    "WebView2 Evergreen (Windows 11 system runtime)"
    "MSVC runtime $((Get-Item "$stage\vcruntime140.dll").VersionInfo.FileVersion)"
) | Set-Content "$stage\VERSIONS.txt"

$zip = "$temp\$name.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, 'Optimal', $true)
$check = "$temp\extracted\$name"
[IO.Compression.ZipFile]::ExtractToDirectory($zip, "$temp\extracted")
$env:Path = "$env:SystemRoot\System32;$env:SystemRoot"
foreach ($key in 'QT_PLUGIN_PATH','QML_IMPORT_PATH','QML2_IMPORT_PATH','QT_QPA_PLATFORM_PLUGIN_PATH') {
    [Environment]::SetEnvironmentVariable($key, $null)
}
$cli = & "$check\mychatty-cli.exe" --version
if ($LASTEXITCODE -or $cli -ne "MyChattyCLI $version") { throw "Unexpected CLI version: $cli" }
$env:QT_FORCE_STDERR_LOGGING = '1'
$app = Start-Process "$check\MyChatty.exe" -ArgumentList '--verify-qml-load' -WorkingDirectory $check -PassThru -RedirectStandardError "$temp\qml.log"
if (!$app.WaitForExit(60000)) { $app.Kill(); throw 'QML verification timed out' }
Get-Content "$temp\qml.log"
if ($app.ExitCode -ne 0 -or !(Select-String -Quiet MYCHATTY_QML_LOAD_OK "$temp\qml.log")) {
    throw "QML verification failed, see $temp\qml.log"
}
$out = (New-Item -ItemType Directory "$root\build\dist" -Force).FullName
Move-Item $zip "$out\$name.zip" -Force
$hash = (Get-FileHash "$out\$name.zip").Hash.ToLowerInvariant()
Set-Content "$out\$name.zip.sha256" "$hash  $name.zip"
Write-Host "$out\$name.zip  SHA256 $hash"
if ((Resolve-Path -LiteralPath $temp).Path -eq "$BuildDir\$id") {
    Remove-Item -LiteralPath $temp -Recurse -Force
}
