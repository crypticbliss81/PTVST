# firmware_test.ps1 - tests the VST mode of the self-built firmware in the PT Emulator (headless)
#
#   powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\tests\firmware_test.ps1
#
# Needs: sources\build\firmware\PolyendTracker_VST_*.ptf (build_firmware.ps1), the PT Emulator's
# ptemu-headless.exe and its reference card (sources\build\reference\card.vhd there). Every case
# runs on its own copy of that card in sources\build\firmware_test; the original stays untouched.
# Never a real Tracker: this only runs the firmware in the emulator.
param(
    [string]$Emulator = 'C:\PT-Emulator\ptemu-headless.exe',
    [string]$Card = 'C:\PT-Emulator\sources\build\reference\card.vhd'
)
$ErrorActionPreference = 'Stop'
$sources = Split-Path -Parent $PSScriptRoot
$fw = Get-ChildItem "$sources\build\firmware\PolyendTracker_VST_*.ptf" | Sort-Object LastWriteTime | Select-Object -Last 1
foreach ($need in $Emulator, $Card) { if (-not (Test-Path $need)) { throw "missing: $need" } }
if (-not $fw) { throw 'missing: sources\build\firmware\PolyendTracker_VST_*.ptf (run build_firmware.ps1)' }
$work = "$sources\build\firmware_test"
New-Item -ItemType Directory -Force $work | Out-Null

# Runs the emulator; returns the USB MIDI out (one message a line), the USB configurations,
# the pad lights and the faults.
function Invoke-Case($name, $ms, $steps) {
    $dir = "$work\$name"
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    New-Item -ItemType Directory $dir | Out-Null
    Copy-Item $Card "$dir\card.vhd"
    Start-Process $Emulator -ArgumentList "`"$($fw.FullName)`" --ms $ms --usb --card card.vhd $steps --screenshot screen.bmp" `
        -WorkingDirectory $dir -NoNewWindow -Wait -RedirectStandardOutput "$dir\report.txt" -RedirectStandardError "$dir\log.txt"
    $report = Get-Content "$dir\report.txt"
    $at = ($report | Select-String 'USB MIDI out').LineNumber
    $sent = @()
    foreach ($line in ($report | Select-Object -Skip $at)) { if ($line -notmatch '^  [0-9A-F]{2}( [0-9A-F]{2})*$') { break }; $sent += $line.Trim() }
    $configs = @(Get-Content "$dir\log.txt" | Select-String 'configured ([0-9A-F]{4}:[0-9A-F]{4})' | ForEach-Object { $_.Matches[0].Groups[1].Value })
    $lights = (($report | Select-String '^pad lights:(.*)').Matches[0].Groups[1].Value).Trim()
    $faults = ($report[0] -replace '.*, (\d+) faults.*', '$1')
    [pscustomobject]@{ dir = $dir; sent = $sent; configs = $configs; lights = $lights; faults = $faults }
}

# True when all of $want appear in $have in this order (answers sent right before the Tracker
# signs on anew may get lost, so the others may sit in between).
function Test-InOrder($have, $want) {
    $i = 0
    foreach ($h in $have) { if ($i -lt $want.Count -and $h -eq $want[$i]) { $i++ } }
    return $i -eq $want.Count
}

$results = @()
$failed = 0
function Add-Result($name, $ok, $detail) {
    $script:results += "$name $(if ($ok) { 'ok' } else { "FAILED: $detail" })"
    if (-not $ok) { $script:failed++ }
}

# 1. Config > USB > VST mode on the Tracker itself, then a button, a pad and the encoder; Power
#    leaves, the button after it acts on the Tracker again (no MIDI).
$r = Invoke-Case 'menu' 22000 ('--press 12000:b11 --press 12600:b31 --press 13000:b31 --press 13400:b31 --press 14000:b7 ' +
    '--press 14600:b31 --press 15200:b7 --press 17000:b0 --press 17400:p5 --turn 17800:3 --turn 18200:-2 --press 19000:w --press 21000:b13')
$expected = '90 00 7F, 80 00 40, 91 05 7F, 81 05 40, B2 01 4C, B2 01 38'
Add-Result 'menu' ($r.faults -eq '0' -and ($r.sent -join ', ') -eq $expected -and ($r.configs -join ' ') -match '1209:0008 16D0:0E9F$') `
    "sent [$($r.sent -join ', ')], USB [$($r.configs -join ' ')], faults $($r.faults) (see $($r.dir))"

# 2. The plugin's commands: VST mode on, state, pad lights, storage open, state, storage close,
#    state, a button. The emulator reports the pad lights as the PWM value of the LED driver
#    (brightness 31 is 255, 10 is 33; pad 6 was switched off again).
$r = Invoke-Case 'commands' 26000 ('--usb-midi 12000:F07D505601F7 --usb-midi 15500:F07D505605F7 ' +
    '--usb-midi 16000:91051F --usb-midi 16100:912F0A --usb-midi 16200:910610 --usb-midi 16300:810600 ' +
    '--usb-midi 16500:F07D505603F7 --usb-midi 20000:F07D505605F7 --usb-midi 20500:F07D505604F7 ' +
    '--usb-midi 24000:F07D505605F7 --press 24500:b0')
$want = @('BF 65 05', 'BF 6F 01', 'BF 65 07', 'BF 6F 01', 'BF 65 05', 'BF 6F 01', '90 00 7F', '80 00 40')
Add-Result 'commands' ($r.faults -eq '0' -and (Test-InOrder $r.sent $want) -and ($r.configs -join ' ') -match '16D0:0E9F 1209:0008 1209:0008 1209:0008$' -and $r.lights -eq '5:255 47:33') `
    "sent [$($r.sent -join ', ')], USB [$($r.configs -join ' ')], lights [$($r.lights)], faults $($r.faults) (see $($r.dir))"

# 3. VST mode off by command: the normal Tracker comes back, the state says so.
$r = Invoke-Case 'off' 21000 '--usb-midi 12000:F07D505601F7 --usb-midi 15500:F07D505602F7 --usb-midi 19500:F07D505605F7'
Add-Result 'off' ($r.faults -eq '0' -and (Test-InOrder $r.sent @('BF 65 04', 'BF 6F 01')) -and ($r.configs -join ' ') -match '1209:0008 16D0:0E9F$') `
    "sent [$($r.sent -join ', ')], USB [$($r.configs -join ' ')], faults $($r.faults) (see $($r.dir))"

# 4. Storage open outside VST mode is refused (status 5) and changes nothing on USB.
$r = Invoke-Case 'refused' 14000 '--usb-midi 12000:F07D505603F7'
Add-Result 'refused' ($r.faults -eq '0' -and ($r.sent -join ', ') -eq 'BF 63 2C' -and $r.configs.Count -eq 2) `
    "sent [$($r.sent -join ', ')], USB [$($r.configs -join ' ')], faults $($r.faults) (see $($r.dir))"

$summary = "VST firmware $($fw.Name): $($results -join ', ')"
$summary | Out-File "$work\result.txt" -Encoding utf8
Write-Output $summary
exit $failed
