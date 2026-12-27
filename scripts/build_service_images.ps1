<#
.SYNOPSIS
  Сборка сервисных образов OpenStation Max (vbmeta.img, vendor.img, system.img)
  для прошивки через 7-пиновый сервисный порт (Amlogic USB Boot).
.DESCRIPTION
  Использует комплект «Сервисная база 1.99» (происхождение описано в THIRD_PARTY.md)
  и подключённую по ADB root-станцию (или совместимое устройство) для монтирования ext4 без WSL:
    - вшивает OpenStationLauncher.apk и OpenStationIME.apk в /system/app/
    - вшивает openstationd, VAD/KWS-модели, libonnxruntime/libsherpa-onnx, VERSION,
      firmware_manifest.json и чистый config.default.json (без секретов) в /system/openstation/
    - настраивает default-permissions-openstation.xml, prop.default (persist.sys.usb.config=adb,
      persist/service.adb.tcp.port=5555, yndx.intercept.*) и vendor/build.prop
    - интегрирует автономный неблокирующий /vendor/bin/rc_local.sh (поддержка чистого /data и OTA)
    - сохраняет службы входа и будильников Макс, обнуляет свободные блоки, проверяет e2fsck -fn
    - формирует dist/OpenStationMax-ROM-v<Version>.zip и rom/rom_manifest.json.
.EXAMPLE
  .\scripts\build_service_images.ps1
#>
[CmdletBinding()]
param(
    [string]$BaseDir = "",
    [string]$OutDir = "",
    [string]$DistDir = "",
    [string]$AdbPath = "",
    [string]$DeviceSerial = "",
    [string]$Version = "",
    [switch]$RebuildFirmware,
    [switch]$SkipZip
)

$ErrorActionPreference = "Stop"
$RootDir = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $RootDir "rom" }
if (-not $DistDir) { $DistDir = Join-Path $RootDir "dist" }

$MaxPartitionBytes = @{
    "vbmeta.img" = [int64]2097152
    "vendor.img" = [int64]536870912
    "system.img" = [int64]1551892480
}

function Resolve-BaseRomDir {
    param([string]$Requested)
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Requested) { $candidates.Add($Requested) }
    $candidates.Add((Join-Path $RootDir "base_rom"))
    if ($env:USERPROFILE) {
        $candidates.Add((Join-Path $env:USERPROFILE "OneDrive\Desktop\YAOSX\1.99"))
        $candidates.Add((Join-Path $env:USERPROFILE "Desktop\YAOSX\1.99"))
        $candidates.Add((Join-Path $env:USERPROFILE "Downloads\YAOSX\1.99"))
        $candidates.Add((Join-Path $env:USERPROFILE "OneDrive\Рабочий стол\YAOSX\1.99"))
        $candidates.Add((Join-Path $env:USERPROFILE "Рабочий стол\YAOSX\1.99"))
    }
    foreach ($c in $candidates) {
        if (-not $c) { continue }
        if ((Test-Path (Join-Path $c "vbmeta.img")) -and
            (Test-Path (Join-Path $c "vendor.img")) -and
            (Test-Path (Join-Path $c "system.img"))) {
            return (Resolve-Path $c).Path
        }
    }
    $romFallback = Join-Path $RootDir "rom"
    if ((Test-Path (Join-Path $romFallback "vbmeta.img")) -and
        (Test-Path (Join-Path $romFallback "vendor.img")) -and
        (Test-Path (Join-Path $romFallback "system.img"))) {
        $tmpBase = Join-Path ([System.IO.Path]::GetTempPath()) "openstation_base_rom"
        New-Item -ItemType Directory -Force -Path $tmpBase | Out-Null
        foreach ($fn in @("vbmeta.img", "vendor.img", "system.img")) {
            Copy-Item -Force (Join-Path $romFallback $fn) (Join-Path $tmpBase $fn)
        }
        return $tmpBase
    }
    throw "Не найдены файлы комплекта «Сервисная база 1.99» (vbmeta.img, vendor.img, system.img). Поместите их в base_rom\ или передайте -BaseDir <путь>."
}

function Resolve-AdbExecutable {
    param([string]$Requested)
    if ($Requested) {
        if (Test-Path $Requested) { return (Resolve-Path $Requested).Path }
        $cmd = Get-Command $Requested -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($cmd) { return $cmd.Source }
        throw "Указанный adb.exe не найден: $Requested"
    }
    $cmdPath = (Get-Command adb.exe -ErrorAction SilentlyContinue | Select-Object -First 1).Source
    if (-not $cmdPath) { $cmdPath = (Get-Command adb -ErrorAction SilentlyContinue | Select-Object -First 1).Source }
    $candidates = @(
        $cmdPath,
        "C:\ADB_AppControl\adb\adb.exe",
        (Join-Path $RootDir "tools\platform-tools\adb.exe"),
        (Join-Path $RootDir "platform-tools\adb.exe"),
        $(if ($env:ANDROID_HOME) { Join-Path $env:ANDROID_HOME "platform-tools\adb.exe" }),
        $(if ($env:ANDROID_SDK_ROOT) { Join-Path $env:ANDROID_SDK_ROOT "platform-tools\adb.exe" }),
        $(if ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe" }),
        "C:\Android\platform-tools\adb.exe"
    )
    foreach ($c in $candidates) {
        if ($c -and (Test-Path $c)) { return (Resolve-Path $c).Path }
    }
    throw "adb.exe не найден. Передайте -AdbPath или установите Platform Tools."
}

function Resolve-PythonExecutable {
    $candidates = New-Object System.Collections.Generic.List[string]
    foreach ($cmdName in @("python.exe", "python3.exe", "python", "py.exe")) {
        $cmds = Get-Command $cmdName -All -ErrorAction SilentlyContinue
        foreach ($c in $cmds) {
            if ($c -and $c.Source -and ($c.Source -notmatch 'WindowsApps\\python')) {
                $candidates.Add($c.Source)
            }
        }
    }
    if ($env:LOCALAPPDATA) {
        Get-ChildItem "$env:LOCALAPPDATA\Programs\Python\Python*\python.exe" -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | ForEach-Object { $candidates.Add($_.FullName) }
    }
    foreach ($p in $candidates) {
        if (-not (Test-Path $p)) { continue }
        try {
            $ver = (& $p -c "import sys; print(sys.version_info[0])" 2>$null | Out-String).Trim()
            if ($ver -eq "3") { return (Resolve-Path $p).Path }
        } catch {}
    }
    throw "Python 3 не найден. Установите Python 3.10+."
}

function Test-Ext4ImageMagic {
    param([string]$Path)
    $fs = [System.IO.File]::OpenRead($Path)
    try {
        if ($fs.Length -lt 2048) { return $false }
        $buf = New-Object byte[] 2
        $null = $fs.Seek(1080, [System.IO.SeekOrigin]::Begin)
        $read = $fs.Read($buf, 0, 2)
        if ($read -ne 2) { return $false }
        $magic = [BitConverter]::ToUInt16($buf, 0)
        return ($magic -eq 0xEF53)
    } finally {
        $fs.Dispose()
    }
}

function Invoke-Adb {
    param([string[]]$ArgsList)
    $all = @()
    if ($DeviceSerial) { $all += @("-s", $DeviceSerial) }
    $all += $ArgsList
    & $AdbPath @all
    if ($LASTEXITCODE -ne 0) {
        throw "ADB failed ($LASTEXITCODE): $($all -join ' ')"
    }
}

function Invoke-AdbSh {
    param([string]$Script)
    $clean = $Script -replace "`r", ""
    $b64 = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($clean))
    Invoke-Adb @("shell", "echo $b64 | base64 -d | sh")
}

Write-Host "=== Сборка образов сервисной прошивки OpenStation Max ===" -ForegroundColor Cyan

$PythonExe = Resolve-PythonExecutable
$AdbPath = Resolve-AdbExecutable -Requested $AdbPath
$BaseDir = Resolve-BaseRomDir -Requested $BaseDir

Write-Host "Python : $PythonExe" -ForegroundColor Gray
Write-Host "ADB    : $AdbPath" -ForegroundColor Gray
Write-Host "BaseDir: $BaseDir" -ForegroundColor Gray

if ($RebuildFirmware) {
    Write-Host "[1/6] Пересборка OpenStation firmware/..." -ForegroundColor Yellow
    & "$RootDir\scripts\build_firmware.ps1"
    if ($LASTEXITCODE -ne 0) { throw "build_firmware.ps1 завершился с ошибкой" }
}

$fwDir = Join-Path $RootDir "firmware"
$manifestPath = Join-Path $fwDir "manifest.json"
if (-not (Test-Path $manifestPath)) {
    throw "Не найден $manifestPath. Выполните .\scripts\build_firmware.ps1."
}
$fwManifest = Get-Content -Raw $manifestPath -Encoding UTF8 | ConvertFrom-Json
if (-not $Version) { $Version = [string]$fwManifest.version }
if (-not $Version) { $Version = "1.2.3" }
Write-Host "[1/6] Проверка firmware/ v$Version (SHA-256) и ассетов..." -ForegroundColor Yellow

$DaemonBin = Join-Path $fwDir $fwManifest.files.daemon.fileName
$LauncherApk = Join-Path $fwDir $fwManifest.files.launcher.fileName
$ImeApk = Join-Path $fwDir $fwManifest.files.ime.fileName
$BootAnimZip = if ($fwManifest.files.PSObject.Properties.Name -contains "bootanimation" -and $fwManifest.files.bootanimation) {
    Join-Path $fwDir $fwManifest.files.bootanimation.fileName
} else {
    Join-Path $fwDir "bootanimation.zip"
}
$BootLogodBin = if ($fwManifest.files.PSObject.Properties.Name -contains "bootlogod" -and $fwManifest.files.bootlogod) {
    Join-Path $fwDir $fwManifest.files.bootlogod.fileName
} else {
    Join-Path $fwDir "bootlogod"
}
$BootLogoImg = if ($fwManifest.files.PSObject.Properties.Name -contains "bootlogo" -and $fwManifest.files.bootlogo) {
    Join-Path $fwDir $fwManifest.files.bootlogo.fileName
} else {
    Join-Path $fwDir "logo.img"
}

$fwChecks = @(
    @{ Entry = $fwManifest.files.daemon; Path = $DaemonBin },
    @{ Entry = $fwManifest.files.launcher; Path = $LauncherApk },
    @{ Entry = $fwManifest.files.ime; Path = $ImeApk }
)
if ($fwManifest.files.PSObject.Properties.Name -contains "bootanimation" -and $fwManifest.files.bootanimation) {
    $fwChecks += @{ Entry = $fwManifest.files.bootanimation; Path = $BootAnimZip }
}
if ($fwManifest.files.PSObject.Properties.Name -contains "bootlogod" -and $fwManifest.files.bootlogod) {
    $fwChecks += @{ Entry = $fwManifest.files.bootlogod; Path = $BootLogodBin }
}
if ($fwManifest.files.PSObject.Properties.Name -contains "bootlogo" -and $fwManifest.files.bootlogo) {
    $fwChecks += @{ Entry = $fwManifest.files.bootlogo; Path = $BootLogoImg }
}
foreach ($pair in $fwChecks) {
    if (-not (Test-Path $pair.Path)) { throw "Отсутствует файл firmware: $($pair.Path)" }
    $actual = (Get-FileHash -Path $pair.Path -Algorithm SHA256).Hash.ToLowerInvariant()
    $expected = ([string]$pair.Entry.sha256).ToLowerInvariant()
    if ($actual -ne $expected) {
        throw "SHA-256 не совпал для $($pair.Path): $actual != $expected"
    }
}

$RequiredAssets = @(
    @{ Name = "lib/libonnxruntime.so"; Path = "$RootDir\assets\alice\lib\arm64-v8a\libonnxruntime.so"; Mode = 0x1ED },
    @{ Name = "lib/libsherpa-onnx-c-api.so"; Path = "$RootDir\assets\alice\lib\arm64-v8a\libsherpa-onnx-c-api.so"; Mode = 0x1ED },
    @{ Name = "models/silero_vad.int8.onnx"; Path = "$RootDir\assets\alice\models\silero_vad.int8.onnx"; Mode = 0x1A4 },
    @{ Name = "models/ru-vosk-small/encoder.int8.onnx"; Path = "$RootDir\assets\alice\models\ru-vosk-small\encoder.int8.onnx"; Mode = 0x1A4 },
    @{ Name = "models/ru-vosk-small/decoder.onnx"; Path = "$RootDir\assets\alice\models\ru-vosk-small\decoder.onnx"; Mode = 0x1A4 },
    @{ Name = "models/ru-vosk-small/joiner.int8.onnx"; Path = "$RootDir\assets\alice\models\ru-vosk-small\joiner.int8.onnx"; Mode = 0x1A4 },
    @{ Name = "models/ru-vosk-small/tokens.txt"; Path = "$RootDir\assets\alice\models\ru-vosk-small\tokens.txt"; Mode = 0x1A4 },
    @{ Name = "cacert.pem"; Path = "$RootDir\assets\alice\cacert.pem"; Mode = 0x1A4 }
)
foreach ($a in $RequiredAssets) {
    if (-not (Test-Path $a.Path)) { throw "Отсутствует обязательный ассет: $($a.Path)" }
}

foreach ($imgName in @("vbmeta.img", "vendor.img", "system.img")) {
    $imgPath = Join-Path $BaseDir $imgName
    $sz = (Get-Item $imgPath).Length
    $maxSz = $MaxPartitionBytes[$imgName]
    if ($sz -le 0 -or $sz -gt $maxSz) {
        throw "Некорректный размер базового образа $imgName ($sz > $maxSz)"
    }
    if ($imgName -ne "vbmeta.img" -and -not (Test-Ext4ImageMagic -Path $imgPath)) {
        throw "Файл $imgPath не является raw ext4 образом!"
    }
}

Write-Host "[2/6] Проверка root ADB и свободного места на станции-сборщике..." -ForegroundColor Yellow
if (-not $DeviceSerial) {
    $devListRaw = (& { $ErrorActionPreference = "Continue"; & $AdbPath devices 2>$null }) -split "\r?\n"
    $onlineDevs = New-Object System.Collections.Generic.List[string]
    foreach ($ln in $devListRaw) {
        if ($ln -match '^(\S+)\s+device$') { $onlineDevs.Add($Matches[1]) }
    }
    if ($onlineDevs.Count -eq 0) {
        throw "Не найдено ни одной подключённой станции по ADB для ext4 loopback-сборки. Подключите станцию по USB/Wi-Fi с root ADB и повторите."
    }
    $usbFirst = $onlineDevs | Where-Object { $_ -notmatch '^\d+\.\d+\.\d+\.\d+(:\d+)?$' } | Select-Object -First 1
    $DeviceSerial = if ($usbFirst) { $usbFirst } else { $onlineDevs[0] }
}
Write-Host "  Устройство-сборщик: $DeviceSerial" -ForegroundColor Gray

$idOut = (Invoke-Adb @("shell", "id") | Out-String).Trim()
if ($idOut -notmatch "uid=0") {
    throw "Для сборки ext4 нужен root ADB (uid=0). Получено: $idOut"
}
$probeDev = (Invoke-AdbSh @'
set -e
[ -x /vendor/xbin/busybox ] || { echo "NO_BUSYBOX"; exit 1; }
[ -x /system/bin/e2fsck ] || { echo "NO_E2FSCK"; exit 1; }
avail_kb=$(df -k /data | tail -n 1 | tr -s ' ' | cut -d' ' -f4)
echo "AVAIL_KB=$avail_kb"
'@ | Out-String)
if ($probeDev -match 'AVAIL_KB=(\d+)') {
    $availGb = [Math]::Round([double]$Matches[1] / 1048576.0, 2)
    Write-Host "  Свободно на /data устройства: ${availGb} ГБ" -ForegroundColor Gray
    if ([int64]$Matches[1] -lt 2200000) {
        throw "На разделе /data станции недостаточно свободного места (нужно >= 2.2 ГБ, доступно ${availGb} ГБ)."
    }
} else {
    throw "Устройство-сборщик не прошло проверку инструментов (busybox / e2fsck): $probeDev"
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null

$StageDir = Join-Path $OutDir ".stage_tmp"
if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

$PayloadTar = Join-Path $StageDir "payload.tar"
$ManifestNoArchive = Join-Path $StageDir "rom_manifest_inner.json"

try {
    Write-Host "[3/6] Подготовка чистых конфигов, ROM rc_local-блока и TAR-контейнера..." -ForegroundColor Yellow

    # Чистый config.default.json без API-ключей и пользовательских токенов
    $defaultCfgObj = [ordered]@{
        setupCompleted = $false
        audio = [ordered]@{
            captureMode = "aaudio"
            kwsThreads  = 1
        }
        assistant = [ordered]@{
            enabled         = $true
            agentMode       = $true
            mode            = "gemini"
            geminiApiKey    = ""
            geminiModel     = "gemini-3.8-live"
            geminiProxyHost = "smart-auto"
        }
        ota = [ordered]@{
            autoCheck         = $true
            syncBootanimation = $true
            repo              = "Olegu621/OPENSTATION"
            branch            = "main"
        }
    }
    $defaultCfgJson = (($defaultCfgObj | ConvertTo-Json -Depth 6) -replace "`r`n", "`n") + "`n"
    [System.IO.File]::WriteAllText((Join-Path $StageDir "config.default.json"), $defaultCfgJson, [System.Text.UTF8Encoding]::new($false))

    # Разрешения по умолчанию для предустановленного OpenStationLauncher в /system/app/
    $defaultPermsXml = @'
<?xml version='1.0' encoding='utf-8' standalone='yes' ?>
<exceptions>
    <exception package="com.openstation.launcher">
        <permission name="android.permission.RECORD_AUDIO" fixed="false"/>
        <permission name="android.permission.ACCESS_FINE_LOCATION" fixed="false"/>
        <permission name="android.permission.ACCESS_COARSE_LOCATION" fixed="false"/>
        <permission name="android.permission.READ_EXTERNAL_STORAGE" fixed="false"/>
        <permission name="android.permission.WRITE_EXTERNAL_STORAGE" fixed="false"/>
    </exception>
</exceptions>
'@ -replace "`r`n", "`n"
    [System.IO.File]::WriteAllText((Join-Path $StageDir "default-permissions-openstation.xml"), ($defaultPermsXml.TrimEnd() + "`n"), [System.Text.UTF8Encoding]::new($false))

    [System.IO.File]::WriteAllText((Join-Path $StageDir "VERSION"), ($Version.Trim() + "`n"), [System.Text.UTF8Encoding]::new($false))

    # Самодостаточный неблокирующий блок для /vendor/bin/rc_local.sh внутри ROM:
    # - На чистом /data разворачивает openstationd, библиотеки, модели, firmware_manifest.json и config.default.json
    # - Никогда не откатывает более новую OTA-версию openstationd на /data (ver_gt) и никогда не затирает config.json пользователя
    # - На старте убирает Setup/FallbackHome, держит ADB USB ConfigFS (0x4e40) + TCP 5555, задаёт права/IME/Launcher и стартует openstationd
    $rcBlock = @'
# --- OPENSTATION DAEMON START ---
export ANDROID_DATA=${ANDROID_DATA:-/data}
export ANDROID_ROOT=${ANDROID_ROOT:-/system}
export ANDROID_ASSETS=${ANDROID_ASSETS:-/system/app}
export ANDROID_STORAGE=${ANDROID_STORAGE:-/storage}
export EXTERNAL_STORAGE=${EXTERNAL_STORAGE:-/sdcard}
export DOWNLOAD_CACHE=${DOWNLOAD_CACHE:-/data/cache}
(
  ver_gt() {
    a="$1"
    b="$2"
    [ "$a" = "$b" ] && return 1
    a1=$(printf '%s' "$a" | cut -d. -f1)
    a2=$(printf '%s' "$a" | cut -d. -f2)
    a3=$(printf '%s' "$a" | cut -d. -f3)
    b1=$(printf '%s' "$b" | cut -d. -f1)
    b2=$(printf '%s' "$b" | cut -d. -f2)
    b3=$(printf '%s' "$b" | cut -d. -f3)
    : "${a1:=0}" "${a2:=0}" "${a3:=0}" "${b1:=0}" "${b2:=0}" "${b3:=0}"
    [ "$a1" -gt "$b1" ] 2>/dev/null && return 0
    [ "$a1" -lt "$b1" ] 2>/dev/null && return 1
    [ "$a2" -gt "$b2" ] 2>/dev/null && return 0
    [ "$a2" -lt "$b2" ] 2>/dev/null && return 1
    [ "$a3" -gt "$b3" ] 2>/dev/null && return 0
    return 1
  }

  w_data=0
  while [ $w_data -lt 20 ]; do
    [ -d /data/local ] && break
    w_data=$((w_data+1))
    sleep 1
  done

  OS_SYS=/system/openstation
  OS_DATA=/data/local/openstation
  mkdir -p "$OS_DATA" "$OS_DATA/lib" "$OS_DATA/models/ru-vosk-small" "$OS_DATA/backup"

  if [ -d "$OS_SYS" ]; then
    ROM_VER=$(cat "$OS_SYS/VERSION" 2>/dev/null | tr -d ' \r\n')
    [ -n "$ROM_VER" ] || ROM_VER="1.2.3"

    DATA_VER=""
    if [ -x "$OS_DATA/openstationd" ] && [ -s "$OS_DATA/openstationd" ]; then
      DATA_VER=$(LD_LIBRARY_PATH="$OS_DATA/lib:/vendor/lib64:/system/lib64" "$OS_DATA/openstationd" --version 2>/dev/null | head -n 1 | sed 's/^openstationd[ ]*//' | tr -d ' \r\n')
    fi

    NEED_SEED_BIN=0
    if [ ! -x "$OS_DATA/openstationd" ] || [ ! -s "$OS_DATA/openstationd" ] || [ -z "$DATA_VER" ]; then
      PREV_VER=""
      if [ -x "$OS_DATA/openstationd.prev" ] && [ -s "$OS_DATA/openstationd.prev" ]; then
        PREV_VER=$(LD_LIBRARY_PATH="$OS_DATA/lib:/vendor/lib64:/system/lib64" "$OS_DATA/openstationd.prev" --version 2>/dev/null | head -n 1 | sed 's/^openstationd[ ]*//' | tr -d ' \r\n')
      fi
      if [ -n "$PREV_VER" ]; then
        cp -f "$OS_DATA/openstationd.prev" "$OS_DATA/openstationd.new"
        chmod 755 "$OS_DATA/openstationd.new"
        mv -f "$OS_DATA/openstationd.new" "$OS_DATA/openstationd"
      else
        rm -f "$OS_DATA/openstationd.prev" 2>/dev/null || true
        NEED_SEED_BIN=1
      fi
    elif ver_gt "$ROM_VER" "$DATA_VER"; then
      NEED_SEED_BIN=1
    fi

    if [ "$NEED_SEED_BIN" -eq 1 ] && [ -f "$OS_SYS/openstationd" ]; then
      cp -f "$OS_SYS/openstationd" "$OS_DATA/openstationd.new"
      chmod 755 "$OS_DATA/openstationd.new"
      mv -f "$OS_DATA/openstationd.new" "$OS_DATA/openstationd"
      if [ -f "$OS_SYS/firmware_manifest.json" ]; then
        cp -f "$OS_SYS/firmware_manifest.json" "$OS_DATA/firmware_manifest.json"
        chmod 644 "$OS_DATA/firmware_manifest.json"
      fi
    elif [ ! -s "$OS_DATA/firmware_manifest.json" ] && [ -f "$OS_SYS/firmware_manifest.json" ]; then
      cp -f "$OS_SYS/firmware_manifest.json" "$OS_DATA/firmware_manifest.json"
      chmod 644 "$OS_DATA/firmware_manifest.json"
    fi

    for f in lib/libonnxruntime.so lib/libsherpa-onnx-c-api.so; do
      if [ -f "$OS_SYS/$f" ] && { [ ! -s "$OS_DATA/$f" ] || [ "$NEED_SEED_BIN" -eq 1 ]; }; then
        cp -f "$OS_SYS/$f" "$OS_DATA/$f"
        chmod 755 "$OS_DATA/$f"
      fi
    done

    for f in cacert.pem models/silero_vad.int8.onnx models/ru-vosk-small/encoder.int8.onnx models/ru-vosk-small/decoder.onnx models/ru-vosk-small/joiner.int8.onnx models/ru-vosk-small/tokens.txt; do
      if [ -f "$OS_SYS/$f" ] && { [ ! -s "$OS_DATA/$f" ] || [ "$NEED_SEED_BIN" -eq 1 ]; }; then
        cp -f "$OS_SYS/$f" "$OS_DATA/$f"
        chmod 644 "$OS_DATA/$f"
      fi
    done

    if [ ! -s "$OS_DATA/config.json" ] && [ -f "$OS_SYS/config.default.json" ]; then
      cp -f "$OS_SYS/config.default.json" "$OS_DATA/config.json"
      chmod 644 "$OS_DATA/config.json"
    fi
  fi

  if [ -x "$OS_DATA/openstationd" ] && [ -z "$(pidof openstationd 2>/dev/null)" ]; then
    export LD_LIBRARY_PATH="$OS_DATA/lib:/vendor/lib64:/system/lib64"
    "$OS_DATA/openstationd" </dev/null >"$OS_DATA/boot.log" 2>&1 &
  fi
) </dev/null >/dev/null 2>&1 &
(
  is_usb_adb_ok() {
    [ "$(getprop persist.sys.usb.config | tr -d '\r\n')" = "adb" ] || return 1
    [ "$(getprop sys.usb.config | tr -d '\r\n')" = "adb" ] || return 1
    [ "$(getprop sys.usb.state | tr -d '\r\n')" = "adb" ] || return 1
    [ "$(getprop init.svc.adbd | tr -d '\r\n')" = "running" ] || return 1
    [ "$(cat /config/usb_gadget/g1/idProduct 2>/dev/null | tr -d '\r\n ')" = "0x4e40" ] || return 1
    f1=$(readlink /config/usb_gadget/g1/configs/b.1/f1 2>/dev/null | tr -d '\r\n')
    case "$f1" in
      *ffs.adb) ;;
      *) return 1 ;;
    esac
    f2=$(readlink /config/usb_gadget/g1/configs/b.1/f2 2>/dev/null | tr -d '\r\n')
    [ -z "$f2" ] || return 1
    udc=$(cat /config/usb_gadget/g1/UDC 2>/dev/null | tr -d '\r\n ')
    [ -n "$udc" ] && [ "$udc" != "none" ] || return 1
    return 0
  }

  is_tcp_adb_listening() {
    for pfile in /proc/net/tcp6 /proc/net/tcp; do
      [ -r "$pfile" ] || continue
      while read -r _sl local_addr _rem_addr st _rest; do
        case "$local_addr:$st" in
          *:15B3:0A|*:15b3:0A) return 0 ;;
        esac
      done < "$pfile"
    done
    return 1
  }

  disable_wifi_power_save() {
    [ -x /system/bin/iw ] || return 0
    ps_out=$(/system/bin/iw dev wlan0 get power_save 2>/dev/null)
    case "$ps_out" in
      *": on"*) /system/bin/iw dev wlan0 set power_save off 2>/dev/null || true ;;
    esac
  }

  ensure_adb_props_and_gadget() {
    if [ -f /data/local/openstation/wifi_adb_disabled ]; then
      [ -f /data/local/openstation/pause_usb_guard ] && return 0
      if ! is_usb_adb_ok; then
        sleep 2
        [ -f /data/local/openstation/pause_usb_guard ] && return 0
        if ! is_usb_adb_ok; then
          setprop persist.sys.usb.config adb 2>/dev/null || true
          setprop sys.usb.config none 2>/dev/null || true
          w=0
          while [ $w -lt 5 ]; do
            adbd_st=$(getprop init.svc.adbd | tr -d '\r\n')
            usb_st=$(getprop sys.usb.state | tr -d '\r\n')
            [ "$adbd_st" = "stopped" ] && [ "$usb_st" = "none" ] && break
            w=$((w+1))
            sleep 1
          done
          setprop persist.sys.usb.config adb 2>/dev/null || true
          setprop sys.usb.config adb 2>/dev/null || true
          start adbd 2>/dev/null || true
        fi
      fi
      return 0
    fi

    if [ "$(getprop persist.adb.tcp.port | tr -d '\r\n')" != "5555" ]; then
      setprop persist.adb.tcp.port 5555 2>/dev/null || true
    fi
    if [ "$(getprop service.adb.tcp.port | tr -d '\r\n')" != "5555" ]; then
      setprop service.adb.tcp.port 5555 2>/dev/null || true
    fi
    if [ "$(getprop persist.sys.usb.config | tr -d '\r\n')" != "adb" ]; then
      setprop persist.sys.usb.config adb 2>/dev/null || true
    fi
    [ -f /data/local/openstation/pause_usb_guard ] && return 0
    if ! is_usb_adb_ok || ! is_tcp_adb_listening; then
      sleep 2
      [ -f /data/local/openstation/pause_usb_guard ] && return 0
      if ! is_usb_adb_ok || ! is_tcp_adb_listening; then
        if is_usb_adb_ok && ! is_tcp_adb_listening; then
          stop adbd 2>/dev/null || true
          w=0
          while [ $w -lt 15 ]; do
            [ "$(getprop init.svc.adbd | tr -d '\r\n')" = "stopped" ] && break
            w=$((w+1))
            sleep 0.1
          done
          sleep 0.15
          setprop persist.adb.tcp.port 5555 2>/dev/null || true
          setprop service.adb.tcp.port 5555 2>/dev/null || true
          setprop persist.sys.usb.config adb 2>/dev/null || true
          start adbd 2>/dev/null || true
          sleep 0.8
        fi
        if ! is_usb_adb_ok || ! is_tcp_adb_listening; then
          setprop sys.usb.config none 2>/dev/null || true
          w=0
          while [ $w -lt 5 ]; do
            adbd_st=$(getprop init.svc.adbd | tr -d '\r\n')
            usb_st=$(getprop sys.usb.state | tr -d '\r\n')
            [ "$adbd_st" = "stopped" ] && [ "$usb_st" = "none" ] && break
            w=$((w+1))
            sleep 1
          done
          setprop persist.adb.tcp.port 5555 2>/dev/null || true
          setprop service.adb.tcp.port 5555 2>/dev/null || true
          setprop persist.sys.usb.config adb 2>/dev/null || true
          setprop sys.usb.config adb 2>/dev/null || true
          start adbd 2>/dev/null || true
        fi
      fi
    fi
  }

  apply_setting_if_needed() {
    ns="$1"
    key="$2"
    want="$3"
    cur=$(settings get "$ns" "$key" 2>/dev/null | tr -d '\r\n')
    if [ "$cur" != "$want" ]; then
      settings put "$ns" "$key" "$want" 2>/dev/null || true
    fi
  }

  repair_wireless_hardware() {
    chip="unknown"
    for sdev in /sys/bus/sdio/devices/*; do
      [ -r "$sdev/vendor" ] || continue
      sv=$(cat "$sdev/vendor" 2>/dev/null | tr -d '\r\n ')
      sd=$(cat "$sdev/device" 2>/dev/null | tr -d '\r\n ')
      case "$sv:$sd" in
        0x024c:0xa822|024c:a822) chip="realtek"; break ;;
        0x0000:0x0000|0000:0000) chip="unisoc"; break ;;
      esac
    done
    if [ "$chip" = "unknown" ]; then
      for vf in /sys/bus/pci/devices/*/vendor; do
        [ -r "$vf" ] || continue
        v=$(cat "$vf" 2>/dev/null | tr -d '\r\n ')
        case "$v" in
          0x8086|8086) chip="intel"; break ;;
        esac
      done
    fi
    if [ "$chip" = "unknown" ]; then
      for udev in /sys/bus/usb/devices/*; do
        [ -r "$udev/idVendor" ] || continue
        uv=$(cat "$udev/idVendor" 2>/dev/null | tr -d '\r\n ')
        up=$(cat "$udev/idProduct" 2>/dev/null | tr -d '\r\n ')
        case "$uv:$up" in
          8087:0a2a|0x8087:0x0a2a) chip="intel"; break ;;
        esac
      done
    fi

    case "$chip" in
      intel)
        bt_svc=$(getprop init.svc.btlinux-1.0 | tr -d '\r\n')
        vbt_svc=$(getprop init.svc.vendor.bluetooth-1-0 | tr -d '\r\n')
        if [ -d /sys/class/net/wlan0 ] && [ -e /sys/class/bluetooth/hci0 ] && [ "$bt_svc" = "running" ] && [ "$vbt_svc" != "running" ]; then
          return 0
        fi
        [ "$vbt_svc" = "running" ] && stop vendor.bluetooth-1-0 2>/dev/null || true
        for g in 482 493; do
          [ -d "/sys/class/gpio/gpio$g" ] || echo "$g" > /sys/class/gpio/export 2>/dev/null || true
          [ -w "/sys/class/gpio/gpio$g/direction" ] && echo high > "/sys/class/gpio/gpio$g/direction" 2>/dev/null || true
        done
        for mod in \
          /vendor/lib/modules/btintel.ko \
          /vendor/lib/modules/btusb.ko \
          /vendor/lib/backported_iwlwifi/compat.ko \
          /vendor/lib/backported_iwlwifi/cfg80211.ko \
          /vendor/lib/backported_iwlwifi/mac80211.ko \
          /vendor/lib/backported_iwlwifi/iwlwifi.ko \
          /vendor/lib/backported_iwlwifi/iwlmvm.ko; do
          mbase=$(basename "$mod" .ko)
          if [ -f "$mod" ] && ! grep -q "^${mbase} " /proc/modules 2>/dev/null; then
            insmod "$mod" 2>/dev/null || true
          fi
        done
        hw=0
        while [ $hw -lt 20 ] && { [ ! -e /sys/class/bluetooth/hci0 ] || [ ! -d /sys/class/net/wlan0 ]; }; do
          hw=$((hw+1))
          sleep 0.1
        done
        [ "$(getprop init.svc.vendor.bluetooth-1-0 | tr -d '\r\n')" = "running" ] && stop vendor.bluetooth-1-0 2>/dev/null || true
        if [ "$(getprop init.svc.btlinux-1.0 | tr -d '\r\n')" != "running" ]; then
          start btlinux-1.0 2>/dev/null || true
        fi
        ;;
      realtek)
        bt_svc=$(getprop init.svc.btlinux-1.0 | tr -d '\r\n')
        vbt_svc=$(getprop init.svc.vendor.bluetooth-1-0 | tr -d '\r\n')
        [ "$bt_svc" = "running" ] && stop btlinux-1.0 2>/dev/null || true
        [ -x /vendor/bin/wifi_power ] && /vendor/bin/wifi_power 1 >/dev/null 2>&1 || true
        for mod in /vendor/lib/modules/cfg80211.ko /vendor/lib/modules/mac80211.ko /vendor/lib/modules/88x2es.ko; do
          mbase=$(basename "$mod" .ko)
          [ -f "$mod" ] && ! grep -q "^${mbase} " /proc/modules 2>/dev/null && insmod "$mod" 2>/dev/null || true
        done
        [ -e /dev/ttyS1 ] && chown bluetooth:bluetooth /dev/ttyS1 2>/dev/null && chmod 0660 /dev/ttyS1 2>/dev/null || true
        if [ "$vbt_svc" != "running" ]; then
          start vendor.bluetooth-1-0 2>/dev/null || true
        fi
        ;;
      unisoc)
        bt_svc=$(getprop init.svc.btlinux-1.0 | tr -d '\r\n')
        vbt_svc=$(getprop init.svc.vendor.bluetooth-1-0 | tr -d '\r\n')
        [ "$bt_svc" = "running" ] && stop btlinux-1.0 2>/dev/null || true
        [ -x /vendor/bin/wifi_power ] && /vendor/bin/wifi_power 1 >/dev/null 2>&1 || true
        for mod in \
          /vendor/lib/modules/cfg80211.ko \
          /vendor/lib/modules/mac80211.ko \
          /vendor/lib/modules/uwe5621_bsp_sdio.ko \
          /vendor/lib/modules/sprdwl_ng.ko \
          /vendor/lib/modules/sprdbt_tty.ko; do
          mbase=$(basename "$mod" .ko)
          [ -f "$mod" ] && ! grep -q "^${mbase} " /proc/modules 2>/dev/null && insmod "$mod" 2>/dev/null || true
        done
        chown bluetooth:bluetooth /dev/ttyBT0 /dev/ttyBT1 /sys/class/rfkill/rfkill1/state /sys/class/rfkill/rfkill1/type /proc/bluetooth/sleep/btwrite 2>/dev/null || true
        if [ "$vbt_svc" != "running" ]; then
          start vendor.bluetooth-1-0 2>/dev/null || true
        fi
        ;;
    esac
  }

  repair_wireless_hardware
  prov_applied=0
  android_ready=0
  i=0
  while [ $i -lt 90 ]; do
    ensure_adb_props_and_gadget

    if settings get global adb_enabled >/dev/null 2>&1; then
      if [ "$prov_applied" -eq 0 ]; then
        apply_setting_if_needed global device_provisioned 1
        apply_setting_if_needed secure user_setup_complete 1
        [ -f /data/local/openstation/wifi_adb_disabled ] || apply_setting_if_needed global adb_enabled 1
        apply_setting_if_needed global development_settings_enabled 1
        apply_setting_if_needed secure install_non_market_apps 1
        apply_setting_if_needed global install_non_market_apps 1
        apply_setting_if_needed global stay_on_while_plugged_in 7
        apply_setting_if_needed global wifi_sleep_policy 2
        apply_setting_if_needed global hdmi_control_enabled 1
        if [ ! -f /data/local/openstation/.dns_seeded ]; then
          cur_m=$(settings get global private_dns_mode 2>/dev/null | tr -d '\r\n')
          case "$cur_m" in
            ""|"null"|"off"|"opportunistic")
              settings put global private_dns_mode hostname 2>/dev/null || true
              settings put global private_dns_specifier dns.comss.one 2>/dev/null || true
              ;;
          esac
          mkdir -p /data/local/openstation
          touch /data/local/openstation/.dns_seeded 2>/dev/null || true
        fi
        prov_applied=1
      fi

      bc=$(getprop sys.boot_completed | tr -d '\r\n')
      if [ "$bc" = "1" ] && pm path com.openstation.launcher >/dev/null 2>&1 && pm path com.openstation.ime >/dev/null 2>&1; then
        [ -f /data/local/openstation/wifi_adb_disabled ] || apply_setting_if_needed global adb_enabled 1
        apply_setting_if_needed global development_settings_enabled 1
        apply_setting_if_needed global device_provisioned 1
        apply_setting_if_needed secure user_setup_complete 1
        apply_setting_if_needed global stay_on_while_plugged_in 7
        apply_setting_if_needed global wifi_sleep_policy 2
        disable_wifi_power_save
        pm grant com.openstation.launcher android.permission.RECORD_AUDIO 2>/dev/null || true
        pm grant com.openstation.launcher android.permission.ACCESS_FINE_LOCATION 2>/dev/null || true
        pm grant com.openstation.launcher android.permission.ACCESS_COARSE_LOCATION 2>/dev/null || true
        pm grant com.openstation.launcher android.permission.READ_EXTERNAL_STORAGE 2>/dev/null || true
        pm grant com.openstation.launcher android.permission.WRITE_EXTERNAL_STORAGE 2>/dev/null || true
        appops set com.openstation.launcher RECORD_AUDIO allow 2>/dev/null || true
        appops set com.openstation.launcher FINE_LOCATION allow 2>/dev/null || true
        appops set com.openstation.launcher COARSE_LOCATION allow 2>/dev/null || true
        appops set com.openstation.launcher READ_EXTERNAL_STORAGE allow 2>/dev/null || true
        appops set com.openstation.launcher WRITE_EXTERNAL_STORAGE allow 2>/dev/null || true
        appops set com.openstation.launcher REQUEST_INSTALL_PACKAGES allow 2>/dev/null || true
        appops set com.openstation.launcher SYSTEM_ALERT_WINDOW allow 2>/dev/null || true
        settings put secure show_ime_with_hard_keyboard 1 2>/dev/null || true
        ime_attempt=0
        while [ $ime_attempt -lt 8 ]; do
          ime_all=$(ime list -a -s 2>/dev/null || true)
          case "$ime_all" in
            *com.openstation.ime/.OpenStationImeService*) break ;;
          esac
          ime_attempt=$((ime_attempt + 1))
          sleep 1
        done
        ime enable com.openstation.ime/.OpenStationImeService 2>/dev/null || true
        cur_ime=$(settings get secure default_input_method 2>/dev/null | tr -d '\r\n')
        case "$cur_ime" in
          com.openstation.ime/.OpenStationImeService) ;;
          ""|null|ru.yandex.androidkeyboard*)
            ime set com.openstation.ime/.OpenStationImeService 2>/dev/null || true
            ;;
          *)
            if [ ! -f /data/local/openstation/.rom_boot_configured ]; then
              ime set com.openstation.ime/.OpenStationImeService 2>/dev/null || true
            fi
            ;;
        esac
        cur_home=$(pm resolve-activity --brief -c android.intent.category.HOME -a android.intent.action.MAIN 2>/dev/null | tr -d '\r\n')
        case "$cur_home" in
          *com.openstation.launcher*) ;;
          *)
            cmd package set-home-activity com.openstation.launcher/.MainActivity 2>/dev/null || pm set-home-activity com.openstation.launcher/.MainActivity 2>/dev/null || true
            am start -a android.intent.action.MAIN -c android.intent.category.HOME -n com.openstation.launcher/.MainActivity 2>/dev/null || true
            ;;
        esac
        touch /data/local/openstation/.rom_boot_configured 2>/dev/null || true
        sleep 2
        ensure_adb_props_and_gadget
        android_ready=1
        break
      fi
    fi

    i=$((i+1))
    sleep 2
  done

  while true; do
    ensure_adb_props_and_gadget
    sleep 10
  done
) </dev/null >/dev/null 2>&1 &
# --- OPENSTATION DAEMON END ---
'@ -replace "`r`n", "`n"
    [System.IO.File]::WriteAllText((Join-Path $StageDir "rc_block.sh"), ($rcBlock.TrimEnd() + "`n"), [System.Text.UTF8Encoding]::new($false))

    # Собираем payload.tar через Python tarfile с чёткими POSIX правами (0:0, LF)
    $tarFilesList = @(
        @{ src = (Join-Path $StageDir "rc_block.sh"); arc = "meta/rc_block.sh"; mode = 420 },
        @{ src = (Join-Path $StageDir "default-permissions-openstation.xml"); arc = "meta/default-permissions-openstation.xml"; mode = 420 },
        @{ src = $LauncherApk; arc = "app/OpenStationLauncher/OpenStationLauncher.apk"; mode = 420 },
        @{ src = $ImeApk; arc = "app/OpenStationIME/OpenStationIME.apk"; mode = 420 },
        @{ src = $DaemonBin; arc = "openstation/openstationd"; mode = 493 },
        @{ src = $manifestPath; arc = "openstation/firmware_manifest.json"; mode = 420 },
        @{ src = (Join-Path $StageDir "config.default.json"); arc = "openstation/config.default.json"; mode = 420 },
        @{ src = (Join-Path $StageDir "VERSION"); arc = "openstation/VERSION"; mode = 420 }
    ) + @($RequiredAssets | ForEach-Object {
        @{ src = $_.Path; arc = ("openstation/" + $_.Name); mode = $_.Mode }
    })
    $StockBootAnimBackup = Join-Path $RootDir "backup\bootanimation.zip.stock"
    if ($BootAnimZip -and (Test-Path $BootAnimZip)) {
        $tarFilesList += @{ src = $BootAnimZip; arc = "meta/bootanimation.zip"; mode = 420 }
    }
    if (Test-Path $StockBootAnimBackup) {
        $tarFilesList += @{ src = $StockBootAnimBackup; arc = "meta/bootanimation.zip.stock"; mode = 420 }
    }
    if ($BootLogodBin -and (Test-Path $BootLogodBin)) {
        $tarFilesList += @{ src = $BootLogodBin; arc = "meta/bootlogod"; mode = 493 }
    }
    $tarSpecObj = [ordered]@{
        tarPath = $PayloadTar
        files   = $tarFilesList
    }
    $tarSpecPath = Join-Path $StageDir "tar_spec.json"
    [System.IO.File]::WriteAllText($tarSpecPath, ($tarSpecObj | ConvertTo-Json -Depth 5), [System.Text.UTF8Encoding]::new($false))

    $pyTarScript = @'
import json, sys, tarfile
spec = json.load(open(sys.argv[1], "r", encoding="utf-8-sig"))
with tarfile.open(spec["tarPath"], "w") as tf:
    for item in spec["files"]:
        ti = tf.gettarinfo(item["src"], arcname=item["arc"])
        ti.uid = 0
        ti.gid = 0
        ti.uname = "root"
        ti.gname = "root"
        ti.mode = int(item["mode"])
        with open(item["src"], "rb") as f:
            tf.addfile(ti, f)
print("TAR_OK")
'@
    $pyTarFile = Join-Path $StageDir "mk_tar.py"
    [System.IO.File]::WriteAllText($pyTarFile, $pyTarScript, [System.Text.UTF8Encoding]::new($false))
    $tarOut = (& $PythonExe $pyTarFile $tarSpecPath | Out-String)
    if ($LASTEXITCODE -ne 0 -or $tarOut -notmatch "TAR_OK") {
        throw "Не удалось собрать payload.tar: $tarOut"
    }
    Write-Host ("  payload.tar: {0:N0} байт" -f (Get-Item $PayloadTar).Length) -ForegroundColor Gray

    Write-Host "[4/6] Сборка и патч vendor.img на устройстве..." -ForegroundColor Yellow
    Invoke-AdbSh "rm -rf /data/local/tmp/rom_build && mkdir -p /data/local/tmp/rom_build/payload /data/local/tmp/rom_build/mnt_vendor /data/local/tmp/rom_build/mnt_system"
    Invoke-Adb @("push", $PayloadTar, "/data/local/tmp/rom_build/payload.tar")
    Invoke-Adb @("push", (Join-Path $BaseDir "vendor.img"), "/data/local/tmp/rom_build/vendor.img")

    $vendorPatchScript = (@'
set -e
BUILD=/data/local/tmp/rom_build
IMG="$BUILD/vendor.img"
MNT="$BUILD/mnt_vendor"
LDEV=""

cleanup() {
    sync
    umount "$MNT" 2>/dev/null || true
    [ -n "$LDEV" ] && /vendor/xbin/busybox losetup -d "$LDEV" 2>/dev/null || true
}
trap cleanup EXIT

tar -xf "$BUILD/payload.tar" -C "$BUILD/payload"

rc=0
/system/bin/e2fsck -fy "$IMG" >/dev/null 2>&1 || rc=$?
[ "$rc" -lt 4 ] || { echo "Pre-e2fsck vendor.img failed rc=$rc" >&2; exit 1; }

LDEV=$(/vendor/xbin/busybox losetup -f)
[ -n "$LDEV" ] || { echo "No free loop device" >&2; exit 1; }
/vendor/xbin/busybox losetup "$LDEV" "$IMG"
mount -t ext4 -o rw "$LDEV" "$MNT"

# Оставляем YandexTvServices для входа в аккаунт. Удаляем старый интерфейс и плееры.
rm -rf \
    "$MNT/app/YandexTvAlice" \
    "$MNT/app/YandexWebPlayer" \
    "$MNT/app/YtPlayer" \
    "$MNT/app/YandexVideoPlayer" \
    "$MNT/app/TvMusicApp"

find "$MNT" -name '*:Zone.Identifier*' -exec rm -f {} + 2>/dev/null || true

# Безопасное обновление ключей в vendor/build.prop
BP="$MNT/build.prop"
[ -f "$BP" ] || { echo "Missing vendor build.prop" >&2; exit 1; }
: > "$BUILD/vendor_bp.tmp"
seen_adb=0
seen_tv=0
seen_inp=0
seen_set=0
seen_ver=0
while IFS= read -r line || [ -n "$line" ]; do
    cl=$(printf '%s' "$line" | tr -d '\r')
    case "$cl" in
        service.adb.tcp.port=*)
            printf 'service.adb.tcp.port=5555\n' >> "$BUILD/vendor_bp.tmp"
            seen_adb=1
            ;;
        yndx.intercept.tv.key=*)
            printf 'yndx.intercept.tv.key=com.openstation.launcher\n' >> "$BUILD/vendor_bp.tmp"
            seen_tv=1
            ;;
        yndx.intercept.input.key=*)
            printf 'yndx.intercept.input.key=com.openstation.launcher,com.yandex.tv.live\n' >> "$BUILD/vendor_bp.tmp"
            seen_inp=1
            ;;
        yndx.intercept.settings.key=*)
            printf 'yndx.intercept.settings.key=com.yandex.tv.settings\n' >> "$BUILD/vendor_bp.tmp"
            seen_set=1
            ;;
        ro.openstation.version=*)
            printf 'ro.openstation.version=__VER__\n' >> "$BUILD/vendor_bp.tmp"
            seen_ver=1
            ;;
        *)
            printf '%s\n' "$cl" >> "$BUILD/vendor_bp.tmp"
            ;;
    esac
done < "$BP"
[ "$seen_adb" -eq 1 ] || printf 'service.adb.tcp.port=5555\n' >> "$BUILD/vendor_bp.tmp"
[ "$seen_tv"  -eq 1 ] || printf 'yndx.intercept.tv.key=com.openstation.launcher\n' >> "$BUILD/vendor_bp.tmp"
[ "$seen_inp" -eq 1 ] || printf 'yndx.intercept.input.key=com.openstation.launcher,com.yandex.tv.live\n' >> "$BUILD/vendor_bp.tmp"
[ "$seen_set" -eq 1 ] || printf 'yndx.intercept.settings.key=com.yandex.tv.settings\n' >> "$BUILD/vendor_bp.tmp"
[ "$seen_ver" -eq 1 ] || printf 'ro.openstation.version=__VER__\n' >> "$BUILD/vendor_bp.tmp"
cp -f "$BUILD/vendor_bp.tmp" "$BP"
chown 0:0 "$BP"
chmod 644 "$BP"
chcon u:object_r:vendor_file:s0 "$BP" 2>/dev/null || true
rm -f "$BUILD/vendor_bp.tmp"

# Патч vendor/bin/rc_local.sh без потери оригинального содержимого
RC_TGT="$MNT/bin/rc_local.sh"
[ -f "$RC_TGT" ] || { echo "Missing vendor/bin/rc_local.sh" >&2; exit 1; }
skip=0
inserted=0
: > "$BUILD/rc_local.tmp"
while IFS= read -r line || [ -n "$line" ]; do
    cl=$(printf '%s' "$line" | tr -d '\r')
    case "$cl" in
        *"# --- OPENSTATION JTAG FIX ---"*)
            continue
            ;;
        *"# --- OPENSTATION DAEMON START ---"*)
            skip=1
            continue
            ;;
        *"# --- OPENSTATION DAEMON END ---"*)
            skip=0
            continue
            ;;
    esac
    [ "$skip" -eq 1 ] && continue
    case "$cl" in
        *"setprop vendor.load_i2c_modules"*)
            printf '[ -e /sys/bus/platform/drivers/jtag/jtag ] && printf jtag > /sys/bus/platform/drivers/jtag/unbind 2>/dev/null || true # --- OPENSTATION JTAG FIX ---\n' >> "$BUILD/rc_local.tmp"
            ;;
    esac
    if [ "$inserted" -eq 0 ]; then
        case "$cl" in
            *"while true; do sleep"*|"exit 0"*)
                cat "$BUILD/payload/meta/rc_block.sh" >> "$BUILD/rc_local.tmp"
                inserted=1
                ;;
        esac
    fi
    printf '%s\n' "$cl" >> "$BUILD/rc_local.tmp"
done < "$RC_TGT"
if [ "$inserted" -eq 0 ]; then
    cat "$BUILD/payload/meta/rc_block.sh" >> "$BUILD/rc_local.tmp"
fi
[ -s "$BUILD/rc_local.tmp" ] || { echo "Generated empty rc_local.sh" >&2; exit 1; }
sh -n "$BUILD/rc_local.tmp" || { echo "rc_local.sh syntax check failed" >&2; exit 1; }
cp -f "$BUILD/rc_local.tmp" "$RC_TGT"
chown 0:2000 "$RC_TGT"
chmod 755 "$RC_TGT"
chcon u:object_r:rc_local_exec:s0 "$RC_TGT" 2>/dev/null || true
rm -f "$BUILD/rc_local.tmp"

# Перевести audio-hal hardvol XML в passthrough-режим (громкостью и балансом SY6045S/TAS5825M управляет openstationd)
for hv in hardvol_sy.xml hardvol_ti.xml; do
    if [ -f "$MNT/etc/$hv" ]; then
        cat <<'EOF' > "$MNT/etc/${hv}.tmp"
<?xml version="1.0" encoding="UTF-8"?>
<!-- OPENSTATION_PASSTHROUGH: OpenStation Max daemon drives SY6045S/TAS5825M/ES8156 curve + trims -->
<hardvol>
</hardvol>
EOF
        chown 0:0 "$MNT/etc/${hv}.tmp"
        chmod 644 "$MNT/etc/${hv}.tmp"
        mv -f "$MNT/etc/${hv}.tmp" "$MNT/etc/$hv"
        chcon u:object_r:vendor_configs_file:s0 "$MNT/etc/$hv" 2>/dev/null || true
    fi
done
if [ -f "$MNT/etc/device_volume_tables.xml" ]; then
    cat <<'EOF' > "$MNT/etc/device_volume_tables.xml.tmp"
<?xml version="1.0" encoding="UTF-8"?>
<!-- OPENSTATION_FLAT_VOLUME_CURVE: prevent Android AudioFlinger double-attenuation on top of hardware amp curve; align HDMI media curve for TV -->
<volumes>
    <reference name="SPEAKER_VOLUME_CURVE_WITH_EQ_HEADROOM">
        <point>1,0</point>
        <point>100,0</point>
    </reference>
    <reference name="SPEAKER_VOLUME_CURVE_DEFAULT">
        <point>1,0</point>
        <point>100,0</point>
    </reference>
    <reference name="HEADSET_VOLUME_CURVE_WITH_EQ_HEADROOM">
        <point>1,0</point>
        <point>100,0</point>
    </reference>
    <reference name="HEADSET_VOLUME_CURVE_DEFAULT">
        <point>1,0</point>
        <point>100,0</point>
    </reference>
    <reference name="OPENSTATION_HDMI_MEDIA_VOLUME_CURVE">
        <point>1,-3800</point>
        <point>10,-2500</point>
        <point>20,-1800</point>
        <point>50,-850</point>
        <point>70,-425</point>
        <point>100,0</point>
    </reference>
</volumes>
EOF
    chown 0:0 "$MNT/etc/device_volume_tables.xml.tmp"
    chmod 644 "$MNT/etc/device_volume_tables.xml.tmp"
    mv -f "$MNT/etc/device_volume_tables.xml.tmp" "$MNT/etc/device_volume_tables.xml"
    chcon u:object_r:vendor_configs_file:s0 "$MNT/etc/device_volume_tables.xml" 2>/dev/null || true
fi

# Патч /vendor/lib64/hw/hwcomposer.amlogic.so (Issue #21): разрешить переход к LegacyVideoPlane (/dev/amvideo)
# когда ioctl 0x451e на /dev/graphics/fb4 (кольцо OpenStation) возвращает ENOTTY, чтобы работало аппаратное масштабирование видео
HWC64_TGT="$MNT/lib64/hw/hwcomposer.amlogic.so"
if [ -f "$HWC64_TGT" ]; then
    HWC64_SZ=$(wc -c < "$HWC64_TGT" 2>/dev/null | tr -d ' \r\n')
    HWC64_SHA=$(sha256sum "$HWC64_TGT" 2>/dev/null | cut -d' ' -f1 | tr 'A-Z' 'a-z')
    if [ "$HWC64_SZ" = "332848" ] && [ "$HWC64_SHA" = "edab7038f9414c086ed84ec5351ea1eef808dfa9b20dac164bb49a5a416b931c" ]; then
        cp -f "$HWC64_TGT" "$BUILD/hwcomposer64.orig"
        /vendor/xbin/busybox printf '\xc0\x08' | /vendor/xbin/busybox dd of="$HWC64_TGT" bs=1 seek=115448 count=2 conv=notrunc 2>/dev/null
        HWC64_NEW_SHA=$(sha256sum "$HWC64_TGT" 2>/dev/null | cut -d' ' -f1 | tr 'A-Z' 'a-z')
        if [ "$HWC64_NEW_SHA" != "959da6c669210a7241824f464f277898c80617a48561ddf7fe8ba6cbd970984e" ]; then
            cp -f "$BUILD/hwcomposer64.orig" "$HWC64_TGT"
            rm -f "$BUILD/hwcomposer64.orig"
            echo "hwcomposer64 patch SHA-256 mismatch: $HWC64_NEW_SHA" >&2
            exit 1
        fi
        rm -f "$BUILD/hwcomposer64.orig"
        chown 0:0 "$HWC64_TGT"
        chmod 644 "$HWC64_TGT"
        chcon u:object_r:vendor_file:s0 "$HWC64_TGT" 2>/dev/null || true
    fi
fi

# Патч /vendor/bin/multiwifi.sh: заполняем пустую ветку Intel (актуально при загрузке с dt_id=rev375f на платах 0008/00052 с Intel 7265)
MW_TGT="$MNT/bin/multiwifi.sh"
if [ -f "$MW_TGT" ]; then
    cat <<'EOF' > "$BUILD/multiwifi.sh.tmp"
#!/vendor/bin/sh

detect_chip_type() {
  CHIP_TYPE="Unknown"
  attempt=0
  while [ $attempt -lt 25 ]; do
    for sdev in /sys/bus/sdio/devices/*; do
      [ -r "$sdev/vendor" ] || continue
      SDIO_VENDOR=$(cat "$sdev/vendor" 2>/dev/null | tr -d '\r\n ')
      SDIO_DEVICE=$(cat "$sdev/device" 2>/dev/null | tr -d '\r\n ')
      if [ "$SDIO_VENDOR" = "0x024c" ] && [ "$SDIO_DEVICE" = "0xa822" ]; then
        CHIP_TYPE="Realtek"
        return 0
      fi
      if [ "$SDIO_VENDOR" = "0x0000" ] && [ "$SDIO_DEVICE" = "0x0000" ]; then
        CHIP_TYPE="Unisoc"
        return 0
      fi
    done
    for pdev in /sys/bus/pci/devices/*; do
      [ -r "$pdev/vendor" ] || continue
      PCI_VENDOR=$(cat "$pdev/vendor" 2>/dev/null | tr -d '\r\n ')
      PCI_DEVICE=$(cat "$pdev/device" 2>/dev/null | tr -d '\r\n ')
      case "$PCI_VENDOR:$PCI_DEVICE" in
        0x8086:0x095a|0x8086:*)
          CHIP_TYPE="Intel"
          return 0
          ;;
      esac
    done
    for udev in /sys/bus/usb/devices/*; do
      [ -r "$udev/idVendor" ] || continue
      USB_VENDOR=$(cat "$udev/idVendor" 2>/dev/null | tr -d '\r\n ')
      USB_PRODUCT=$(cat "$udev/idProduct" 2>/dev/null | tr -d '\r\n ')
      case "$USB_VENDOR:$USB_PRODUCT" in
        8087:0a2a|0x8087:0x0a2a)
          CHIP_TYPE="Intel"
          return 0
          ;;
      esac
    done
    attempt=$((attempt + 1))
    sleep 0.1
  done
  return 1
}

load_ko() {
  mod="$1"
  [ -f "$mod" ] || return 0
  mbase=$(basename "$mod" .ko)
  grep -q "^${mbase} " /proc/modules 2>/dev/null && return 0
  insmod "$mod" 2>/dev/null || true
}

detect_chip_type

case "$CHIP_TYPE" in
"Unisoc")
    echo Starting Unisoc Wi-Fi/BT
    stop btlinux-1.0 2>/dev/null || true
    load_ko /vendor/lib/modules/cfg80211.ko
    load_ko /vendor/lib/modules/mac80211.ko
    load_ko /vendor/lib/modules/uwe5621_bsp_sdio.ko
    load_ko /vendor/lib/modules/sprdwl_ng.ko
    load_ko /vendor/lib/modules/sprdbt_tty.ko
    chown bluetooth:bluetooth /dev/ttyBT0 /dev/ttyBT1 /sys/class/rfkill/rfkill1/state /sys/class/rfkill/rfkill1/type /proc/bluetooth/sleep/btwrite 2>/dev/null || true
    start vendor.bluetooth-1-0 2>/dev/null || true
    ;;
"Realtek")
    echo Starting Realtek Wi-Fi/BT
    stop btlinux-1.0 2>/dev/null || true
    if [ ! -d /sys/class/net/wlan0 ]; then
      if grep -q '^88x2es ' /proc/modules 2>/dev/null; then
        rmmod 88x2es 2>/dev/null || true
        sleep 1
      fi
      # Never cut power under a loaded 88x2es. After the pulse the SDIO card must re-enumerate
      # and settle before 88x2es probes it, otherwise the driver loses the chip (bSurpriseRemoved).
      if [ -x /vendor/bin/wifi_power ] && ! grep -q '^88x2es ' /proc/modules 2>/dev/null; then
        /vendor/bin/wifi_power 0 >/dev/null 2>&1 || true
        sleep 1
        /vendor/bin/wifi_power 1 >/dev/null 2>&1 || true
        rt_n=0
        while [ $rt_n -lt 60 ]; do
          rt_ok=0
          for rt_d in /sys/bus/sdio/devices/*; do
            [ "$(cat "$rt_d/vendor" 2>/dev/null)" = 0x024c ] && [ "$(cat "$rt_d/device" 2>/dev/null)" = 0xa822 ] && rt_ok=1
          done
          [ "$rt_ok" = 1 ] && break
          rt_n=$((rt_n + 1))
          sleep 0.1
        done
        sleep 3
      fi
    fi
    load_ko /vendor/lib/modules/cfg80211.ko
    load_ko /vendor/lib/modules/mac80211.ko
    load_ko /vendor/lib/modules/88x2es.ko
    [ -e /dev/ttyS1 ] && chown bluetooth:bluetooth /dev/ttyS1 2>/dev/null && chmod 0660 /dev/ttyS1 2>/dev/null || true
    start vendor.bluetooth-1-0 2>/dev/null || true
    ;;
"Intel")
    echo Starting Intel Wi-Fi/BT
    stop vendor.bluetooth-1-0 2>/dev/null || true
    for g in 482 493; do
      [ -d "/sys/class/gpio/gpio$g" ] || echo "$g" > /sys/class/gpio/export 2>/dev/null || true
      [ -w "/sys/class/gpio/gpio$g/direction" ] && echo high > "/sys/class/gpio/gpio$g/direction" 2>/dev/null || true
    done
    load_ko /vendor/lib/modules/btintel.ko
    load_ko /vendor/lib/modules/btusb.ko
    load_ko /vendor/lib/backported_iwlwifi/compat.ko
    load_ko /vendor/lib/backported_iwlwifi/cfg80211.ko
    load_ko /vendor/lib/backported_iwlwifi/mac80211.ko
    load_ko /vendor/lib/backported_iwlwifi/iwlwifi.ko
    load_ko /vendor/lib/backported_iwlwifi/iwlmvm.ko
    hw=0
    while [ $hw -lt 20 ] && { [ ! -e /sys/class/bluetooth/hci0 ] || [ ! -d /sys/class/net/wlan0 ]; }; do
      hw=$((hw + 1))
      sleep 0.1
    done
    stop vendor.bluetooth-1-0 2>/dev/null || true
    start btlinux-1.0 2>/dev/null || true
    ;;
esac
EOF
    sh -n "$BUILD/multiwifi.sh.tmp" || { echo "multiwifi.sh syntax check failed" >&2; exit 1; }
    chown 0:2000 "$BUILD/multiwifi.sh.tmp"
    chmod 755 "$BUILD/multiwifi.sh.tmp"
    mv -f "$BUILD/multiwifi.sh.tmp" "$MW_TGT"
    chcon u:object_r:multiwifi_sh_exec:s0 "$MW_TGT" 2>/dev/null || true
fi

echo "=== VENDOR DF BEFORE ZERO ==="
df -h "$MNT"

/vendor/xbin/busybox dd if=/dev/zero of="$MNT/.zero_fill" bs=1048576 2>/dev/null || true
rm -f "$MNT/.zero_fill"
sync

umount "$MNT"
/vendor/xbin/busybox losetup -d "$LDEV" 2>/dev/null || true
LDEV=""

rc=0
/system/bin/e2fsck -fy "$IMG" || rc=$?
[ "$rc" -lt 4 ] || { echo "Post-e2fsck vendor.img failed rc=$rc" >&2; exit 1; }
/system/bin/e2fsck -fn "$IMG"
echo "VENDOR_IMG_OK"
'@).Replace("__VER__", $Version)

    $vOut = (Invoke-AdbSh $vendorPatchScript | Out-String)
    Write-Host ($vOut.Trim()) -ForegroundColor Gray
    if ($vOut -notmatch "VENDOR_IMG_OK") {
        throw "Патч vendor.img не завершился успешно!"
    }

    $vendorOutPath = Join-Path $OutDir "vendor.img"
    Invoke-Adb @("pull", "/data/local/tmp/rom_build/vendor.img", $vendorOutPath)
    Invoke-AdbSh "rm -f /data/local/tmp/rom_build/vendor.img"

    Write-Host "[5/6] Сборка и патч system.img на устройстве (System-As-Root)..." -ForegroundColor Yellow
    Invoke-Adb @("push", (Join-Path $BaseDir "system.img"), "/data/local/tmp/rom_build/system.img")

    $systemPatchScript = (@'
set -e
BUILD=/data/local/tmp/rom_build
IMG="$BUILD/system.img"
MNT="$BUILD/mnt_system"
LDEV=""

cleanup() {
    sync
    umount "$MNT" 2>/dev/null || true
    [ -n "$LDEV" ] && /vendor/xbin/busybox losetup -d "$LDEV" 2>/dev/null || true
}
trap cleanup EXIT

rc=0
/system/bin/e2fsck -fy "$IMG" >/dev/null 2>&1 || rc=$?
[ "$rc" -lt 4 ] || { echo "Pre-e2fsck system.img failed rc=$rc" >&2; exit 1; }

LDEV=$(/vendor/xbin/busybox losetup -f)
[ -n "$LDEV" ] || { echo "No free loop device" >&2; exit 1; }
/vendor/xbin/busybox losetup "$LDEV" "$IMG"
mount -t ext4 -o rw "$LDEV" "$MNT"

# Сохраняем ServicesIosdk, YandexTvPlatformServices, YandexTvPrivilegedServices,
# Bluetooth, webview, TvSettings,
# YandexTvSettings, YandexBleRemote, YandexTvInputService, SystemExtensionService, VendorConfig
rm -rf \
    "$MNT/system/priv-app/YandexUpdater" \
    "$MNT/system/priv-app/YandexSetupWizard" \
    "$MNT/system/priv-app/YandexTvBugReportSender" \
    "$MNT/system/priv-app/YandexAdvid" \
    "$MNT/system/priv-app/YandexRemoteChecker" \
    "$MNT/system/priv-app/YandexLiveTv" \
    "$MNT/system/app/YandexTvHome" \
    "$MNT/system/app/YandexTvKeyboard" \
    "$MNT/system/app/YandexDaydream" \
    "$MNT/system/app/YandexPrebuiltStub" \
    "$MNT/system/app/Kinopoisk" \
    "$MNT/system/openstation"

find "$MNT" -name '*:Zone.Identifier*' -exec rm -f {} + 2>/dev/null || true

# Установка OpenStationLauncher и OpenStationIME как предустановленных системных приложений
mkdir -p "$MNT/system/app/OpenStationLauncher" "$MNT/system/app/OpenStationIME"
cp -f "$BUILD/payload/app/OpenStationLauncher/OpenStationLauncher.apk" "$MNT/system/app/OpenStationLauncher/OpenStationLauncher.apk"
cp -f "$BUILD/payload/app/OpenStationIME/OpenStationIME.apk" "$MNT/system/app/OpenStationIME/OpenStationIME.apk"

chown -R 0:0 "$MNT/system/app/OpenStationLauncher" "$MNT/system/app/OpenStationIME"
chmod 755 "$MNT/system/app/OpenStationLauncher" "$MNT/system/app/OpenStationIME"
chmod 644 "$MNT/system/app/OpenStationLauncher/OpenStationLauncher.apk" "$MNT/system/app/OpenStationIME/OpenStationIME.apk"
chcon -R u:object_r:system_file:s0 "$MNT/system/app/OpenStationLauncher" "$MNT/system/app/OpenStationIME" 2>/dev/null || true

# Политика выдачи runtime-прав OpenStationLauncher на первом старте
mkdir -p "$MNT/system/etc/default-permissions"
cp -f "$BUILD/payload/meta/default-permissions-openstation.xml" "$MNT/system/etc/default-permissions/default-permissions-openstation.xml"
chown 0:0 "$MNT/system/etc/default-permissions/default-permissions-openstation.xml"
chmod 644 "$MNT/system/etc/default-permissions/default-permissions-openstation.xml"
chcon u:object_r:system_file:s0 "$MNT/system/etc/default-permissions/default-permissions-openstation.xml" 2>/dev/null || true

# Полезная нагрузка OpenStation (демон, библиотеки, VAD/KWS модели, cacert, config.default.json, manifest)
mkdir -p "$MNT/system/openstation"
cp -rf "$BUILD/payload/openstation/." "$MNT/system/openstation/"
chown -R 0:0 "$MNT/system/openstation"
find "$MNT/system/openstation" -type d -exec chmod 755 {} +
find "$MNT/system/openstation" -type f -exec chmod 644 {} +
chmod 755 "$MNT/system/openstation/openstationd" "$MNT/system/openstation/lib/libonnxruntime.so" "$MNT/system/openstation/lib/libsherpa-onnx-c-api.so"
chcon -R u:object_r:system_file:s0 "$MNT/system/openstation" 2>/dev/null || true

# Фирменная анимация загрузки OpenStation Max + резервная копия стоковой внутри /system/openstation/
if [ -f "$BUILD/payload/meta/bootanimation.zip.stock" ]; then
    cp -f "$BUILD/payload/meta/bootanimation.zip.stock" "$MNT/system/openstation/bootanimation.zip.stock"
    chown 0:0 "$MNT/system/openstation/bootanimation.zip.stock"
    chmod 644 "$MNT/system/openstation/bootanimation.zip.stock"
    chcon u:object_r:system_file:s0 "$MNT/system/openstation/bootanimation.zip.stock" 2>/dev/null || true
elif [ -f "$BUILD/payload/meta/bootanimation.zip" ] && [ -f "$MNT/system/media/bootanimation.zip" ]; then
    cp -f "$MNT/system/media/bootanimation.zip" "$MNT/system/openstation/bootanimation.zip.stock"
    chown 0:0 "$MNT/system/openstation/bootanimation.zip.stock"
    chmod 644 "$MNT/system/openstation/bootanimation.zip.stock"
    chcon u:object_r:system_file:s0 "$MNT/system/openstation/bootanimation.zip.stock" 2>/dev/null || true
fi
if [ -f "$BUILD/payload/meta/bootanimation.zip" ]; then
    mkdir -p "$MNT/system/media"
    cp -f "$BUILD/payload/meta/bootanimation.zip" "$MNT/system/media/bootanimation.zip"
    chown 0:0 "$MNT/system/media/bootanimation.zip"
    chmod 644 "$MNT/system/media/bootanimation.zip"
    chcon u:object_r:system_file:s0 "$MNT/system/media/bootanimation.zip" 2>/dev/null || true
fi

# Фирменный логотип матричного LED-экрана на старте (/sbin/bootlogod)
if [ -f "$BUILD/payload/meta/bootlogod" ]; then
    mkdir -p "$MNT/sbin"
    cp -f "$BUILD/payload/meta/bootlogod" "$MNT/sbin/bootlogod"
    chown 0:0 "$MNT/sbin/bootlogod"
    chmod 755 "$MNT/sbin/bootlogod"
    chcon u:object_r:rootfs:s0 "$MNT/sbin/bootlogod" 2>/dev/null || true
fi

# Патч /system/etc/prop.default (раннее включение USB/TCP ADB и перехват кнопок на OpenStation)
PD="$MNT/system/etc/prop.default"
[ -f "$PD" ] || { echo "Missing system/etc/prop.default" >&2; exit 1; }
: > "$BUILD/prop_default.tmp"
s_pusb=0
s_padb=0
s_sadb=0
s_tv=0
s_inp=0
s_set=0
s_ver=0
while IFS= read -r line || [ -n "$line" ]; do
    cl=$(printf '%s' "$line" | tr -d '\r')
    case "$cl" in
        persist.sys.usb.config=*)
            printf 'persist.sys.usb.config=adb\n' >> "$BUILD/prop_default.tmp"
            s_pusb=1
            ;;
        persist.adb.tcp.port=*)
            printf 'persist.adb.tcp.port=5555\n' >> "$BUILD/prop_default.tmp"
            s_padb=1
            ;;
        service.adb.tcp.port=*)
            printf 'service.adb.tcp.port=5555\n' >> "$BUILD/prop_default.tmp"
            s_sadb=1
            ;;
        yndx.intercept.tv.key=*)
            printf 'yndx.intercept.tv.key=com.openstation.launcher\n' >> "$BUILD/prop_default.tmp"
            s_tv=1
            ;;
        yndx.intercept.input.key=*)
            printf 'yndx.intercept.input.key=com.openstation.launcher,com.yandex.tv.live\n' >> "$BUILD/prop_default.tmp"
            s_inp=1
            ;;
        yndx.intercept.settings.key=*)
            printf 'yndx.intercept.settings.key=com.yandex.tv.settings\n' >> "$BUILD/prop_default.tmp"
            s_set=1
            ;;
        ro.openstation.version=*)
            printf 'ro.openstation.version=__VER__\n' >> "$BUILD/prop_default.tmp"
            s_ver=1
            ;;
        *)
            printf '%s\n' "$cl" >> "$BUILD/prop_default.tmp"
            ;;
    esac
done < "$PD"
[ "$s_pusb" -eq 1 ] || printf 'persist.sys.usb.config=adb\n' >> "$BUILD/prop_default.tmp"
[ "$s_padb" -eq 1 ] || printf 'persist.adb.tcp.port=5555\n' >> "$BUILD/prop_default.tmp"
[ "$s_sadb" -eq 1 ] || printf 'service.adb.tcp.port=5555\n' >> "$BUILD/prop_default.tmp"
[ "$s_tv"   -eq 1 ] || printf 'yndx.intercept.tv.key=com.openstation.launcher\n' >> "$BUILD/prop_default.tmp"
[ "$s_inp"  -eq 1 ] || printf 'yndx.intercept.input.key=com.openstation.launcher,com.yandex.tv.live\n' >> "$BUILD/prop_default.tmp"
[ "$s_set"  -eq 1 ] || printf 'yndx.intercept.settings.key=com.yandex.tv.settings\n' >> "$BUILD/prop_default.tmp"
[ "$s_ver"  -eq 1 ] || printf 'ro.openstation.version=__VER__\n' >> "$BUILD/prop_default.tmp"
cp -f "$BUILD/prop_default.tmp" "$PD"
chown 0:0 "$PD"
chmod 644 "$PD"
chcon u:object_r:system_file:s0 "$PD" 2>/dev/null || true
rm -f "$BUILD/prop_default.tmp"

echo "=== SYSTEM DF BEFORE ZERO ==="
df -h "$MNT"

/vendor/xbin/busybox dd if=/dev/zero of="$MNT/.zero_fill" bs=1048576 2>/dev/null || true
rm -f "$MNT/.zero_fill"
sync

umount "$MNT"
/vendor/xbin/busybox losetup -d "$LDEV" 2>/dev/null || true
LDEV=""

rc=0
/system/bin/e2fsck -fy "$IMG" || rc=$?
[ "$rc" -lt 4 ] || { echo "Post-e2fsck system.img failed rc=$rc" >&2; exit 1; }
/system/bin/e2fsck -fn "$IMG"
echo "SYSTEM_IMG_OK"
'@).Replace("__VER__", $Version)

    $sOut = (Invoke-AdbSh $systemPatchScript | Out-String)
    Write-Host ($sOut.Trim()) -ForegroundColor Gray
    if ($sOut -notmatch "SYSTEM_IMG_OK") {
        throw "Патч system.img не завершился успешно!"
    }

    $systemOutPath = Join-Path $OutDir "system.img"
    Invoke-Adb @("pull", "/data/local/tmp/rom_build/system.img", $systemOutPath)

    Write-Host "[6/6] Финализация vbmeta.img, logo.img, rom_manifest.json и архива ZIP..." -ForegroundColor Yellow
    $vbmetaOutPath = Join-Path $OutDir "vbmeta.img"
    Copy-Item -Force (Join-Path $BaseDir "vbmeta.img") $vbmetaOutPath

    $partList = @("vbmeta", "vendor", "system")
    $specInputs = @(
        @{ Key = "vbmeta"; Name = "vbmeta.img"; Path = $vbmetaOutPath },
        @{ Key = "vendor"; Name = "vendor.img"; Path = $vendorOutPath },
        @{ Key = "system"; Name = "system.img"; Path = $systemOutPath }
    )
    $zipEntries = @(
        @{ src = $vbmetaOutPath; arc = "vbmeta.img" },
        @{ src = $vendorOutPath; arc = "vendor.img" },
        @{ src = $systemOutPath; arc = "system.img" }
    )
    if ($BootLogoImg -and (Test-Path $BootLogoImg)) {
        $logoOutPath = Join-Path $OutDir "logo.img"
        Copy-Item -Force $BootLogoImg $logoOutPath
        $partList += "logo"
        $specInputs += @{ Key = "logo"; Name = "logo.img"; Path = $logoOutPath }
        $zipEntries += @{ src = $logoOutPath; arc = "logo.img" }
    }

    $imgSpecs = [ordered]@{}
    foreach ($pair in $specInputs) {
        $fi = Get-Item $pair.Path
        $sha = (Get-FileHash -Path $pair.Path -Algorithm SHA256).Hash.ToLowerInvariant()
        $imgSpecs[$pair.Key] = [ordered]@{
            fileName = $pair.Name
            size     = [int64]$fi.Length
            sha256   = $sha
        }
        Write-Host ("  OK: {0,-12} {1,12:N0} байт  sha256:{2}..." -f $pair.Name, $fi.Length, $sha.Substring(0, 16)) -ForegroundColor DarkGreen
    }

    $buildUtc = [DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")
    $innerManifest = [ordered]@{
        name         = "OpenStation Max Service ROM"
        device       = "yandexstation_2"
        version      = $Version
        buildTimeUtc = $buildUtc
        baseSource   = "YAOSX 1.99"
        partitions   = $partList
        files        = $imgSpecs
    }
    $innerJson = (($innerManifest | ConvertTo-Json -Depth 6) -replace "`r`n", "`n") + "`n"
    [System.IO.File]::WriteAllText($ManifestNoArchive, $innerJson, [System.Text.UTF8Encoding]::new($false))

    $romManifestPath = Join-Path $OutDir "rom_manifest.json"
    if (-not $SkipZip) {
        $zipName = "OpenStationMax-ROM-v$Version.zip"
        $zipPath = Join-Path $DistDir $zipName
        if (Test-Path $zipPath) { Remove-Item -Force $zipPath }

        $zipEntries += @{ src = $ManifestNoArchive; arc = "rom_manifest.json" }
        $zipSpecObj = [ordered]@{
            zipPath = $zipPath
            entries = $zipEntries
        }
        $zipSpecPath = Join-Path $StageDir "zip_spec.json"
        [System.IO.File]::WriteAllText($zipSpecPath, ($zipSpecObj | ConvertTo-Json -Depth 5), [System.Text.UTF8Encoding]::new($false))

        $pyZipScript = @'
import json, sys, zipfile
spec = json.load(open(sys.argv[1], "r", encoding="utf-8-sig"))
with zipfile.ZipFile(spec["zipPath"], "w", compression=zipfile.ZIP_DEFLATED, allowZip64=True, compresslevel=6) as zf:
    for e in spec["entries"]:
        print(f"  packing {e['arc']}...", flush=True)
        zf.write(e["src"], arcname=e["arc"])
with zipfile.ZipFile(spec["zipPath"], "r") as zf:
    bad = zf.testzip()
    if bad is not None:
        raise RuntimeError(f"Zip CRC error in {bad}")
print("ZIP_OK")
'@
        $pyZipFile = Join-Path $StageDir "mk_zip.py"
        [System.IO.File]::WriteAllText($pyZipFile, $pyZipScript, [System.Text.UTF8Encoding]::new($false))
        $zipOut = (& $PythonExe $pyZipFile $zipSpecPath | Out-String)
        Write-Host ($zipOut.Trim()) -ForegroundColor Gray
        if ($LASTEXITCODE -ne 0 -or $zipOut -notmatch "ZIP_OK") {
            throw "Не удалось упаковать архив ROM: $zipOut"
        }

        $zipInfo = Get-Item $zipPath
        $zipSha = (Get-FileHash -Path $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $innerManifest["archive"] = [ordered]@{
            fileName = $zipName
            size     = [int64]$zipInfo.Length
            sha256   = $zipSha
            tag      = "v$Version-rom"
        }
        Write-Host ("  ZIP: {0} ({1:N2} МБ, sha256:{2}...)" -f $zipName, ($zipInfo.Length / 1MB), $zipSha.Substring(0, 16)) -ForegroundColor Cyan
    }

    $outerJson = (($innerManifest | ConvertTo-Json -Depth 6) -replace "`r`n", "`n") + "`n"
    [System.IO.File]::WriteAllText($romManifestPath, $outerJson, [System.Text.UTF8Encoding]::new($false))

    Write-Host ""
    Write-Host "=== Сервисные образы OpenStation Max v$Version успешно собраны! ===" -ForegroundColor Green
    Write-Host "  Образы : $OutDir" -ForegroundColor Gray
    if (-not $SkipZip) {
        Write-Host "  Релиз  : $DistDir\OpenStationMax-ROM-v$Version.zip" -ForegroundColor Gray
    }
    Write-Host "  Прошить: Запустите FLASH_SERVICE_PORT.bat" -ForegroundColor Cyan
} finally {
    try { Invoke-AdbSh "rm -rf /data/local/tmp/rom_build" 2>$null | Out-Null } catch {}
    if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir -ErrorAction SilentlyContinue }
}
