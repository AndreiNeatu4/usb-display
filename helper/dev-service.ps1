# Installs or removes the development helper service, which only pauses Windows' search for other Wi-Fi networks while the
# development version streams over this PC's hotspot. The installed USB Display and its own service are not touched.
# Run as administrator: dev-service.ps1 install | remove
param([ValidateSet('install','remove')][string]$action = 'install')
$ErrorActionPreference = 'Stop'; $name = 'USBDisplayHelperDev'; $dir = "$env:ProgramFiles\USB Display Dev"; $exe = "$dir\USBDisplayHelper-dev.exe"
if (Get-Service $name -EA 0) { Stop-Service $name -Force; sc.exe delete $name | Out-Null; Start-Sleep 1 } # Stopping turns the search back on.
if ($action -eq 'remove') { if (Test-Path $exe) { Remove-Item $exe }; "removed"; return }
# A folder that ordinary programs cannot write to, because the service runs with full rights.
New-Item -ItemType Directory -Force $dir | Out-Null; Copy-Item "$PSScriptRoot\out\USBDisplayHelper-dev.exe" $exe -Force
New-Service $name -BinaryPathName "`"$exe`"" -DisplayName 'USB Display Helper (development)' -StartupType Automatic | Out-Null
sc.exe sdset $name 'D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;LCRPLOCR;;;IU)' | Out-Null
if ($LASTEXITCODE) { throw "setting the service rights failed: $LASTEXITCODE" }
Start-Service $name; "installed: $((Get-Service $name).Status)"
