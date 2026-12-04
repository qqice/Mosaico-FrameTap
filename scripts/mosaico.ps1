param(
    [ValidateSet('configure','reconfigure','build','flash','monitor','chip','security','flash-id','partition-info','partition-scan')]
    [string]$Action='build',
    [string]$Port='',
    [string]$IdfPath='',
    [string]$PythonPath=''
)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$project=Join-Path $root 'firmware\esp_mosaico'
$build=Join-Path $root 'artifacts\mosaico\build'
$logs=Join-Path $root 'artifacts\mosaico\logs'
if ($IdfPath -and $env:IDF_PATH -and (Resolve-Path -LiteralPath $IdfPath).Path -ne (Resolve-Path -LiteralPath $env:IDF_PATH).Path) {
    throw '-IdfPath conflicts with the active IDF_PATH. Start a clean shell or use the active SDK.'
}
if (!$IdfPath) { $IdfPath=$env:IDF_PATH }
if (!$IdfPath) { throw 'Activate the intended ESP-IDF environment first or supply -IdfPath and -PythonPath with its tools on PATH.' }
$resolvedIdf=(Resolve-Path -LiteralPath $IdfPath).Path
$idf=Join-Path $resolvedIdf 'tools\idf.py'
if (!(Test-Path -LiteralPath $idf -PathType Leaf)) { throw "idf.py not found at $idf" }
if (!$PythonPath) {
    if (!$env:IDF_PYTHON_ENV_PATH) { throw 'The matching ESP-IDF Python environment is not active; supply -PythonPath.' }
    $PythonPath=Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
}
$python=(Resolve-Path -LiteralPath $PythonPath).Path
$prefix=& $python -c 'import sys; print(sys.prefix)'
if ($LASTEXITCODE -ne 0) { throw "Cannot run ESP-IDF Python at $python (exit $LASTEXITCODE)" }
foreach ($active in @($env:IDF_PYTHON_ENV_PATH,$env:VIRTUAL_ENV)) {
    if ($active -and (Resolve-Path -LiteralPath $active).Path -ne (Resolve-Path -LiteralPath $prefix).Path) {
        throw "Python environment $prefix conflicts with active environment $active."
    }
}
$env:IDF_PATH=$resolvedIdf
$env:IDF_PYTHON_ENV_PATH=$prefix
$env:IDF_PY_BUILD_JOBS='2'
# The bootloader is a nested CMake build occupying one outer Ninja slot.
# Restrict that child to one job so total compiler concurrency stays <=2.
$env:CMAKE_BUILD_PARALLEL_LEVEL='1'
$env:PYTHONUNBUFFERED='1'
$env:PYTHONUTF8='1'
$env:PYTHONIOENCODING='utf-8'
$targets=& $python $idf --list-targets
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$preview=@()
if ('esp32s31' -notin $targets) {
    $targets=& $python $idf --preview --list-targets
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    if ('esp32s31' -notin $targets) { throw 'Selected SDK does not support esp32s31.' }
    $preview=@('--preview')
}
$description=Join-Path $build 'project_description.json'
if ($Action -in @('build','reconfigure','flash','monitor') -and (Test-Path -LiteralPath $description)) {
    $configured=(Get-Content -Raw -LiteralPath $description | ConvertFrom-Json).idf_path
    if ((Resolve-Path -LiteralPath $configured).Path -ne $env:IDF_PATH) {
        throw "Build directory uses $configured, not $env:IDF_PATH; run configure."
    }
}
$idfArgs=@('-C',$project,'-B',$build,"-DSDKCONFIG=$(Join-Path $build 'sdkconfig')",
    "-DSDKCONFIG_DEFAULTS=$(Join-Path $project 'sdkconfig.defaults')")
New-Item -ItemType Directory -Force $logs | Out-Null
$log=Join-Path $logs ((Get-Date -Format 'yyyyMMdd-HHmmss')+"-$Action.txt")
if ($Action -eq 'partition-info') { $Action='partition-scan' }
if ($Action -in @('flash','monitor','chip','security','flash-id','partition-scan')) {
    # Win32_SerialPort can hang while a USB CDC endpoint is recovering. PnP
    # inventory does not open/probe every serial port (including unrelated ones).
    $ports=@(Get-PnpDevice -PresentOnly -Class Ports | Where-Object {$_.InstanceId -like 'USB\VID_303A*'} | ForEach-Object {
        if($_.FriendlyName -match '\((COM\d+)\)$'){[PSCustomObject]@{DeviceID=$Matches[1];PNPDeviceID=$_.InstanceId}}
    })
    if (!$Port) {
        if ($ports.Count -ne 1) { throw 'Connect exactly one identified Espressif USB serial device, or supply -Port.' }
        $Port=$ports[0].DeviceID
    }
    if ($Port -notin $ports.DeviceID) { throw 'Port is not a currently enumerated Espressif USB device.' }
}
switch ($Action) {
    'configure' { & $python $idf @preview @idfArgs set-target esp32s31 2>&1 | Tee-Object $log }
    'build' { & $python $idf @preview @idfArgs build 2>&1 | Tee-Object $log }
    'reconfigure' { & $python $idf @preview @idfArgs reconfigure 2>&1 | Tee-Object $log }
    'flash' {
        & $python $idf @preview @idfArgs build 2>&1 | Tee-Object $log
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        $flashArgs=Get-Content (Join-Path $build 'app-flash_args')
        $images=@($flashArgs | Where-Object { $_ -match '^0x' })
        if ($images.Count -ne 1 -or $images[0] -notmatch '^0x20000 mosaico_frametap.bin$') {
            throw 'Refusing a flash argument file outside the verified application partition.'
        }
        Push-Location $build
        try {
            & $python -m esptool --chip esp32s31 --port $Port --before no-reset --after hard-reset write-flash '@app-flash_args' 2>&1 | Tee-Object -Append $log
        } finally { Pop-Location }
    }
    'monitor' { & $python $idf @preview @idfArgs -p $Port monitor --no-reset 2>&1 | Tee-Object $log }
    'partition-scan' {
        $prefix=Join-Path $logs 'flash-layout-prefix.bin'
        if (Test-Path $prefix) { throw 'Layout prefix already captured; refusing to overwrite.' }
        & $python -m esptool --port $Port --before no-reset --after no-reset read-flash 0 0x40000 $prefix 2>&1 | Tee-Object $log
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $python (Join-Path $PSScriptRoot 'mosaico-partitions.py') $prefix 2>&1 | Tee-Object -Append $log
    }
    default {
        $command=switch ($Action) { 'chip' {'chip-id'} 'security' {'get-security-info'} 'flash-id' {'flash-id'} }
        & $python -m esptool --port $Port --before no-reset --after no-reset $command 2>&1 | Tee-Object $log
    }
}
$code=$LASTEXITCODE
Write-Host "[Mosaico-FrameTap] $Action exit=$code log=$log"
exit $code
