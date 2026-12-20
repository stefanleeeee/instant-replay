$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
New-Item -ItemType Directory -Force build,third_party | Out-Null
function Get-VerifiedArchive($url,$sha,$file,$target) {
    if (!(Test-Path $file)) {
        curl.exe --fail --location --silent --show-error --retry 2 $url -o $file
        if ($LASTEXITCODE) { throw "Download failed $url" }
    }
    if ((Get-FileHash -Algorithm SHA256 $file).Hash -ne $sha) { throw "Unexpected SHA256 for $file" }
    tar.exe -xf $file -C $target
    if ($LASTEXITCODE) { throw "Cannot extract $file" }
}
if (!(Test-Path build/llvm*/bin/clang++.exe)) {
 Get-VerifiedArchive 'https://github.com/mstorsjo/llvm-mingw/releases/download/20240619/llvm-mingw-20240619-ucrt-x86_64.zip' '810703594A7E3EEA03385B5329C7EA3BD65F5E496B44CF1B68C17FF436D265E7' 'build/compiler.zip' 'build'
}
if (!(Test-Path build/ninja.exe)) {
 Get-VerifiedArchive 'https://github.com/ninja-build/ninja/releases/download/v1.12.1/ninja-win.zip' 'F550FEC705B6D6FF58F2DB3C374C2277A37691678D6ABA463ADCBB129108467A' 'build/n.zip' 'build'
}
if (!(Test-Path third_party/ffmpeg-*shared*/lib/avcodec.lib)) {
 Get-VerifiedArchive 'https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-12-20-12-53/ffmpeg-n8.1.4-43-gfc652537fd-win64-lgpl-shared-8.1.zip' '3fb0f39d042aa5ad724ec7b32286dc25154c1b7843fa973cc46458648cdc022f' 'build/ff-pinned.zip' 'third_party'
}
