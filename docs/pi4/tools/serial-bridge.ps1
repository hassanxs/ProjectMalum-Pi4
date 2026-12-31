# Serial bridge for the Pi 4 (replaces PuTTY while it runs): shows everything the Pi sends in this window, appends it
# to putty-com3.log as PuTTY did, and sends what appears in to-pi.txt (one command per line), then deletes that file.
# Stop it with Ctrl+C, then PuTTY can have COM3 again.
param([string]$Port = "COM3", [int]$Baud = 115200)
$dir = Join-Path $env:USERPROFILE "serial"
$log = Join-Path $dir "putty-com3.log"
$inbox = Join-Path $dir "to-pi.txt"
$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, "None", 8, "One"
$sp.ReadTimeout = 50
$sp.Open()
Write-Host "Serial bridge on $Port at $Baud. Logging to $log. Ctrl+C to stop." -ForegroundColor Green
$fs = [System.IO.File]::Open($log, "Append", "Write", "ReadWrite")
$buf = New-Object byte[] 4096
try {
    while ($true) {
        $n = 0
        if ($sp.BytesToRead -gt 0) { $n = $sp.Read($buf, 0, [Math]::Min($buf.Length, $sp.BytesToRead)) }
        if ($n -gt 0) {
            $fs.Write($buf, 0, $n); $fs.Flush()
            [Console]::Write([System.Text.Encoding]::ASCII.GetString($buf, 0, $n))
        } else {
            Start-Sleep -Milliseconds 20
        }
        if (Test-Path $inbox) {
            Start-Sleep -Milliseconds 100
            $lines = Get-Content $inbox
            Remove-Item $inbox
            foreach ($l in $lines) {
                foreach ($ch in ($l + "`r").ToCharArray()) { $sp.Write([string]$ch); Start-Sleep -Milliseconds 2 }
                Start-Sleep -Milliseconds 300
            }
        }
    }
} finally { $fs.Close(); $sp.Close() }
