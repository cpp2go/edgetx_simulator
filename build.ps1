# Build the EdgeTX simulator DLL (same core the Android APK packages) and the
# Windows host around it.
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$edgetx = 'E:\develop\dev\edgetx_esp32'
$cmake = 'E:\develop\android-sdk\cmake\3.22.1\bin\cmake.exe'
$ninja = 'E:\develop\android-sdk\cmake\3.22.1\bin\ninja.exe'
$python = Join-Path $edgetx '.venv\Scripts\python.exe'
$clangNative = Join-Path $edgetx '.venv\Lib\site-packages\clang\native'
$fwBuild = Join-Path $root 'build\firmware'
$hostBuild = Join-Path $root 'build\host'

$env:Path = "C:\mingw64\bin;$clangNative;" + $env:Path

if (-not (Test-Path $python)) { throw "Python venv not found: $python" }

& $cmake -S $edgetx -B $fwBuild -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_BUILD_TYPE=Release" `
    "-DCMAKE_C_COMPILER=C:/mingw64/bin/gcc.exe" `
    "-DCMAKE_CXX_COMPILER=C:/mingw64/bin/g++.exe" `
    "-DCMAKE_TOOLCHAIN_FILE=$edgetx/cmake/toolchain/native.cmake" `
    "-DPython3_EXECUTABLE=$python" `
    '-DPCB=TX16SMK3' `
    '-DNATIVE_BUILD=1' `
    '-DEdgeTX_SUPERBUILD=0' `
    '-DDISABLE_COMPANION=1' `
    '-DEDGETX_HOST_LIB=ON' `
    '-DTRANSLATIONS=EN' `
    '-DLUA=ON' `
    '-DANDROID_SIMU_NAME=tx16smk3'
if ($LASTEXITCODE -ne 0) { throw "firmware configure failed" }

& $cmake --build $fwBuild --target edgetx_simu_core
if ($LASTEXITCODE -ne 0) { throw "firmware build failed" }

$dllFile = Get-ChildItem -Path $fwBuild -Recurse -Filter 'libedgetx-tx16smk3-simulator.dll' | Select-Object -First 1
$implibFile = Get-ChildItem -Path $fwBuild -Recurse -Filter 'libedgetx-tx16smk3-simulator.dll.a' | Select-Object -First 1
if (-not $dllFile -or -not $implibFile) { throw "simulator library not found under $fwBuild" }
$dll = $dllFile.FullName
$implib = $implibFile.FullName

& $cmake -S $root -B $hostBuild -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_BUILD_TYPE=Release" `
    "-DCMAKE_C_COMPILER=C:/mingw64/bin/gcc.exe" `
    "-DCMAKE_CXX_COMPILER=C:/mingw64/bin/g++.exe" `
    "-DEDGETX_SIM_LIB=$implib"
if ($LASTEXITCODE -ne 0) { throw "host configure failed" }

& $cmake --build $hostBuild
if ($LASTEXITCODE -ne 0) { throw "host build failed" }

$out = Join-Path $hostBuild 'edgetx_simulator.exe'
Copy-Item $dll (Join-Path $hostBuild 'libedgetx-tx16smk3-simulator.dll') -Force
foreach ($name in @('libstdc++-6.dll', 'libgcc_s_seh-1.dll', 'libwinpthread-1.dll')) {
    $src = Join-Path 'C:\mingw64\bin' $name
    if (Test-Path $src) { Copy-Item $src (Join-Path $hostBuild $name) -Force }
}

Write-Output "built $out"
