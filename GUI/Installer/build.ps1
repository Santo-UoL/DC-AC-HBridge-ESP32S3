# Builds the DC-AC GUI installer: GUI\Installer\out\DcAcGui-<version>-x64.msi
#
#   powershell -ExecutionPolicy Bypass -File GUI\Installer\build.ps1
#
# Needs only the .NET 10 SDK; WiX v5 comes from NuGet on the first build.
# The app is published self-contained (win-x64), so the target PC needs no .NET install.
$ErrorActionPreference = 'Stop'
$here    = $PSScriptRoot
$app     = Join-Path $here '..\DcAcGui\DcAcGui.csproj' | Resolve-Path
$publish = Join-Path $here 'obj\publish\'
$out     = Join-Path $here 'out'

[xml]$proj = Get-Content $app
$version = ($proj.Project.PropertyGroup | ForEach-Object { $_.Version } | Where-Object { $_ } | Select-Object -First 1)
if (-not $version) { throw "No <Version> in $app" }

if (Test-Path $publish) { Remove-Item $publish -Recurse -Force }
Write-Host "== Publishing DcAcGui $version (self-contained win-x64)"
dotnet publish $app -c Release -r win-x64 --self-contained true -o $publish
if ($LASTEXITCODE) { throw "dotnet publish failed ($LASTEXITCODE)" }

Write-Host "== Building the MSI"
dotnet build (Join-Path $here 'DcAcGui.Installer.wixproj') -c Release `
    "-p:PublishDir=$publish" "-p:ProductVersion=$version" -o $out
if ($LASTEXITCODE) { throw "MSI build failed ($LASTEXITCODE)" }

Get-ChildItem $out -Filter *.wixpdb | Remove-Item -Force
$msi = Get-ChildItem $out -Filter "DcAcGui-$version-x64.msi"
Write-Host ("== {0}  ({1:N1} MB)" -f $msi.FullName, ($msi.Length / 1MB))
