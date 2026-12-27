================================================================
  EDEM 2026 Chinese UI Localization Pack - Quick Start (English)
  Unofficial, non-invasive add-on. Never modifies EDEM itself.
================================================================

1. Quick Start
   - Double-click EDEM-ZH-Launcher.exe to launch EDEM with a Chinese UI.
     (EDEM's installation folder is auto-detected from the Windows registry.)
   - Double-click "创建桌面中文快捷方式.cmd" to create a separate
     "EDEM 2026 中文版" shortcut on your desktop. Your original English
     EDEM shortcut is NOT modified or overwritten.
   - Launch in English temporarily: double-click "临时用英文启动EDEM.cmd"
     or run: EDEM-ZH-Launcher.exe --english
   - Toggle default mode: double-click "切换为英文界面模式.cmd" (switch the
     Chinese shortcut's default mode to English) or "开启中文界面模式.cmd"
     (switch back to Chinese). Click OK in the popup.
   - If EDEM is not found automatically: open settings.json in Notepad and
     set "edem_path" to the full path of your edem.exe, e.g.:
     { "enabled": true, "edem_path": "C:\\Program Files\\Altair\\...\\edem.exe", "workdir": "" }

2. Safety & Compliance
   - All files and logs stay inside this folder (logs are in logs\).
     No files in the EDEM installation directory are modified, overwritten, or added.
   - Only on-screen Qt widget display text is translated. Internal model strings
     and enum values remain in English, and exported model configurations (.dfg)
     are byte-identical to those exported by the English UI.
   - Never touches licensing modules (liblmx) and performs no license cracking.
     Use only with a legitimately licensed EDEM installation and comply with Altair's EULA.

3. Scope & Known Boundaries
   - Translated: menus and shortcut hints, toolbar labels, settings field labels,
     group boxes, checkboxes, window titles, tooltips, main Options labels, OK/Cancel buttons.
   - Kept in English by design: model tree item labels (protects internal model object names),
     OpenGL viewport HUD text such as "Time" (Chinese glyphs render as question marks),
     product/physics model names, unit symbols, axis letters, and most of the embedded
     web-based Data Browser text.

4. Move & Uninstall
   - You can move this whole folder anywhere. After moving, re-run
     "创建桌面中文快捷方式.cmd" to refresh the desktop shortcut path.
   - To uninstall completely: double-click "移除桌面中文快捷方式.cmd" (removes only the
     Chinese shortcut, never your original one), then delete this folder.

Project page & full English documentation (README.en.md):
https://github.com/LLzzpro/EDEM-2026-zh
