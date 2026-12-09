# FaceLogon 1.0.0
# One command on Windows 10/11 x64 with Visual Studio 2022 Build Tools:
#   powershell -ExecutionPolicy Bypass -File .\build.ps1
# Produces dist\ and release\FaceLogon-1.0.0-x64-setup.exe

$ErrorActionPreference = 'Stop'
$Product = 'FaceLogon'
$Version = '1.0.0'
$Root = $PSScriptRoot
$Deps = Join-Path $Root 'deps'
$Build = Join-Path $Root 'build'
$Dist = Join-Path $Root 'dist'
$Release = Join-Path $Root 'release'
$OpenCvVersion = '4.10.0'
$SFaceSha256 = '0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79'
$AntiSpoofSha256 = 'd7b3cd9ba8a7ceb13baa8c4720902e27ca3112eff52f926c08804af6b6eecc7b'
$AntiSpoofUrl = 'https://huggingface.co/garciafido/minifasnet-v2-anti-spoofing-onnx/resolve/d29c87568ca9b5662da803b10f217c4db20b142b/minifasnet_v2.onnx'
$AntiSpoofSeSha256 = '1e2645be6e42759714f19ee23641366cf3d86cba5f169964880894a1fc188275'
$AntiSpoofSeUrl = 'https://github.com/serengil/deepface_models/releases/download/v1.0/4_0_0_80x80_MiniFASNetV1SE.onnx'

function Get-VsInstall {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) {
        throw "vswhere.exe was not found. Install Visual Studio 2022 Build Tools with the Desktop development with C++ workload."
    }
    $install = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $install) {
        throw "Visual Studio 2022 C++ tools (Microsoft.VisualStudio.Component.VC.Tools.x86.x64) were not found."
    }
    return $install
}

function Save-Url([string]$Url, [string]$Destination) {
    Write-Host "Downloading $Url"
    Invoke-WebRequest -Uri $Url -OutFile $Destination -UseBasicParsing -UserAgent "FaceLogon-build"
}

function Get-OpenCv {
    $config = Get-ChildItem -Path $Deps -Filter OpenCVConfig.cmake -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($config) { return $config.Directory.FullName }
    New-Item -ItemType Directory -Force -Path $Deps | Out-Null
    $exe = Join-Path $Deps "opencv-$OpenCvVersion-windows.exe"
    if (-not (Test-Path $exe)) {
        Save-Url "https://github.com/opencv/opencv/releases/download/$OpenCvVersion/opencv-$OpenCvVersion-windows.exe" $exe
    }
    $extract = Join-Path $Deps 'opencv'
    if (-not (Test-Path $extract)) {
        $proc = Start-Process -FilePath $exe -ArgumentList @("-o$Deps", '-y') -Wait -PassThru
        if ($proc.ExitCode -ne 0) {
            throw "OpenCV self-extractor failed with exit $($proc.ExitCode)."
        }
    }
    $config = Get-ChildItem -Path $Deps -Filter OpenCVConfig.cmake -Recurse | Select-Object -First 1
    if (-not $config) { throw "OpenCVConfig.cmake was not found after extracting OpenCV." }
    return $config.Directory.FullName
}

function Test-RealModel([string]$Path, [long]$MinimumBytes) {
    if (-not (Test-Path $Path)) { return $false }
    $item = Get-Item $Path
    if ($item.Length -lt $MinimumBytes) { return $false }
    $head = Get-Content -Path $Path -TotalCount 1 -ErrorAction SilentlyContinue
    if ($head -and $head.StartsWith('version https://git-lfs')) { return $false }
    return $true
}

function Get-Models {
    $dir = Join-Path $Root 'models'
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $yunet = Join-Path $dir 'face_detection_yunet_2023mar.onnx'
    $sface = Join-Path $dir 'face_recognition_sface_2021dec.onnx'
    $yunetUrls = @(
        'https://github.com/opencv/opencv_zoo/raw/main/models/face_detection_yunet/face_detection_yunet_2023mar.onnx',
        'https://media.githubusercontent.com/media/opencv/opencv_zoo/main/models/face_detection_yunet/face_detection_yunet_2023mar.onnx',
        'https://huggingface.co/opencv/face_detection_yunet/resolve/main/face_detection_yunet_2023mar.onnx'
    )
    $sfaceUrls = @(
        'https://media.githubusercontent.com/media/opencv/opencv_zoo/main/models/face_recognition_sface/face_recognition_sface_2021dec.onnx',
        'https://huggingface.co/opencv/face_recognition_sface/resolve/main/face_recognition_sface_2021dec.onnx'
    )
    if (-not (Test-RealModel $yunet 100000)) {
        foreach ($url in $yunetUrls) {
            try { Save-Url $url $yunet } catch { Remove-Item $yunet -ErrorAction SilentlyContinue }
            if (Test-RealModel $yunet 100000) { break }
        }
    }
    if (-not (Test-RealModel $sface 1000000)) {
        foreach ($url in $sfaceUrls) {
            try { Save-Url $url $sface } catch { Remove-Item $sface -ErrorAction SilentlyContinue }
            if (Test-RealModel $sface 1000000) { break }
        }
    }
    if (-not (Test-RealModel $yunet 100000)) { throw "YuNet model download failed." }
    if (-not (Test-RealModel $sface 1000000)) { throw "SFace model download failed." }
    $hash = (Get-FileHash -Algorithm SHA256 $sface).Hash.ToLowerInvariant()
    if ($hash -ne $SFaceSha256) {
        throw "SFace checksum mismatch: $hash"
    }
    # MiniFASNetV2 anti-spoofing model (Silent-Face-Anti-Spoofing, Apache 2.0),
    # ONNX export pinned to one revision and checked by hash.
    $antiSpoof = Join-Path $dir 'minifasnet_v2.onnx'
    $current = if (Test-Path $antiSpoof) { (Get-FileHash -Algorithm SHA256 $antiSpoof).Hash.ToLowerInvariant() } else { '' }
    if ($current -ne $AntiSpoofSha256) {
        Remove-Item $antiSpoof -ErrorAction SilentlyContinue
        Save-Url $AntiSpoofUrl $antiSpoof
        $current = (Get-FileHash -Algorithm SHA256 $antiSpoof).Hash.ToLowerInvariant()
        if ($current -ne $AntiSpoofSha256) {
            Remove-Item $antiSpoof -ErrorAction SilentlyContinue
            throw "Anti-spoofing model checksum mismatch: $current"
        }
    }
    # Second anti-spoofing model, MiniFASNetV1SE at the 4.0 crop scale. The two
    # scores are averaged, like the original project does.
    $antiSpoofSe = Join-Path $dir 'minifasnet_v1se.onnx'
    $current = if (Test-Path $antiSpoofSe) { (Get-FileHash -Algorithm SHA256 $antiSpoofSe).Hash.ToLowerInvariant() } else { '' }
    if ($current -ne $AntiSpoofSeSha256) {
        Remove-Item $antiSpoofSe -ErrorAction SilentlyContinue
        Save-Url $AntiSpoofSeUrl $antiSpoofSe
        $current = (Get-FileHash -Algorithm SHA256 $antiSpoofSe).Hash.ToLowerInvariant()
        if ($current -ne $AntiSpoofSeSha256) {
            Remove-Item $antiSpoofSe -ErrorAction SilentlyContinue
            throw "Anti-spoofing model (V1SE) checksum mismatch: $current"
        }
    }
    return $dir
}

function Copy-Runtime([string]$VsInstall, [string]$Destination) {
    $redist = Join-Path $VsInstall 'VC\Redist\MSVC'
    if (-not (Test-Path $redist)) { return }
    $crt = Get-ChildItem -Path $redist -Directory | Sort-Object Name -Descending | Select-Object -First 1
    if (-not $crt) { return }
    $bin = Join-Path $crt.FullName 'x64\Microsoft.VC143.CRT'
    if (-not (Test-Path $bin)) { return }
    foreach ($name in @('vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'concrt140.dll')) {
        $file = Join-Path $bin $name
        if (Test-Path $file) { Copy-Item $file $Destination -Force }
    }
}

Write-Host "Building $Product $Version"
$vs = Get-VsInstall
if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    $bundled = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
    if (Test-Path (Join-Path $bundled 'cmake.exe')) {
        $env:Path = "$bundled;$env:Path"
    } else {
        throw "cmake.exe was not found. Install CMake or add the C++ CMake tools component to Visual Studio."
    }
}
$opencv = Get-OpenCv
$models = Get-Models

if (Test-Path $Build) { Remove-Item $Build -Recurse -Force }
cmake -S $Root -B $Build -G "Visual Studio 17 2022" -A x64 "-DOpenCV_DIR=$opencv"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }
cmake --build $Build --config Release --target facelogon_tests
if ($LASTEXITCODE -ne 0) { throw "Unit tests failed to build." }
$testExe = Join-Path $Build 'Release\facelogon_tests.exe'
if (-not (Test-Path $testExe)) { $testExe = Join-Path $Build 'facelogon_tests.exe' }
& $testExe
if ($LASTEXITCODE -ne 0) { throw "Unit tests failed." }
cmake --build $Build --config Release
if ($LASTEXITCODE -ne 0) { throw "Release build failed." }

if (Test-Path $Dist) { Remove-Item $Dist -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Dist | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $Dist 'models') | Out-Null
$releaseDir = Join-Path $Build 'Release'
foreach ($name in @('FaceLogonCredProv.dll', 'FaceLogonHelper.exe', 'FaceLogonEnroll.exe')) {
    $file = Join-Path $releaseDir $name
    if (-not (Test-Path $file)) { throw "Build did not produce $name" }
    Copy-Item $file $Dist
}
$opencvBin = Join-Path $opencv 'x64\vc16\bin'
if (-not (Test-Path $opencvBin)) {
    $found = Get-ChildItem -Path $opencv -Directory -Recurse -Filter 'bin' | Where-Object { $_.FullName -match 'x64' } | Select-Object -First 1
    if ($found) { $opencvBin = $found.FullName }
}
foreach ($pattern in @('opencv_world4100.dll', 'opencv_videoio_ffmpeg4100_64.dll')) {
    $file = Join-Path $opencvBin $pattern
    if (Test-Path $file) { Copy-Item $file $Dist }
}
if (-not (Test-Path (Join-Path $Dist 'opencv_world4100.dll'))) {
    throw "opencv_world4100.dll was not found under $opencvBin"
}
Copy-Runtime $vs $Dist
Copy-Item (Join-Path $models '*.onnx') (Join-Path $Dist 'models')
foreach ($name in @('install.ps1', 'uninstall.ps1', 'README.md', 'LICENSE', 'NOTICE')) {
    Copy-Item (Join-Path $Root $name) $Dist
}

New-Item -ItemType Directory -Force -Path $Release | Out-Null
$nsis = Join-Path $Deps 'nsis'
$makensis = Join-Path $nsis 'makensis.exe'
if (-not (Test-Path $makensis)) {
    $zip = Join-Path $Deps 'nsis-3.10.zip'
    if (-not (Test-Path $zip)) {
        Save-Url 'https://sourceforge.net/projects/nsis/files/NSIS%203/3.10/nsis-3.10.zip/download' $zip
    }
    $zipHead = [System.IO.File]::OpenRead($zip)
    $sig0 = $zipHead.ReadByte()
    $sig1 = $zipHead.ReadByte()
    $zipHead.Dispose()
    if ($sig0 -ne 0x50 -or $sig1 -ne 0x4B) {
        Remove-Item $zip -Force
        throw "NSIS download was not a zip file. Install NSIS 3.10 and retry, or place makensis.exe at deps\nsis\makensis.exe."
    }
    Expand-Archive -Path $zip -DestinationPath $Deps -Force
    $extracted = Get-ChildItem $Deps -Directory | Where-Object { $_.Name -like 'nsis-3.10*' } | Select-Object -First 1
    if ($extracted -and $extracted.FullName -ne $nsis) {
        if (Test-Path $nsis) { Remove-Item $nsis -Recurse -Force }
        Rename-Item $extracted.FullName 'nsis'
    }
}
if (-not (Test-Path $makensis)) { throw "makensis.exe was not found after extracting NSIS." }
& $makensis (Join-Path $Root 'installer\FaceLogon.nsi')
if ($LASTEXITCODE -ne 0) { throw "NSIS failed. dist\ is still usable with install.ps1." }
$setup = Join-Path $Release 'FaceLogon-1.0.0-x64-setup.exe'
if (-not (Test-Path $setup)) { throw "Installer was not written to $setup" }
Compress-Archive -Path (Join-Path $Dist '*') -DestinationPath (Join-Path $Release 'FaceLogon-1.0.0-x64.zip') -Force
Write-Host "Installer: $setup"
Write-Host "Portable folder: $Dist"
