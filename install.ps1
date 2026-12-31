# Installs Trialito next to Dualito. Run as administrator. Close the DAW first.
$ErrorActionPreference = 'Stop'
$to = "$env:ProgramFiles\Trialito"
New-Item -ItemType Directory -Force $to | Out-Null
Copy-Item "$PSScriptRoot\build\TrialitoDriver.dll","$PSScriptRoot\build\Trialito.exe","$PSScriptRoot\LICENSE","$PSScriptRoot\README.md","$PSScriptRoot\uninstall.ps1" $to -Force
$p = Start-Process regsvr32.exe -ArgumentList '/s',"`"$to\TrialitoDriver.dll`"" -Wait -PassThru
if ($p.ExitCode -ne 0) { throw "regsvr32 failed: $($p.ExitCode)" }
$l = (New-Object -ComObject WScript.Shell).CreateShortcut("$env:ProgramData\Microsoft\Windows\Start Menu\Programs\Trialito.lnk")
$l.TargetPath = "$to\Trialito.exe"; $l.Save()
