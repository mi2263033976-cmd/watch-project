param(
    [int]$Seconds = 180,
    [string]$Port = 'COM25',
    [string]$Out = 'D:\32_watch_project\logs\uart.log'
)

$dir = Split-Path $Out -Parent
if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force $dir | Out-Null }

$sp = New-Object System.IO.Ports.SerialPort($Port, 115200, 'None', 8, 'One')
$sp.ReadTimeout = 500
try { $sp.Open() } catch {
    "open failed: " + $_.Exception.Message | Set-Content "$Out.err"
    exit 1
}

$fs = [System.IO.File]::Create($Out)
$w = New-Object System.IO.StreamWriter($fs)
$sw = [Diagnostics.Stopwatch]::StartNew()
while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    try {
        $s = $sp.ReadExisting()
        if ($s) { $w.Write($s); $w.Flush() }
    } catch { }
    Start-Sleep -Milliseconds 50
}
$w.Close()
$sp.Close()
