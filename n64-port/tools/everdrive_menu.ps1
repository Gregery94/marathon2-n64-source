# Puts the N64 at the EverDrive X7's menu, so a ROM can be sent (send.bat calls this).
# Asks the menu whether it's there; if it isn't, asks the running game to go back
# to it (everdrive_menu, sdl_n64.c) and waits. Exit code 0: the menu is up.
$ports = @(Get-CimInstance Win32_PnPEntity -Filter "PNPClass='Ports'" | Where-Object { $_.DeviceID -like 'FTDIBUS\VID_0403+PID_6001*' -and $_.Name -match '\((COM\d+)\)' } | ForEach-Object { [regex]::Match($_.Name, '\((COM\d+)\)').Groups[1].Value })
if (-not $ports) { Write-Host 'No EverDrive on the USB: is the cable in, and the N64 on?'; exit 2 }
$port = New-Object System.IO.Ports.SerialPort $ports[0], 9600
$port.ReadTimeout = 300; $port.WriteTimeout = 1000
function Test-Menu {
    # the menu answers 'cmdt' with 'cmdr'; a game doesn't
    $b = New-Object byte[] 16; [Text.Encoding]::ASCII.GetBytes('cmdt').CopyTo($b, 0)
    try {
        $port.DiscardInBuffer(); $port.Write($b, 0, 16); Start-Sleep -Milliseconds 150
        $n = $port.BytesToRead; if ($n -lt 4) { return $false }
        $a = New-Object byte[] $n; $n = $port.Read($a, 0, $n)
        return [Text.Encoding]::ASCII.GetString($a, 0, $n).Contains('cmdr')
    } catch { return $false }
}
try { $port.Open() } catch { Write-Host "Can't open $($ports[0]): another program is using the EverDrive's USB."; exit 2 }
try {
    if (Test-Menu) { Write-Host 'The EverDrive menu is up.'; exit 0 }
    Write-Host 'Asking the game to go back to the EverDrive menu.'
    $w = [Text.Encoding]::ASCII.GetBytes('M2N64 GOTO MENU!' * 4)
    $until = (Get-Date).AddSeconds(20); $asked = 0
    while ((Get-Date) -lt $until) {
        if ($asked -lt 2) { try { $port.Write($w, 0, $w.Length); $asked++ } catch {} }
        Start-Sleep -Milliseconds 1500
        if (Test-Menu) { Write-Host 'The EverDrive menu is up.'; exit 0 }
    }
    Write-Host 'No answer. Turn the N64 off and on so the EverDrive menu shows (a crashed game, or an older build, cannot go back by itself).'
    exit 1
} finally { try { $port.DiscardOutBuffer() } catch {}; $port.Close() }	# (closing waits for what the N64 has not read: for ever)