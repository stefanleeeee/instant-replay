$ErrorActionPreference='Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip=[IO.Compression.ZipFile]::OpenRead((Resolve-Path dist/InstantReplay_Portable.zip))
try {
    $names=$zip.Entries.FullName.Replace('\','/')
    foreach($name in 'InstantReplay.exe','config.ini','avcodec-62.dll','avformat-62.dll','avutil-60.dll','swresample-6.dll','swscale-9.dll','LICENSE','licenses/FFmpeg-LGPL.txt','THIRD_PARTY.md'){
        if($name -notin $names){ throw "Missing $name" }
    }
    if($names -match '(\.\.|\.log$|\.pdb$|\.mp4$|\.mkv$|Report-|ffmpeg.exe|ffprobe.exe)'){throw 'Unexpected files'}
    $reader=[IO.StreamReader]::new($zip.GetEntry('config.ini').Open())
    try { $config=$reader.ReadToEnd() } finally { $reader.Dispose() }
    if($config -ne (Get-Content config.ini -Raw) -or $config -match 'StartBufferOnLaunch=true|Microphone=true|StartWithWindows=true|[A-Za-z]:\\'){throw 'Private settings'}
} finally { $zip.Dispose() }
if ((Get-FileHash dist/InstantReplay_Portable.zip).Hash -ne (Get-Content dist/InstantReplay_Portable.zip.sha256).Split(' ')[0]){throw 'SHA256 mismatch'}
Write-Output "Verified $($names.Count) files, default settings and SHA256"
