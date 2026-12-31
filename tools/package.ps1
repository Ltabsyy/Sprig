# SPDX-License-Identifier: MIT
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Push-Location (Join-Path $PSScriptRoot '..')
try {
    $version = [regex]::Match((Get-Content -LiteralPath CMakeLists.txt -Raw),'project\(Sprig VERSION ([\d.]+)').Groups[1].Value
    if (!$version) { throw 'Missing version' }
    $release = "dist/Sprig-$version"
    $exe = Get-Item -LiteralPath "$release/Sprig.exe"
    if ($exe.Length -gt 20000000) { throw 'Executable exceeds 20 MB' }
    if (!(Test-Path third_party/EUI-NEO/CMakeLists.txt)) {
        throw 'The offline source package needs a local checkout in third_party/EUI-NEO.'
    }
    $ffmpeg = 'third_party/ffmpeg-9.1.tar.xz'
    if ((Get-FileHash -LiteralPath $ffmpeg -Algorithm SHA256).Hash -ne '1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433') {
        throw 'Missing or incorrect FFmpeg 9.1 source archive.'
    }
    $zip = "Sprig-$version-Windows-x64.zip"
    $source = "Sprig-$version-source.zip"
    Copy-Item -LiteralPath docs/portable.md -Destination "$release/README.md"
    tar.exe -a -cf "dist/$zip" -C "$release" Sprig.exe LICENSE LICENSES/FTL.txt LICENSES/LGPL-2.1.txt THIRD-PARTY.txt README.md
    if ($LASTEXITCODE) { throw 'Binary archive failed' }
    # Include the pinned build inputs, excluding the submodule's demo apps,
    # example assets and local Git metadata.
    $eui = 'CMakeLists.txt','LICENSE','README.md','3rd','components','core','include','scripts' |
        ForEach-Object { "third_party/EUI-NEO/$_" }
    tar.exe -a -cf "dist/$source" --exclude=.git CMakeLists.txt LICENSE LICENSES README.md .gitignore .gitmodules src assets cmake docs tests tools .gitattributes $ffmpeg @eui
    if ($LASTEXITCODE) { throw 'Source archive failed' }
    Get-Item -LiteralPath "$release/Sprig.exe", "dist/$zip", "dist/$source" | Select-Object Name,Length
} finally {
    Pop-Location
}
