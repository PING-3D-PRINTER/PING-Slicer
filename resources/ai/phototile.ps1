# PING 照片磚：不開視窗，一道指令出可以印的檔。給客戶電腦上的 AI 助理（例如 Claude Code）呼叫。
# 只用 Windows 內建的東西（PowerShell 5.1、Edge）。每個動作最後印一份 JSON；ok=false 時 message 可以直接念給使用者聽。
#
#   list          列出材料庫裡校正過的組合
#   preview       只出模擬圖（沒校正過的料會標示為「估計」）
#   make          出模擬圖＋切好的檔（兩支料要一起校正過，否則不產生檔案）
#   calib-make    出校正片（切好的檔），印完拍照用
#   calib-read    讀校正片照片；加 -Save 才寫進材料庫
#   check-printer 查機台：有沒有混色功能、是不是閒著（只讀）
#   send          把檔案傳到機台（不會開始印）
#   start         開始印。一定要使用者看過模擬圖、回覆平台已清空與料已裝好，才可以加 -UserConfirmed
param(
  [Parameter(Mandatory = $true, Position = 0)]
  [ValidateSet('list', 'preview', 'make', 'calib-make', 'calib-read', 'check-printer', 'send', 'start')]
  [string]$Action,
  [string]$Image, [string]$Out,
  [string]$Printer = 'FD300', [double]$Nozzle = 0.4,
  [string]$MaterialA, [string]$MaterialB, [string]$ColorA, [string]$ColorB, [string]$Type = 'PLA',
  [double]$Width = 0, [double]$Height = 0, [int]$Levels = 4,
  [switch]$WhiteBackground, [double]$BackgroundTolerance = 24,
  [string]$Strip, [string]$Corners, [switch]$Save,
  [string]$Ip, [string]$File, [string]$ApiKey, [switch]$UserConfirmed,
  [string]$App, [string]$Library
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$utf8 = New-Object System.Text.UTF8Encoding $false
[Console]::OutputEncoding = $utf8
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$Resources = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$WebDir = Join-Path $Resources 'web\phototile'
$Profiles = Join-Path $Resources 'profiles\PING'

function Stop-With([string]$Code, [string]$Message, $Extra) {
  $e = New-Object System.Exception $Message
  $e.Data['code'] = $Code
  if ($Extra) { $e.Data['extra'] = $Extra }
  throw $e
}
function Write-Result($Obj, [int]$Exit) {
  $json = $Obj | ConvertTo-Json -Depth 12
  if ($script:OutDir -and (Test-Path -LiteralPath $script:OutDir)) { [IO.File]::WriteAllText((Join-Path $script:OutDir 'result.json'), $json, $utf8) }
  [Console]::Out.WriteLine($json)
  exit $Exit
}
function Read-Json([string]$Path) { ConvertFrom-Json ([IO.File]::ReadAllText($Path, $utf8)) }

# 只關自己開的那個程序與它的子程序
function Stop-Tree([int]$Id) { $ErrorActionPreference = 'Continue'; & "$env:SystemRoot\System32\taskkill.exe" /T /F /PID $Id 2>&1 | Out-Null }
function Full-Path([string]$P) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($P) }

# ---------- 找程式、材料庫 ----------
function Get-App {
  $dir = if ($App) { $App } else { Split-Path $Resources -Parent }
  $exe = if ($dir -like '*.exe') { $dir } else { Join-Path $dir 'ping-slicer.exe' }
  if (-not (Test-Path -LiteralPath $exe)) { Stop-With 'APP_NOT_FOUND' "找不到 ping-slicer.exe（$exe）。" }
  $exe
}
function Get-LibraryPath {
  if ($Library) { return (Full-Path $Library) }
  $roots = @(Join-Path $env:APPDATA 'PINGSlicer'; Join-Path $env:APPDATA 'PINGSlicer-Internal')
  # 正式版與廠內測試版的設定資料夾分開。廠內測試版安裝資料夾帶 Beta／測試字樣。
  # 安裝包會寫 channel.txt（正式版＝空、測試版＝T 號）；沒有這個檔才看資料夾名稱。
  $home1 = if ($App) { if ($App -like '*.exe') { Split-Path (Full-Path $App) -Parent } else { Full-Path $App } } else { Split-Path $Resources -Parent }
  $ch = Join-Path $home1 'resources\ai\channel.txt'
  $test = if (Test-Path -LiteralPath $ch) { [IO.File]::ReadAllText($ch, $utf8).Trim() -ne '' } else { (Split-Path $home1 -Leaf) -match 'Beta|Internal|測試' }
  if ($Save -and -not (Test-Path -LiteralPath $ch)) { Stop-With 'LIBRARY_UNKNOWN' '判斷不出這是正式版還是測試版，不知道該存進哪一份材料庫。請更新 PING Slicer。' }
  $side = Join-Path $home1 'data_dir'                    # 程式旁邊有 data_dir 就用它（跟視窗版同一條規則）
  $root = if (Test-Path -LiteralPath $side) { $side } elseif ($test) { $roots[1] } else { $roots[0] }
  Join-Path $root 'phototile\material_library.json'
}
function Get-Edge {
  foreach ($k in 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\msedge.exe', 'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\msedge.exe') {
    if (Test-Path $k) { $p = (Get-Item $k).GetValue(''); if ($p -and (Test-Path -LiteralPath $p)) { return $p } }
  }
  foreach ($r in ${env:ProgramFiles(x86)}, $env:ProgramFiles) {
    if ($r) { $p = Join-Path $r 'Microsoft\Edge\Application\msedge.exe'; if (Test-Path -LiteralPath $p) { return $p } }
  }
  Stop-With 'EDGE_NOT_FOUND' '這台電腦找不到 Microsoft Edge，照片磚要靠它計算。'
}

# ---------- 用 Edge 無頭模式跑 cli.html ----------
function Invoke-Page([hashtable]$Job, [string]$InputFile, [string]$WorkDir, [int]$TimeoutSec = 240) {
  $edge = Get-Edge
  $token = [guid]::NewGuid().ToString('N')
  $listener = $null; $port = 0
  foreach ($try in 1..20) {
    $port = Get-Random -Minimum 20000 -Maximum 60000
    $l = New-Object Net.HttpListener; $l.Prefixes.Add("http://localhost:$port/$token/")
    try { $l.Start(); $listener = $l; break } catch { $l.Close() }
  }
  if (-not $listener) { Stop-With 'NO_PORT' '開不了本機的暫時連線，請再試一次。' }
  $proc = $null; $result = $null
  $mime = @{ '.html' = 'text/html; charset=utf-8'; '.js' = 'text/javascript; charset=utf-8'; '.css' = 'text/css; charset=utf-8'; '.json' = 'application/json; charset=utf-8' }
  try {
    $udd = Join-Path $WorkDir 'edge'
    $a = "--headless=new --disable-gpu --no-first-run --do-not-de-elevate --no-default-browser-check --disable-extensions --disable-sync --disable-background-timer-throttling --window-size=1500,1100 --user-data-dir=`"$udd`" http://localhost:$port/$token/cli.html"
    $proc = Start-Process -FilePath $edge -ArgumentList $a -PassThru -WindowStyle Hidden
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ($null -eq $result) {
      $ar = $listener.BeginGetContext($null, $null)
      while (-not $ar.AsyncWaitHandle.WaitOne(500)) {
        if ((Get-Date) -gt $deadline) { Stop-With 'TIMEOUT' "照片磚計算超過 $TimeoutSec 秒沒有完成。" }
      }
      $ctx = $listener.EndGetContext($ar); $rq = $ctx.Request; $rs = $ctx.Response
      try {
        $path = [Uri]::UnescapeDataString($rq.Url.AbsolutePath).Substring($token.Length + 2)
        if ($rq.HttpMethod -eq 'POST') {
          $ms = New-Object IO.MemoryStream; $rq.InputStream.CopyTo($ms); $bytes = $ms.ToArray()
          if ($path -eq 'result') { $result = ConvertFrom-Json $utf8.GetString($bytes) }
          elseif ($path -eq 'file' -and $rq.Url.Query -match '^\?name=(preview\.png|check\.png|tile\.3mf|material_library\.json)$') { [IO.File]::WriteAllBytes((Join-Path $WorkDir $Matches[1]), $bytes) }
          else { $rs.StatusCode = 404 }
        } else {
          $body = $null
          if ($path -eq 'job') { $body = $utf8.GetBytes(($Job | ConvertTo-Json -Depth 8)); $rs.ContentType = $mime['.json'] }
          elseif ($path -eq 'input' -and $InputFile) { $body = [IO.File]::ReadAllBytes($InputFile); $rs.ContentType = 'application/octet-stream' }
          elseif ($path -match '^[A-Za-z0-9_]+\.(html|js|css)$') { $f = Join-Path $WebDir $path; if (Test-Path -LiteralPath $f) { $body = [IO.File]::ReadAllBytes($f); $rs.ContentType = $mime['.' + $Matches[1]] } }
          if ($null -eq $body) { $rs.StatusCode = 404 } else { $rs.ContentLength64 = $body.Length; $rs.OutputStream.Write($body, 0, $body.Length) }
        }
      } finally { $rs.Close() }
    }
  } finally {
    if ($proc) { Stop-Tree $proc.Id; $null = $proc.WaitForExit(5000) }   # 只關自己開的這個 Edge
    $listener.Close()
  }
  if (-not $result.ok) {
    $extra = @{}; $result.PSObject.Properties | Where-Object { $_.Name -notin 'ok', 'code', 'message' } | ForEach-Object { $extra[$_.Name] = $_.Value }
    Stop-With $result.code $result.message $extra
  }
  $result
}

# ---------- 機型參數 ----------
function Read-Profile([string]$Sub, [string]$Name) {
  $p = Join-Path $Profiles "$Sub\$Name.json"
  if (-not (Test-Path -LiteralPath $p)) { Stop-With 'PROFILE' "找不到參數檔：$Name" }
  $d = Read-Json $p; $h = [ordered]@{}
  $inh = $d.PSObject.Properties['inherits']
  if ($inh -and $inh.Value) { $h = Read-Profile $Sub $inh.Value }
  foreach ($x in $d.PSObject.Properties) { $h[$x.Name] = $x.Value }
  $h
}
# 越往上噴頭搆得到的範圍越小。數字抄自 src/libslic3r/GCode/PingDeltaReach.cpp（pe／arm／R），新增機型兩邊一起加；
# 這裡只為了早一點告訴使用者，切片時程式自己還會再擋一次。
$Reach = @{
  'FD300 Pro' = @{ pe = 341.157; arm = 336.76; R = 175.5 }; 'FD450 Pro' = @{ pe = 714.57; arm = 520; R = 266.24 }
  'FD600 Pro' = @{ pe = 685.398; arm = 634.1; R = 318.31 }; 'FD800 Pro' = @{ pe = 728.66; arm = 986.5; R = 534.86 }
  'FD300' = @{ pe = 337.265; arm = 334.54; R = 155.8 }
}
function Get-BedDiameter($Points) {
  $inv = [Globalization.CultureInfo]::InvariantCulture; $r = 0
  foreach ($pt in $Points) { $xy = "$pt".Trim() -split 'x'; $d = [Math]::Sqrt([Math]::Pow([double]::Parse($xy[0], $inv), 2) + [Math]::Pow([double]::Parse($xy[1], $inv), 2)); if ($d -gt $r) { $r = $d } }
  [Math]::Round($r * 2)
}
function Get-Machine {
  $noz = $Nozzle.ToString('0.0', [Globalization.CultureInfo]::InvariantCulture)
  if ([Math]::Abs([double]::Parse($noz, [Globalization.CultureInfo]::InvariantCulture) - $Nozzle) -gt 0.001) { Stop-With 'PRINTER' "照片磚沒有 $Nozzle 噴嘴的設定。" }
  $model = ($Printer -replace '\s*同進照片磚\s*$', '').Trim()
  $name = "$model 同進照片磚 $noz nozzle"
  if (-not (Test-Path -LiteralPath (Join-Path $Profiles "machine\$name.json"))) {
    $have = @(Get-ChildItem -LiteralPath (Join-Path $Profiles 'machine') -Filter '*同進照片磚*nozzle.json' | Where-Object { $_.Name -like 'FD*' } | ForEach-Object { $_.BaseName -replace ' 同進照片磚', '' -replace ' nozzle', '' })
    Stop-With 'PRINTER' "照片磚沒有「$model＋$noz 噴嘴」這個組合。" @{ supported = $have }
  }
  if ($model -notlike 'FD*') { Stop-With 'PRINTER' "$model 是四料機型，這道指令目前只支援兩支料的機型；四料請開 PING Slicer 的照片磚工作室。" }
  $m = Read-Profile 'machine' $name
  @{ name = $name; model = $model; cfg = $m; bed = @{ d = Get-BedDiameter $m['printable_area']; maxH = [double]$m['printable_height']; geo = $Reach[$model] } }
}
# 把機型、製程、線材攤平成 3MF 內的 project_settings（命令列一次只吃一支線材，所以整份設定放進檔案裡）
function Add-Settings([string]$Tile, $Mach, [string]$PartsFrom) {
  $zip = [IO.Compression.ZipFile]::Open($Tile, 'Update')
  try {
    $rd = New-Object IO.StreamReader ($zip.GetEntry('Metadata/model_settings.config').Open()), $utf8
    try { $xml = [xml]$rd.ReadToEnd() } finally { $rd.Close() }
    $colors = @{}
    foreach ($part in $xml.SelectNodes('//part')) {
      $n = $part.SelectSingleNode("metadata[@key='name']"); $ex = $part.SelectSingleNode("metadata[@key='extruder']")
      if ($n -and $ex -and $n.value -match 'S[01](\.\d+)?$') { $colors[[int]$ex.value] = $(if ($n.value -match '#[0-9A-Fa-f]{6}') { $Matches[0] } else { '#808080' }) }
    }
    $count = ($colors.Keys | Measure-Object -Maximum).Maximum
    if (-not $count -or $count -ne $colors.Count) { Stop-With 'TILE' '照片磚檔案的零件編號不連續，不能切片。' }
    $col = @(1..$count | ForEach-Object { $colors[$_] })
    $fil = @($Mach.cfg['default_filament_profile'])[0]; $prc = $Mach.cfg['default_print_profile']
    $c = [ordered]@{}
    $drop = 'inherits', 'setting_id', 'instantiation', 'type', 'name', 'from', 'alias', 'filament_id', 'compatible_printers', 'compatible_printers_condition', 'version', 'renamed_from', 'description'
    foreach ($set in $Mach.cfg, (Read-Profile 'process' $prc)) { foreach ($k in $set.Keys) { if ($k -notin $drop) { $c[$k] = $set[$k] } } }
    $f = Read-Profile 'filament' $fil
    foreach ($k in $f.Keys) { if ($k -notin $drop) { $v = $f[$k]; if ($v -is [array] -and $v.Count) { $c[$k] = @(1..$count | ForEach-Object { $v[0] }) } else { $c[$k] = $v } } }
    $c['filament_colour'] = $col; $c['filament_multi_colour'] = $col
    $c['filament_colour_type'] = @($col | ForEach-Object { '1' }); $c['filament_map'] = @($col | ForEach-Object { '1' })
    $c['filament_settings_id'] = @($col | ForEach-Object { $fil }); $c['filament_ids'] = @($col | ForEach-Object { '' })
    $c['printer_settings_id'] = $Mach.name; $c['print_settings_id'] = $prc
    $c['name'] = 'project_settings'; $c['from'] = 'project'; $c['version'] = '2.3.2.0'
    $c['flush_volumes_matrix'] = @(foreach ($i in 1..$count) { foreach ($j in 1..$count) { if ($i -eq $j) { '0' } else { '140' } } })
    $c['flush_volumes_vector'] = @(1..(2 * $count) | ForEach-Object { '140' })
    $old = $zip.GetEntry('Metadata/project_settings.config'); if ($old) { $old.Delete() }
    $w = New-Object IO.StreamWriter ($zip.CreateEntry('Metadata/project_settings.config').Open()), $utf8
    try { $w.Write(($c | ConvertTo-Json -Depth 8)) } finally { $w.Close() }
  } finally { $zip.Dispose() }
}

# ---------- 切片＋檢查 ----------
function Invoke-Slice([string]$Tile, [string]$WorkDir) {
  $exe = Get-App; $o = Join-Path $WorkDir 'o'; $dd = Join-Path $WorkDir 'dd'
  New-Item -ItemType Directory -Force $o, $dd | Out-Null
  $p = Start-Process -FilePath $exe -ArgumentList "--slice 0 --datadir `"$dd`" --outputdir `"$o`" `"$Tile`"" -PassThru -WindowStyle Hidden -WorkingDirectory $WorkDir
  $null = $p.Handle
  if (-not $p.WaitForExit(1500000)) { Stop-Tree $p.Id; Stop-With 'SLICE_TIMEOUT' '切片超過 25 分鐘沒有完成。' }
  $g = Join-Path $o 'plate_1.gcode'
  if ($p.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $g)) {
    $why = ''; $rj = Join-Path $o 'result.json'; if (Test-Path -LiteralPath $rj) { try { $why = (Read-Json $rj).error_string } catch {} }
    Stop-With 'SLICE_FAILED' "切片失敗（代碼 $($p.ExitCode)）$(if ($why) { "：$why" })"
  }
  $g
}
# 可以印的條件：每一次換色都已經是混色指令；留著任何一個單獨的 T0、T1… 都不算
function Test-Gcode([string]$Path) {
  $bare = 0; $mix = 0; $bad = 0; $s = @{}; $minS = 9.0; $maxS = -1.0; $inv = [Globalization.CultureInfo]::InvariantCulture
  foreach ($raw in [IO.File]::ReadLines($Path)) {
    if ($raw.Length -eq 0) { continue }
    $line = $raw.TrimStart(); if ($line.Length -eq 0) { continue }
    $c0 = $line[0]
    if ($c0 -eq 'T') { if ($line -match '^T\d+(\s|;|$)') { $bare++ } }
    elseif ($c0 -eq 'M') { if ($line -match '^M6051(\s|;|$)') { if ($line -match '^M6051 S(\d+(\.\d+)?)\s*(;.*)?$') { $mix++; $v = [double]::Parse($Matches[1], $inv); if ($v -lt $minS) { $minS = $v }; if ($v -gt $maxS) { $maxS = $v } } else { $bad++ } } }
    elseif ($c0 -eq ';') {
      if ($line -match '^; estimated printing time \(normal mode\) = (.+)$') { $s.time = $Matches[1] }
      elseif ($line -match '^; total filament used \[g\] = ([\d.]+)') { $s.gram = [double]::Parse($Matches[1], $inv) }
      elseif ($line -match '^; generated by (.+)$') { $s.by = $Matches[1] }
      elseif ($line -match '^; printer_settings_id = (.+)$') { $s.printer = $Matches[1] }
      elseif ($line -match '^; nozzle_diameter = ([\d.]+)') { $s.nozzle = [double]::Parse($Matches[1], $inv) }
      elseif ($line -match '^; printable_area = (.+)$') { $s.bed = Get-BedDiameter ($Matches[1] -split ',') }
    }
  }
  if ($bare -gt 0) { Stop-With 'NOT_CONVERTED' "這份檔案裡還有 $bare 個沒轉成混色指令的換料動作，不能印。請更新 PING Slicer 再試。" }
  if ($bad -gt 0 -or $mix -lt 2 -or $minS -lt 0 -or $maxS -gt 1) { Stop-With 'NOT_CONVERTED' '這份檔案裡的混色指令不對，不能印。' }
  if (-not $s.time) { Stop-With 'NOT_CONVERTED' '這份檔案沒有切完整，不能印。' }
  $s.mix = $mix; $s
}
function Complete-File([string]$WorkDir, $Mach, [string]$Name) {
  $tile = Join-Path $WorkDir 'tile.3mf'
  Add-Settings $tile $Mach
  $g = Invoke-Slice $tile $WorkDir
  $chk = Test-Gcode $g                                    # 不合格就丟例外；檔案在暫存資料夾裡，跟著清掉
  $gc = Join-Path $script:OutDir "$Name.gcode"; $mf = Join-Path $script:OutDir "$Name.3mf"
  Copy-Item -LiteralPath $g $gc -Force; Copy-Item -LiteralPath $tile $mf -Force
  @{ gcode = $gc; project = $mf; time = $chk.time; grams = $chk.gram; slicer = $chk.by; printerProfile = $chk.printer; mixCommands = $chk.mix }
}

# ---------- 機台（Moonraker） ----------
function Get-Base {
  if ($Ip -notmatch '^[A-Za-z0-9.\-]+(:\d+)?$') { Stop-With 'NEED_IP' '請給機台的 IP（機台螢幕的網路頁看得到）。' }
  "http://$Ip"
}
function Invoke-Machine([string]$Path, [string]$Method = 'GET') {
  $h = @{}; if ($ApiKey) { $h['X-Api-Key'] = $ApiKey }
  try { $r = Invoke-WebRequest -UseBasicParsing -Uri ((Get-Base) + $Path) -Method $Method -Headers $h -TimeoutSec 15 }
  catch {
    $code = 0; if ($_.Exception.Response) { $code = [int]$_.Exception.Response.StatusCode }
    if ($code -in 401, 403) { Stop-With 'PRINTER_AUTH' '機台要求密碼（資安版機型）。請使用者提供這台的 API key。' }
    if ($code) { Stop-With 'PRINTER_ERROR' "機台回了錯誤（$code）：$Path" }
    Stop-With 'PRINTER_OFFLINE' "連不上 $Ip。請確認機台開著、跟這台電腦在同一個網路、IP 沒打錯。"
  }
  (ConvertFrom-Json $utf8.GetString($r.RawContentStream.ToArray())).result
}
function Get-PrinterInfo {
  $objs = @((Invoke-Machine '/printer/objects/list').objects)
  $st = (Invoke-Machine '/printer/objects/query?print_stats&webhooks&configfile=settings').status
  $cfg = $st.configfile.settings; $noz = $null; $dia = $null
  if ($cfg.extruder) { $noz = [double]$cfg.extruder.nozzle_diameter }
  if ($cfg.printer) { if ($cfg.printer.print_radius) { $dia = [double]$cfg.printer.print_radius * 2 } elseif ($cfg.printer.delta_radius) { $dia = $null } }
  @{ ready = ($st.webhooks.state -eq 'ready'); state = $st.print_stats.state; printing = $st.print_stats.filename
     mixing = [bool]($objs | Where-Object { $_ -ieq 'gcode_macro M6051' }); nozzleInConfig = $noz; bedDiameter = $dia }
}
function Assert-Idle($I) {
  if (-not $I.ready) { Stop-With 'PRINTER_NOT_READY' '機台目前不是待命狀態，請先看機台螢幕上的訊息。' }
  if ($I.state -in 'printing', 'paused') { Stop-With 'PRINTER_BUSY' "機台正在印東西，現在不能開始。等它印完、把成品取下再試。" }
}
# 傳檔與開印前都要過：檔案是給這一種機台切的。平台大小不同會撞機，一律擋；噴嘴口徑機台設定檔常常沒跟著改，只提醒。
function Assert-Fits($Chk, $I) {
  if (-not $I.mixing) { Stop-With 'NO_MIXING' '這台機台沒有混色功能（找不到 M6051），不能印照片磚。' }
  if ($Chk.bed -and $I.bedDiameter -and [Math]::Abs($Chk.bed - $I.bedDiameter) -gt 30) { Stop-With 'WRONG_PRINTER' "這份檔案是給平台直徑 $($Chk.bed) mm 的機型切的（$($Chk.printer)），這台大約是 $([Math]::Round($I.bedDiameter)) mm，不能用。請確認 IP 與機型。" }
  $w = @()
  if (-not $I.bedDiameter) { $w += '讀不到這台機台的平台大小，沒辦法核對機型，請再確認一次 IP 與機型。' }
  if ($Chk.nozzle -and $I.nozzleInConfig -and [Math]::Abs($Chk.nozzle - $I.nozzleInConfig) -gt 0.01) { $w += "檔案是給 $($Chk.nozzle) 噴嘴切的，機台設定檔寫 $($I.nozzleInConfig)，請看一下噴嘴上的刻字。" }
  , $w
}
function Send-File([string]$Path) {
  $name = Split-Path $Path -Leaf; $b = 'ping' + [guid]::NewGuid().ToString('N')
  # 檔名直接用 UTF-8 位元組送：curl 與 .NET 內建的做法遇到中文檔名會變成問號或空白
  $head = $utf8.GetBytes("--$b`r`nContent-Disposition: form-data; name=`"root`"`r`n`r`ngcodes`r`n--$b`r`nContent-Disposition: form-data; name=`"file`"; filename=`"$($name -replace '["\r\n]', '_')`"`r`nContent-Type: application/octet-stream`r`n`r`n")
  $tail = $utf8.GetBytes("`r`n--$b--`r`n"); $fs = [IO.File]::OpenRead($Path)
  try {
    $rq = [Net.HttpWebRequest]::Create((Get-Base) + '/server/files/upload'); $rq.Method = 'POST'; $rq.Timeout = 600000; $rq.ReadWriteTimeout = 600000
    $rq.ContentType = "multipart/form-data; boundary=$b"; $rq.ContentLength = $head.Length + $fs.Length + $tail.Length; $rq.AllowWriteStreamBuffering = $false
    if ($ApiKey) { $rq.Headers['X-Api-Key'] = $ApiKey }
    $s = $rq.GetRequestStream(); $s.Write($head, 0, $head.Length); $fs.CopyTo($s); $s.Write($tail, 0, $tail.Length); $s.Close()
    $rq.GetResponse().Close()
  } catch { Stop-With 'UPLOAD_FAILED' "檔案傳不上去：$($_.Exception.InnerException.Message)$(if (-not $_.Exception.InnerException) { $_.Exception.Message })" }
  finally { $fs.Close() }
  $list = @(Invoke-Machine '/server/files/list?root=gcodes'); $hit = $list | Where-Object { $_.path -eq $name }
  if (-not $hit -or [long]$hit.size -ne (Get-Item -LiteralPath $Path).Length) { Stop-With 'UPLOAD_FAILED' '傳完之後在機台上對不到同樣大小的檔案，請重傳。' }
  $name
}

# ---------- 主流程 ----------
$work = $null
$stamp = Get-Date -Format 'MMddHHmmss'   # 檔名每次不同：機台上不會有兩份同名的檔，校正片也不會蓋掉上一組
try {
  $base = @{ action = $Action; type = $Type; nozzle = $Nozzle; printer = $Printer; width = $Width; height = $Height; levels = $Levels
             whiteBackground = [bool]$WhiteBackground; backgroundTolerance = $BackgroundTolerance; today = (Get-Date -Format 'yyyy-MM-dd')
             a = @{ type = $Type; name = $MaterialA; color = $ColorA }; b = @{ type = $Type; name = $MaterialB; color = $ColorB } }
  if ($Action -in 'list', 'preview', 'make', 'calib-make', 'calib-read') {
    $lp = Get-LibraryPath; $base.library = if (Test-Path -LiteralPath $lp) { [IO.File]::ReadAllText($lp, $utf8) } else { '' }
    if ($Action -ne 'list') {
      $script:OutDir = if ($Out) { Full-Path $Out } else { Join-Path (Get-Location).ProviderPath ('照片磚_' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
      New-Item -ItemType Directory -Force $script:OutDir | Out-Null
    }
    $work = Join-Path ([IO.Path]::GetTempPath()) ('ppt' + [guid]::NewGuid().ToString('N').Substring(0, 8)); New-Item -ItemType Directory $work | Out-Null
  }
  if ($Type -ne 'PLA') { Stop-With 'TYPE' '照片磚目前只能用 PLA。' }
  if ($Action -in 'preview', 'make', 'calib-make' -and "$MaterialA".Trim() -and "$MaterialA".Trim() -eq "$MaterialB".Trim()) { Stop-With 'MATERIAL' '兩支料的名字一樣，請給不同的顏色名。' }
  if ($Action -in 'preview', 'make', 'calib-make' -and (-not "$MaterialA".Trim() -or -not "$MaterialB".Trim())) { Stop-With 'NEED_MATERIAL' '請說兩支料各是什麼顏色（-MaterialA、-MaterialB）。' }
  if ($Action -in 'preview', 'make', 'calib-read') {
    if (-not $Image -or -not (Test-Path -LiteralPath $Image)) { Stop-With 'NEED_IMAGE' "找不到圖片：$Image" }
    $Image = (Resolve-Path -LiteralPath $Image).ProviderPath
    $ext = [IO.Path]::GetExtension($Image).ToLower()
    $types = @{ '.png' = 'image/png'; '.jpg' = 'image/jpeg'; '.jpeg' = 'image/jpeg'; '.webp' = 'image/webp'; '.svg' = 'image/svg+xml'; '.bmp' = 'image/bmp' }
    if (-not $types[$ext]) { Stop-With 'BAD_IMAGE' "不支援 $ext，請換 PNG、JPG 或 SVG（iPhone 的 HEIC 要先轉成 JPG）。" }
    $base.mime = $types[$ext]
  }

  switch ($Action) {
    'list' {
      $r = Invoke-Page $base $null $work
      Write-Result ([ordered]@{ ok = $true; library = $lp; pairs = @($r.pairs) }) 0
    }
    { $_ -in 'preview', 'make' } {
      $m = Get-Machine; $base.bed = $m.bed
      if ($Action -eq 'make') { $null = Get-App }
      $r = Invoke-Page $base $Image $work
      $pv = Join-Path $script:OutDir '模擬圖.png'; Copy-Item -LiteralPath (Join-Path $work 'preview.png') $pv -Force
      $o = [ordered]@{ ok = $true; action = $Action; estimate = $r.estimate; reason = $r.reason; preview = $pv; printer = $m.model; nozzle = $Nozzle
                       size = $r.size; levels = $r.levels; maxLevels = $r.maxLevels; load = @($r.load); usage = @($r.usage); backgroundWhitenedPercent = $r.backgroundWhitenedPercent }
      if ($Action -eq 'make') {
        if ($r.estimate) { Stop-With 'NEED_CALIBRATION' '這兩支料還沒校正過，不能產生檔案。' }
        $fn = "照片磚_{0}_{1}x{2}_$stamp" -f (([IO.Path]::GetFileNameWithoutExtension($Image)) -replace '[\\/:*?"<>|%#&+]', '_'), $r.size.widthMm, $r.size.heightMm
        foreach ($kv in (Complete-File $work $m $fn).GetEnumerator()) { $o[$kv.Key] = $kv.Value }
      }
      Write-Result $o 0
    }
    'calib-make' {
      $m = Get-Machine; $r = Invoke-Page $base $null $work
      $d = Complete-File $work $m ("校正片_{0}_{1}_$stamp" -f (($r.load[0].name), ($r.load[1].name) | ForEach-Object { $_ -replace '[\\/:*?"<>|%#&+]', '_' }))
      $sp = [IO.Path]::ChangeExtension($d.gcode, '.json')
      [IO.File]::WriteAllText($sp, (@{ steps = @($r.steps); load = @($r.load); printer = $m.model; nozzle = $Nozzle; made = $base.today } | ConvertTo-Json -Depth 6), $utf8)
      Write-Result ([ordered]@{ ok = $true; action = $Action; strip = $sp; size = $r.size; steps = @($r.steps); load = @($r.load); gcode = $d.gcode; time = $d.time; grams = $d.grams }) 0
    }
    'calib-read' {
      if (-not $Strip -or -not (Test-Path -LiteralPath $Strip)) { Stop-With 'NEED_STRIP' '請給 calib-make 產生的「校正片.json」（-Strip）。' }
      $nums = @([regex]::Matches("$Corners", '-?\d+(\.\d+)?') | ForEach-Object { [double]$_.Value })
      if ($nums.Count -ne 8) { Stop-With 'CORNERS' '請給校正片在照片裡的四個外角，依左上、右上、右下、左下：-Corners "x,y x,y x,y x,y"。' }
      $base.corners = @(0..3 | ForEach-Object { , @($nums[2 * $_], $nums[2 * $_ + 1]) })
      $base.strip = Read-Json $Strip; $base.save = [bool]$Save
      if ($Save -and (Get-Process -Name 'ping-slicer' -ErrorAction SilentlyContinue)) { Stop-With 'APP_RUNNING' 'PING Slicer 正開著，存校正資料可能互相蓋掉。請先關掉 PING Slicer 再存。' }
      $r = Invoke-Page $base $Image $work
      $ck = Join-Path $script:OutDir '取樣位置.png'; Copy-Item -LiteralPath (Join-Path $work 'check.png') $ck -Force
      if ($r.saved) {
        $new = Join-Path $work 'material_library.json'; $dir = Split-Path $lp -Parent; New-Item -ItemType Directory -Force $dir | Out-Null
        $now = if (Test-Path -LiteralPath $lp) { [IO.File]::ReadAllText($lp, $utf8) } else { '' }
        if ($now -cne $base.library) { Stop-With 'LIBRARY_CHANGED' '材料庫在這段時間被別的程式改過，這次沒有存，請再執行一次。' }
        if (Get-Process -Name 'ping-slicer' -ErrorAction SilentlyContinue) { Stop-With 'APP_RUNNING' 'PING Slicer 剛被打開，這次沒有存。請關掉 PING Slicer 再執行一次。' }
        Copy-Item -LiteralPath $new "$lp.tmp" -Force
        if (Test-Path -LiteralPath $lp) { [IO.File]::Replace("$lp.tmp", $lp, "$lp.bak") } else { Move-Item -LiteralPath "$lp.tmp" $lp }
      }
      Write-Result ([ordered]@{ ok = $true; action = $Action; usable = $r.usable; why = $r.why; warnings = @($r.warnings); notes = @($r.notes); saved = $r.saved; replaced = [bool]$r.replaced; check = $ck
                                materials = @($r.materials); measured = @($r.measured); maxLevels = $r.maxLevels; unevenness = $r.unevenness; whiteBalance = $r.whiteBalance; library = $lp }) 0
    }
    'check-printer' {
      $i = Get-PrinterInfo; $warn = @()
      if (-not $i.mixing) { $warn += '這台機台沒有混色功能（找不到 M6051），不能印照片磚。' }
      if ($i.nozzleInConfig -and [Math]::Abs($i.nozzleInConfig - $Nozzle) -gt 0.01) { $warn += "機台設定檔寫的噴嘴是 $($i.nozzleInConfig)，跟你說的 $Nozzle 不一樣，請看一下噴嘴上的刻字。" }
      if ($i.bedDiameter) { $bd = (Get-Machine).bed.d; if ([Math]::Abs($bd - $i.bedDiameter) -gt 30) { $warn += "機台的平台直徑約 $($i.bedDiameter) mm，跟 $Printer（$bd mm）對不上，請確認機型。" } }
      Write-Result ([ordered]@{ ok = $true; ip = $Ip; canPrintTile = $i.mixing; idle = ($i.ready -and $i.state -notin 'printing', 'paused'); state = $i.state; nozzleInConfig = $i.nozzleInConfig; bedDiameter = $i.bedDiameter; warnings = $warn }) 0
    }
    'send' {
      if (-not $File -or -not (Test-Path -LiteralPath $File)) { Stop-With 'NEED_FILE' "找不到檔案：$File" }
      $f = (Resolve-Path -LiteralPath $File).ProviderPath; $chk = Test-Gcode $f
      $w = Assert-Fits $chk (Get-PrinterInfo)
      $n = Send-File $f
      Write-Result ([ordered]@{ ok = $true; ip = $Ip; file = $n; started = $false; warnings = $w; message = '已經傳到機台，還沒有開始印。' }) 0
    }
    'start' {
      if (-not $UserConfirmed) { Stop-With 'NEED_CONFIRM' '還沒有得到使用者確認，不會開始印。請先給他看模擬圖和時間，等他回覆：平台已清空、料已裝好、可以開始。' }
      if (-not $File -or -not (Test-Path -LiteralPath $File)) { Stop-With 'NEED_FILE' '請給剛才傳上去的那個檔在這台電腦上的完整路徑（-File），開始前要核對機台上是同一份。' }
      $f = (Resolve-Path -LiteralPath $File).ProviderPath; $n = Split-Path $f -Leaf; $chk = Test-Gcode $f
      $i = Get-PrinterInfo; $w = Assert-Fits $chk $i; Assert-Idle $i
      $hit = @(Invoke-Machine '/server/files/list?root=gcodes') | Where-Object { $_.path -eq $n }
      if (-not $hit) { Stop-With 'NEED_FILE' "機台上沒有「$n」，請先用 send 傳上去。" }
      if ([long]$hit.size -ne (Get-Item -LiteralPath $f).Length) { Stop-With 'FILE_DIFFERS' "機台上的「$n」跟這台電腦上的不是同一份，請重新用 send 傳一次。" }
      $null = Invoke-Machine ('/printer/print/start?filename=' + [Uri]::EscapeDataString($n)) 'POST'
      Write-Result ([ordered]@{ ok = $true; ip = $Ip; file = $n; started = $true; warnings = $w }) 0
    }
  }
} catch {
  $x = $_.Exception
  if ($x.Data.Contains('code')) {
    $o = [ordered]@{ ok = $false; code = $x.Data['code']; message = $x.Message }
    if ($x.Data['extra']) { foreach ($k in $x.Data['extra'].Keys) { $o[$k] = $x.Data['extra'][$k] } }
    Write-Result $o 2
  }
  Write-Result ([ordered]@{ ok = $false; code = 'INTERNAL'; message = "沒有預期到的錯誤：$($x.Message)"; at = $_.InvocationInfo.PositionMessage }) 1
} finally {
  if ($work -and (Test-Path -LiteralPath $work)) { foreach ($t in 1..20) { try { Remove-Item -LiteralPath $work -Recurse -Force; break } catch { Start-Sleep -Milliseconds 400 } } }
}
