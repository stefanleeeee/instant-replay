param([string]$Mode="Release")
$ErrorActionPreference="Stop"
Set-Location $PSScriptRoot
$cm="cmake"
$options=@("-A","x64")
if(Test-Path build/llvm*/bin/clang++.exe){
 if(Test-Path build/cmake*/bin){$env:Path="$(Resolve-Path build/cmake*/bin);$env:Path"}
 $env:Path="$(Resolve-Path build/llvm*/bin);$(Resolve-Path build);$env:Path"
 $options=@("-G","Ninja","-DCMAKE_CXX_COMPILER=clang++","-DCMAKE_BUILD_TYPE=$Mode")
}
& $cm -S . -B build/$Mode @options
if($LASTEXITCODE){throw "configure"}
& $cm --build build/$Mode --config $Mode
if($LASTEXITCODE){throw "compile"}
& $cm --install build/$Mode --config $Mode --prefix build/package$Mode
if($LASTEXITCODE){throw "install"}
if($Mode -eq "Release"){
 New-Item -ItemType Directory -Force dist/InstantReplay | Out-Null
 # Logs and reports appear in the package folder if the program was started there.
 $created="*.log","*.csv","Report-*"
 Copy-Item build/packageRelease/* dist/InstantReplay -Exclude (@("config.ini")+$created) -Recurse -Force
 if(!(Test-Path dist/InstantReplay/config.ini)){Copy-Item config.ini dist/InstantReplay}
 Compress-Archive (Get-ChildItem build/packageRelease -Exclude $created).FullName dist/InstantReplay_Portable.zip -Force
 (Get-FileHash dist/InstantReplay_Portable.zip).Hash + "  InstantReplay_Portable.zip" | Set-Content dist/InstantReplay_Portable.zip.sha256 -Encoding ascii
}
