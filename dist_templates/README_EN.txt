================================================================
  EDEM 2026 Chinese UI Localization Pack v1.1.1 - Quick Start (English)
  Unofficial, non-invasive add-on. Never modifies EDEM itself.
================================================================

2a. Hotfix in v1.1.1
   - Fixed Analyst chart-type tabs (Line / Scatter / Pie / Histogram) not switching in Chinese mode:
     EDEM switches those specific tabs by matching tab text, so these five labels are kept in English:
     Histogram, Line, Scatter, Pie, Frequency Spectra. (Note: Frequency Spectra requires multi-timestep
     simulation data and does not open in pure English either when insufficient timesteps exist.)

1. Quick Start
   - Double-click EDEM-ZH-Launcher.exe to launch EDEM with a Chinese UI.
     (EDEM's installation folder is auto-detected from the Windows registry.)
   - Double-click the desktop-shortcut helper script ("创建桌面中文快捷方式.cmd")
     to create a separate Chinese shortcut on your desktop. Your original
     English EDEM shortcut is NOT modified or overwritten.
   - Launch in English temporarily: run "EDEM-ZH-Launcher.exe --english"
     or double-click "临时用英文启动EDEM.cmd".
   - Toggle default mode: double-click "切换为英文界面模式.cmd" (switch the
     Chinese shortcut's default mode to English) or "开启中文界面模式.cmd"
     (switch back to Chinese). Confirm in the popup.
   - If EDEM is not found automatically: open settings.json in a text editor
     and set "edem_path" to the full path of your edem.exe.

2. What is New in v1.1.0
   - Table column headers (e.g. Title -> 标题, Message -> 消息).
   - Message dialog category titles and dynamic warning texts with numbers/paths
     (numbers and folder paths are preserved verbatim).
   - Standard dialog buttons (OK -> 确定, Cancel -> 取消, Yes/No, Close, Save, Apply, etc.).
   - Status bar messages, progress bar text format, input placeholder hints,
     dock panel titles, numeric readout labels, and additional UI labels.
   - Hot-reloadable dictionary: updates to zh-CN.dat are picked up within ~3 seconds.

3. Safety & Compliance
   - Pure widget display-layer translation only. Never hooks Qt tr() at the source
     and never changes strings stored inside model objects.
   - Verified: exported .dfg model configuration on the official Linear_spring
     example is byte-identical (58,717 bytes, 0 line differences) between Chinese
     and English UI modes.
   - Dropdown (combo box) items and Options left navigation categories are kept in
     English on purpose: some programs read text back via currentText()/model roles
     to persist settings; keeping them in English prevents settings corruption.
   - All files and logs stay inside this folder (logs are in logs\). No files in the
     EDEM installation directory are modified, overwritten, or added.
   - Never touches licensing modules (liblmx) and performs no license cracking.
     Use only with a legitimately licensed EDEM and comply with Altair's EULA.

4. Intentionally Kept in English (Scope Boundaries)
   - Model tree node labels (Creator/Analyst model trees): linked to internal object names.
   - Options dialog left-hand category tree, dropdown list options, and the 5 Analyst chart-type tabs (Histogram, Line, Scatter, Pie, Frequency Spectra).
   - OpenGL viewport HUD text (e.g. "Time: 0 s"), product/physics model names, unit symbols.
   - Embedded web-based Data Browser / Solve Report HTML page body text.

5. Move & Uninstall
   - Move this whole folder anywhere, then re-run the desktop shortcut helper script.
   - To uninstall: run the shortcut-removal script (only removes the Chinese shortcut),
     then delete this folder.

Project page:
https://github.com/LLzzpro/EDEM-2026-zh
