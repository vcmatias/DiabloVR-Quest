# Diablo VR for Meta Quest: installer for Windows. Run it through Instalar-DiabloVR.bat.
# Works on Windows PowerShell 5.1. Texts in Portuguese or English, after the Windows language.
#
#   -GameData <file>   DIABDAT.MPQ, or an .iso of the CD, to use without asking
#   -Shareware         use the free shareware data without asking
#   -Apk <file>        APK to install (default: the one next to this script, else the latest Release)
#   -Package <name>    package name (for test builds)
#   -Yes               no questions: takes the suggested answers and never uninstalls anything
#   -NoLaunch          do not open the game at the end
#   -Lang pt|en
param(
  [string]$GameData = '',
  [switch]$Shareware,
  [string]$Apk = '',
  [string]$Package = 'org.diasurgical.devilutionx.questvr',
  [switch]$Yes,
  [switch]$NoLaunch,
  [string]$Lang = ''
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue' # Invoke-WebRequest is very slow with the bar on
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

$Repo = 'vcmatias/DiabloVR-Quest'
$Activity = 'org.diasurgical.devilutionx.DevilutionXSDLActivity'
$SpawnUrl = 'https://github.com/diasurgical/devilutionx-assets/releases/download/v2/spawn.mpq'
$ToolsUrl = 'https://dl.google.com/android/repository/platform-tools-latest-windows.zip'
$Files = "/sdcard/Android/data/$Package/files"
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Lang) { $Lang = (Get-UICulture).TwoLetterISOLanguageName }
$script:Pt = $Lang -eq 'pt'

function T([string]$pt, [string]$en) { if ($script:Pt) { $pt } else { $en } }
function Say([string]$pt, [string]$en) { Write-Host (T $pt $en) }
function Step([string]$pt, [string]$en) { Write-Host ''; Write-Host (T $pt $en) -ForegroundColor Cyan }
function Stop-With([string]$pt, [string]$en) { throw (New-Object System.ApplicationException (T $pt $en)) }

# --- adb -------------------------------------------------------------------
$script:Adb = ''
$script:Serial = ''

function Find-Adb {
  $places = @(
    (Join-Path $Here 'platform-tools\adb.exe'),
    "$env:ProgramFiles\Meta VR Developer Hub\resources\bin\adb.exe",
    "$env:ProgramFiles\Meta Quest Developer Hub\resources\bin\adb.exe",
    "$env:LOCALAPPDATA\Programs\Meta Quest Developer Hub\resources\bin\adb.exe",
    "$env:APPDATA\SideQuest\platform-tools\adb.exe",
    "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe",
    "$env:LOCALAPPDATA\DiabloVR\platform-tools\adb.exe"
  )
  foreach ($p in $places) { if (Test-Path -LiteralPath $p) { return $p } }
  $c = Get-Command adb -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($c) { return $c.Source }
  Say 'O adb (ferramenta do Android que conversa com o Quest) falta neste PC. Baixando do Google...' `
      'adb (the Android tool that talks to the Quest) is missing on this PC. Downloading it from Google...'
  $dir = Join-Path $env:LOCALAPPDATA 'DiabloVR'
  New-Item -ItemType Directory -Force -Path $dir | Out-Null
  $zip = Join-Path $dir 'platform-tools.zip'
  Invoke-WebRequest -UseBasicParsing -Uri $ToolsUrl -OutFile $zip
  Expand-Archive -LiteralPath $zip -DestinationPath $dir -Force
  Remove-Item -LiteralPath $zip
  return (Join-Path $dir 'platform-tools\adb.exe')
}

# Runs adb and returns its exit code and everything it wrote.
function Invoke-Adb([string]$arguments, [int]$seconds = 120) {
  $i = New-Object System.Diagnostics.ProcessStartInfo
  $i.FileName = $script:Adb
  $i.Arguments = $(if ($script:Serial) { "-s $($script:Serial) $arguments" } else { $arguments })
  $i.UseShellExecute = $false
  $i.CreateNoWindow = $true
  $i.RedirectStandardOutput = $true
  $i.RedirectStandardError = $true
  $p = [System.Diagnostics.Process]::Start($i)
  $o = $p.StandardOutput.ReadToEndAsync()
  $e = $p.StandardError.ReadToEndAsync()
  if (-not $p.WaitForExit($seconds * 1000)) {
    try { $p.Kill() } catch {}
    return [pscustomobject]@{ Code = -1; Text = 'timeout' }
  }
  # "start-server" leaves a child holding the pipes: do not wait for them for ever.
  [void]$o.Wait(3000); [void]$e.Wait(3000)
  $t = ''
  if ($o.IsCompleted) { $t += $o.Result }
  if ($e.IsCompleted) { $t += $e.Result }
  return [pscustomobject]@{ Code = $p.ExitCode; Text = $t.Trim() }
}

# Copies with adb's own progress line on the screen.
function Send-File([string]$from, [string]$to) {
  $a = @(); if ($script:Serial) { $a += @('-s', $script:Serial) }
  $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
  & $script:Adb @a push $from $to | Out-Host
  $ErrorActionPreference = $old
  return ($LASTEXITCODE -eq 0)
}

function Get-RemoteSize([string]$path) {
  $r = Invoke-Adb "shell stat -c %s $path"
  $n = [long]0
  if ($r.Code -eq 0 -and [long]::TryParse($r.Text.Trim(), [ref]$n)) { return $n }
  return [long]-1
}

function Test-GameFolder { return ((Invoke-Adb "shell ls -d $Files").Code -eq 0) }

function Get-RemoteList {
  $r = Invoke-Adb "shell ls $Files"
  if ($r.Code -ne 0) { return @() }
  return @($r.Text -split "\r?\n" | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}

function Connect-Quest {
  [void](Invoke-Adb 'start-server' 30)
  $told = ''
  $until = (Get-Date).AddMinutes($(if ($Yes) { 1 } else { 10 }))
  while ((Get-Date) -lt $until) {
    $lines = @((Invoke-Adb 'devices -l' 30).Text -split "\r?\n" | Where-Object { $_ -match '^\S+\s+(device|unauthorized|offline)\b' })
    $ready = @($lines | Where-Object { $_ -match '^\S+\s+device\b' -and $_ -match 'Quest' })
    if ($ready.Count) {
      # by cable first: a Wi-Fi address has a colon
      $pick = @($ready | Sort-Object { $(if (($_ -split '\s+')[0] -match ':') { 1 } else { 0 }) })[0]
      return ($pick -split '\s+')[0]
    }
    $now = $(if (@($lines | Where-Object { $_ -match 'unauthorized' }).Count) { 'auth' } else { 'none' })
    if ($now -ne $told) {
      $told = $now
      if ($now -eq 'auth') {
        Say 'Coloque o headset e aceite "Permitir depuração USB".' 'Put the headset on and accept "Allow USB debugging".'
      } else {
        Say 'Ligue o Quest ao PC com o cabo USB (com o modo desenvolvedor ativo). Esperando...' `
            'Connect the Quest to the PC with the USB cable (developer mode on). Waiting...'
      }
    }
    Start-Sleep -Seconds 2
  }
  Stop-With 'O Quest não apareceu. Confira o cabo e o modo desenvolvedor, no app Meta Horizon do celular.' `
            'The Quest did not show up. Check the cable, and developer mode in the Meta Horizon phone app.'
}

# --- APK -------------------------------------------------------------------
function Get-Apk {
  if ($Apk) {
    if (-not (Test-Path -LiteralPath $Apk)) { Stop-With "APK não encontrado: $Apk" "APK not found: $Apk" }
    return (Resolve-Path -LiteralPath $Apk).ProviderPath
  }
  $near = @(Get-ChildItem -LiteralPath $Here -Filter 'DiabloVR-Quest-v*.apk' -ErrorAction SilentlyContinue |
    Sort-Object { $(if ($_.BaseName -match '-v(\d+)') { [int]$Matches[1] } else { 0 }) } -Descending)
  if ($near.Count) { return $near[0].FullName }
  Say 'Baixando a versão mais recente do GitHub...' 'Downloading the latest version from GitHub...'
  $rel = Invoke-RestMethod -UseBasicParsing -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers @{ 'User-Agent' = 'DiabloVR-installer' }
  $asset = @($rel.assets | Where-Object { $_.name -like '*.apk' })[0]
  if (-not $asset) { Stop-With 'A versão publicada está sem APK.' 'The published version has no APK.' }
  $to = Join-Path ([IO.Path]::GetTempPath()) $asset.name
  Invoke-WebRequest -UseBasicParsing -Uri $asset.browser_download_url -OutFile $to
  if ((Get-Item -LiteralPath $to).Length -ne $asset.size) { Stop-With 'O download do APK veio incompleto. Tente de novo.' 'The APK download is incomplete. Try again.' }
  return $to
}

# Copies saves and settings to the PC. Returns the folder, or '' when there is nothing to keep.
function Backup-Saves {
  $keep = @(Get-RemoteList | Where-Object { $_ -match '\.(sv|hsv|ini|cfg)$' })
  if (-not @($keep | Where-Object { $_ -match '\.(sv|hsv)$' }).Count) { return '' }
  $docs = [Environment]::GetFolderPath('MyDocuments')
  if (-not $docs) { $docs = $env:LOCALAPPDATA }
  $dir = Join-Path $docs ("DiabloVR-saves\" + (Get-Date -Format 'yyyy-MM-dd_HH-mm-ss'))
  New-Item -ItemType Directory -Force -Path $dir | Out-Null
  foreach ($f in $keep) {
    $r = Invoke-Adb "pull `"$Files/$f`" `"$(Join-Path $dir $f)`""
    if ($r.Code -ne 0 -or (Get-Item -LiteralPath (Join-Path $dir $f)).Length -ne (Get-RemoteSize "$Files/$f")) {
      Stop-With "A cópia de segurança do save falhou ($f). Nada foi mudado no Quest." "Backing up the saved games failed ($f). Nothing was changed on the Quest."
    }
  }
  return $dir
}

# The game itself must create its folder, or Android will not let it write there.
function New-GameFolder {
  if (Test-GameFolder) { return }
  Say 'Abrindo o jogo por alguns segundos para criar a pasta dele...' 'Opening the game for a few seconds so it creates its folder...'
  [void](Invoke-Adb "shell am start -n $Package/$Activity")
  for ($i = 0; $i -lt 20; $i++) {
    Start-Sleep -Seconds 1
    if (Test-GameFolder) { break }
  }
  Start-Sleep -Seconds 2
  [void](Invoke-Adb "shell am force-stop $Package")
  if (-not (Test-GameFolder)) {
    Stop-With 'O jogo não criou a pasta dele. Coloque o headset, abra o Diablo VR uma vez (Fontes desconhecidas) e rode o instalador de novo.' `
              'The game did not create its folder. Put the headset on, open Diablo VR once (Unknown Sources) and run the installer again.'
  }
}

function Install-Game([string]$file) {
  [void](Invoke-Adb "shell am force-stop $Package")
  $r = Invoke-Adb "install -r -g `"$file`"" 600
  if ($r.Code -eq 0 -and $r.Text -match 'Success') { return }
  if ($r.Text -match 'VERSION_DOWNGRADE') {
    Stop-With 'O Quest já tem uma versão mais nova do Diablo VR.' 'The Quest already has a newer version of Diablo VR.'
  }
  if ($r.Text -match 'INSUFFICIENT_STORAGE') {
    Stop-With 'O Quest está sem espaço livre.' 'The Quest is out of free space.'
  }
  if ($r.Text -notmatch 'UPDATE_INCOMPATIBLE|signatures do not match') {
    Stop-With "A instalação falhou: $($r.Text)" "The installation failed: $($r.Text)"
  }
  Say 'O Diablo VR instalado tem outra assinatura (foi compilado por outra pessoa). Para trocar, é preciso desinstalar o atual.' `
      'The installed Diablo VR has another signature (somebody else built it). To replace it, the current one must be uninstalled.'
  if ($script:Backup) { Say "Seus saves estão guardados em $($script:Backup) e voltam para o Quest depois." "Your saved games are in $($script:Backup) and go back to the Quest afterwards." }
  $answer = $(if ($Yes) { 'n' } else { Read-Host (T 'Desinstalar e continuar? (s/n)' 'Uninstall it and go on? (y/n)') })
  if ($answer -notmatch '^[sSyY]') { Stop-With 'Instalação cancelada. Nada foi mudado.' 'Installation cancelled. Nothing was changed.' }
  $u = Invoke-Adb "uninstall $Package"
  if ($u.Code -ne 0) { Stop-With "A desinstalação falhou: $($u.Text)" "Uninstalling failed: $($u.Text)" }
  $r = Invoke-Adb "install -g `"$file`"" 600
  if ($r.Code -ne 0) { Stop-With "A instalação falhou: $($r.Text)" "The installation failed: $($r.Text)" }
  if ($script:Backup) {
    New-GameFolder
    foreach ($f in Get-ChildItem -LiteralPath $script:Backup -File) {
      $r = Invoke-Adb "push `"$($f.FullName)`" $Files/$($f.Name)"
      if ($r.Code -ne 0 -or (Get-RemoteSize "$Files/$($f.Name)") -ne $f.Length) {
        Stop-With "Um save não voltou para o Quest ($($f.Name)). Ele está em $($script:Backup)." "A saved game did not go back to the Quest ($($f.Name)). It is in $($script:Backup)."
      }
    }
  }
}

# --- game data -------------------------------------------------------------
function Test-Mpq([string]$file) {
  try {
    $s = [IO.File]::Open($file, 'Open', 'Read', 'ReadWrite')
    try { $b = New-Object byte[] 4; [void]$s.Read($b, 0, 4) } finally { $s.Close() }
    return ($b[0] -eq 0x4D -and $b[1] -eq 0x50 -and $b[2] -eq 0x51 -and $b[3] -eq 0x1A)
  } catch { return $false }
}

# The full game is about 500 MB; the shareware file, 25 MB.
function Test-FullGame([string]$file) {
  return ((Test-Path -LiteralPath $file -PathType Leaf) -and (Get-Item -LiteralPath $file).Length -gt 400MB -and (Test-Mpq $file))
}

function Find-GameData {
  $dirs = New-Object System.Collections.ArrayList
  $profileDir = [Environment]::GetFolderPath('UserProfile')
  foreach ($d in @($Here, (Split-Path -Parent $Here), (Join-Path $profileDir 'Downloads'), [Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('MyDocuments'),
      "$env:APPDATA\diasurgical\devilution", "${env:ProgramFiles(x86)}\Diablo", "$env:ProgramFiles\Diablo", "${env:ProgramFiles(x86)}\GOG Galaxy\Games\Diablo")) {
    if ($d) { [void]$dirs.Add($d) }
  }
  foreach ($k in 'HKLM:\SOFTWARE\WOW6432Node\GOG.com\Games', 'HKLM:\SOFTWARE\GOG.com\Games') {
    foreach ($g in @(Get-ChildItem $k -ErrorAction SilentlyContinue)) {
      $v = Get-ItemProperty $g.PSPath -ErrorAction SilentlyContinue
      if ("$($v.gameName)" -like 'Diablo*' -and $v.path) { [void]$dirs.Add("$($v.path)") }
    }
  }
  foreach ($d in [IO.DriveInfo]::GetDrives()) {
    if (-not $d.IsReady) { continue }
    [void]$dirs.Add($d.RootDirectory.FullName)
    if ($d.DriveType -eq 'Fixed') { foreach ($n in 'Diablo', 'GOG Games\Diablo', 'Games\Diablo') { [void]$dirs.Add((Join-Path $d.RootDirectory.FullName $n)) } }
  }
  foreach ($d in $dirs) {
    foreach ($n in 'DIABDAT.MPQ', 'dx\DIABDAT.MPQ', 'hellfire\DIABDAT.MPQ') {
      $f = Join-Path $d $n
      if (Test-FullGame $f) { return $f }
    }
  }
  foreach ($d in (Join-Path $profileDir 'Downloads'), $Here) {
    $iso = Get-ChildItem -LiteralPath $d -Filter '*diablo*.iso' -ErrorAction SilentlyContinue | Where-Object { $_.Name -notmatch 'diablo\W*(ii|iii|iv|2|3|4)\b' } | Select-Object -First 1
    if ($iso) { return $iso.FullName }
  }
  return ''
}

function Select-GameFile {
  Add-Type -AssemblyName System.Windows.Forms
  $d = New-Object System.Windows.Forms.OpenFileDialog
  $d.Title = T 'Escolha o DIABDAT.MPQ (ou a imagem .iso do CD do Diablo)' 'Choose DIABDAT.MPQ (or the .iso image of the Diablo CD)'
  $d.Filter = 'Diablo (*.mpq;*.iso)|*.mpq;*.iso'
  if ($d.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) { return $d.FileName }
  return ''
}

# Copies under another name, checks the size, and only then puts it in place.
function Send-GameFile([string]$from, [string]$name) {
  $size = (Get-Item -LiteralPath $from).Length
  Say ("Copiando {0} para o Quest ({1:N0} MB)..." -f $name, ($size / 1MB)) ("Copying {0} to the Quest ({1:N0} MB)..." -f $name, ($size / 1MB))
  $ok = Send-File $from "$Files/$name.part"
  if (-not $ok -or (Get-RemoteSize "$Files/$name.part") -ne $size) {
    [void](Invoke-Adb "shell rm -f $Files/$name.part")
    Stop-With 'A cópia para o Quest falhou. Confira o cabo e o espaço livre, e rode de novo.' 'Copying to the Quest failed. Check the cable and the free space, and run it again.'
  }
  $m = Invoke-Adb "shell mv -f $Files/$name.part $Files/$name"
  if ($m.Code -ne 0) { Stop-With "Falha ao gravar o arquivo no Quest: $($m.Text)" "Could not store the file on the Quest: $($m.Text)" }
}

function Install-Shareware {
  $f = Join-Path $Here 'spawn.mpq'
  if (-not (Test-Path -LiteralPath $f)) {
    $f = Join-Path ([IO.Path]::GetTempPath()) 'diablovr-spawn.mpq'
    Say 'Baixando a demonstração gratuita (25 MB)...' 'Downloading the free demo (25 MB)...'
    Invoke-WebRequest -UseBasicParsing -Uri $SpawnUrl -OutFile $f
  }
  if (-not (Test-Mpq $f)) { Stop-With 'O arquivo da demonstração veio com defeito. Tente de novo.' 'The demo file is damaged. Try again.' }
  Send-GameFile $f 'spawn.mpq'
}

function Install-FullGame([string]$file) {
  $mounted = $null
  try {
    if ($file -match '\.iso$') {
      Say "Abrindo $file ..." "Opening $file ..."
      $mounted = Mount-DiskImage -ImagePath $file -Access ReadOnly -PassThru
      $letter = ''
      for ($i = 0; $i -lt 10 -and -not $letter; $i++) { $letter = "$(($mounted | Get-Volume).DriveLetter)".Trim([char]0, ' '); if (-not $letter) { Start-Sleep -Seconds 1 } }
      if (-not $letter) { Stop-With 'O Windows não abriu a imagem do CD.' 'Windows could not open the CD image.' }
      $isoFile = $file
      $file = "${letter}:\DIABDAT.MPQ"
      if (-not (Test-FullGame $file)) { Stop-With "$isoFile não tem o DIABDAT.MPQ do jogo completo." "$isoFile does not have the DIABDAT.MPQ of the full game." }
    }
    if (-not (Test-FullGame $file)) { Stop-With "$file não é o DIABDAT.MPQ do jogo completo." "$file is not the DIABDAT.MPQ of the full game." }
    Send-GameFile $file 'DIABDAT.MPQ'
  } finally {
    if ($mounted) { [void](Dismount-DiskImage -ImagePath $mounted.ImagePath) }
  }
}

function Install-GameData {
  $list = @(Get-RemoteList)
  $full = @($list | Where-Object { $_ -ieq 'DIABDAT.MPQ' })
  if (-not $GameData -and $full.Count -and (Get-RemoteSize "$Files/$($full[0])") -gt 400MB) {
    Say 'O jogo completo já está no Quest.' 'The full game is already on the Quest.'
    return
  }
  if ($GameData) { Install-FullGame ((Resolve-Path -LiteralPath $GameData).ProviderPath); return }
  $demo = @($list | Where-Object { $_ -ieq 'spawn.mpq' }).Count -gt 0
  if ($Shareware) { if (-not $demo) { Install-Shareware }; return }

  $found = Find-GameData
  if ($Yes) {
    if ($found) { Install-FullGame $found } elseif (-not $demo) { Install-Shareware }
    return
  }
  Write-Host ''
  Say 'O Diablo VR usa os arquivos do Diablo original (DIABDAT.MPQ, do CD ou do GOG).' 'Diablo VR uses the files of the original Diablo (DIABDAT.MPQ, from the CD or GOG).'
  if ($found) { Write-Host ('  1. ' + (T "Usar $found" "Use $found")) }
  Write-Host ('  2. ' + (T 'Escolher o DIABDAT.MPQ ou um .iso do CD' 'Choose DIABDAT.MPQ or an .iso of the CD'))
  Write-Host ('  3. ' + (T 'Usar a demonstração gratuita (só o começo do jogo)' 'Use the free demo (only the start of the game)'))
  Write-Host ('  4. ' + (T 'Deixar para depois' 'Leave it for later'))
  while ($true) {
    $a = Read-Host (T 'Opção' 'Option')
    if ($a -eq '1' -and $found) { Install-FullGame $found; return }
    if ($a -eq '2') { $f = Select-GameFile; if ($f) { Install-FullGame $f; return } }
    if ($a -eq '3') { if (-not $demo) { Install-Shareware }; return }
    if ($a -eq '4') { return }
  }
}

# --- main ------------------------------------------------------------------
$exit = 0
try {
  Write-Host ''
  Write-Host 'Diablo VR - Meta Quest' -ForegroundColor Yellow
  Step '1/4  Procurando o Quest' '1/4  Looking for the Quest'
  $script:Adb = Find-Adb
  $script:Serial = Connect-Quest
  Say 'Quest encontrado.' 'Quest found.'

  Step '2/4  Instalando o Diablo VR' '2/4  Installing Diablo VR'
  $file = Get-Apk
  $script:Backup = Backup-Saves
  if ($script:Backup) { Say "Cópia dos seus saves: $($script:Backup)" "Copy of your saved games: $($script:Backup)" }
  Install-Game $file
  Say "Instalado: $(Split-Path -Leaf $file)" "Installed: $(Split-Path -Leaf $file)"

  Step '3/4  Arquivos do jogo' '3/4  Game files'
  New-GameFolder
  Install-GameData

  Step '4/4  Pronto' '4/4  Done'
  $have = @(Get-RemoteList | Where-Object { $_ -match '^(diabdat|spawn)\.mpq$' }).Count -gt 0
  if (-not $have) {
    Say 'Falta o DIABDAT.MPQ. Rode este instalador de novo quando tiver o arquivo.' 'DIABDAT.MPQ is still missing. Run this installer again when you have it.'
  } elseif (-not $NoLaunch) {
    [void](Invoke-Adb "shell am start -n $Package/$Activity")
    Say 'O Diablo VR está abrindo no Quest. Depois, ele fica em Biblioteca > Fontes desconhecidas.' 'Diablo VR is opening on the Quest. Later you find it in Library > Unknown Sources.'
  } else {
    Say 'O Diablo VR fica em Biblioteca > Fontes desconhecidas.' 'You find Diablo VR in Library > Unknown Sources.'
  }
} catch {
  $exit = 1
  Write-Host ''
  Write-Host $_.Exception.Message -ForegroundColor Red
  if ($_.Exception -isnot [System.ApplicationException]) { Write-Host $_.ScriptStackTrace -ForegroundColor DarkGray }
}
Write-Host ''
if (-not $Yes) { [void](Read-Host (T 'Enter para fechar' 'Press Enter to close')) }
exit $exit
