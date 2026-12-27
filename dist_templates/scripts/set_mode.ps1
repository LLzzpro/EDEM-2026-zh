param([bool]$Zh = $true)
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$pkg = Split-Path -Parent $PSScriptRoot
$sp = Join-Path $pkg "settings.json"
$s = Get-Content -LiteralPath $sp -Raw -Encoding UTF8 | ConvertFrom-Json
$s.enabled = $Zh
$s | ConvertTo-Json | Set-Content -LiteralPath $sp -Encoding UTF8
Add-Type -AssemblyName System.Windows.Forms
$msg = if ($Zh) { "已开启中文模式。下次通过桌面中文快捷方式启动即为中文界面。" } else { "已切换为纯英文模式。下次启动即为英文原版（也可直接用原图标启动）。" }
[System.Windows.Forms.MessageBox]::Show($msg, "EDEM 汉化模式设置", "OK", "Information") | Out-Null