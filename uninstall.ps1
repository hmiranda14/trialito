# Removes Trialito. Run as administrator. Close the DAW and Trialito first. Dualito is not touched.
$to = "$env:ProgramFiles\Trialito"
Start-Process regsvr32.exe -ArgumentList '/s','/u',"`"$to\TrialitoDriver.dll`"" -Wait
Remove-Item "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\Trialito.lnk" -ErrorAction SilentlyContinue
Remove-Item $to -Recurse -Force
