param([string]$Action = "create")
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
Add-Type -AssemblyName System.Windows.Forms
$pkg = Split-Path -Parent $PSScriptRoot
$launcher = Join-Path $pkg "EDEM-ZH-Launcher.exe"
$desk = [Environment]::GetFolderPath("Desktop")
$lnkPath = Join-Path $desk "EDEM 2026 中文版.lnk"
$ws = New-Object -ComObject WScript.Shell
if ($Action -eq "create") {
    $s = $ws.CreateShortcut($lnkPath)
    $s.TargetPath = $launcher
    $s.WorkingDirectory = $pkg
    if (Test-Path (Join-Path $pkg "edem_zh.ico")) { $s.IconLocation = (Join-Path $pkg "edem_zh.ico") + ",0" }
    $s.Description = "EDEM 2026 中文界面（外挂翻译，不修改原程序）"
    $s.Save()
    [System.Windows.Forms.MessageBox]::Show("已创建或更新桌面快捷方式（原英文图标保持不变）。", "EDEM 汉化快捷方式", "OK", "Information") | Out-Null
} elseif ($Action -eq "remove") {
    if (Test-Path -LiteralPath $lnkPath) {
        $s = $ws.CreateShortcut($lnkPath)
        if ($s.TargetPath -ieq $launcher) {
            Remove-Item -LiteralPath $lnkPath -Force
            [System.Windows.Forms.MessageBox]::Show("已移除本汉化包的桌面中文快捷方式（未触碰原快捷方式）。", "EDEM 汉化快捷方式", "OK", "Information") | Out-Null
        } else {
            [System.Windows.Forms.MessageBox]::Show("同名快捷方式并非指向本启动器，为安全起见未删除。", "EDEM 汉化快捷方式", "OK", "Warning") | Out-Null
        }
    } else {
        [System.Windows.Forms.MessageBox]::Show("桌面上没有找到中文快捷方式。", "EDEM 汉化快捷方式", "OK", "Information") | Out-Null
    }
}