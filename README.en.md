# EDEM 2026 Chinese UI Localization Pack (Unofficial, Non-Invasive)

> English | [简体中文](README.md)

> **Disclaimer**: This project is an unofficial UI localization helper written by an individual enthusiast. It is not affiliated with, endorsed by, or sponsored by Altair Engineering. EDEM is a registered trademark of Altair Engineering. Use this tool only with an EDEM copy that you legally own and are licensed to use, and comply with Altair's End User License Agreement (EULA).

A runtime, non-invasive Chinese UI localization pack for **Altair EDEM 2026 (version 2026.0.0, Qt 6.5.4)**. It combines a **standalone launcher + runtime widget display-layer hooks** to display EDEM in Chinese **without modifying, overwriting, or adding any files inside the EDEM installation directory**. You can switch between Chinese and English at any time for side-by-side reference.

## Screenshots

![Creator](screenshots/creator.png)
![Simulator](screenshots/simulator.png)
![Analyst](screenshots/analyst.png)

## v1.1.1 Hotfix (Chart Tab Clicking Fix)

- **Fixed Analyst chart-type tabs not opening in Chinese mode**: v1.1.0 translated the chart-type tab labels on the Analyst graph setup panel (Histogram, Line, Scatter, Pie, Frequency Spectra), but EDEM switches this specific tab bar by **matching tab text strings**. With Chinese labels, clicking Line/Scatter/Pie snapped back to Histogram. v1.1.1 skips translating **only these five labels** at the Tab widget entry points. Verified in Chinese mode: Histogram, Line, Scatter, and Pie all switch normally, identical to the pure English UI (Frequency Spectra requires multi-timestep simulation data and does not switch in pure English either when data is insufficient).

## What's New in v1.1.0 (Expanded UI Coverage)

- **Broader display-layer coverage**: table column headers (Title → 标题, Message → 消息), message dialog category titles (e.g. POSSIBLE DATA LOSS → 可能发生数据丢失) and **dynamic warning sentences with numbers and paths** (skeleton template matching; numbers and folder paths are preserved verbatim), standard dialog buttons (OK / Cancel / Yes / No / Close, etc.), status bar messages and progress bar text formats, input placeholder hints, dock panel titles (e.g. 前处理树, 求解器设置), numeric readout labels, and additional UI labels (~5,786 global + 2,806 contextual entries + 238 dynamic templates).
- **Safety hardening (dropdown items stay English)**: QComboBox dropdown option text is intentionally **not** replaced, because some applications read currentText() back to persist configuration values (for example the Theme setting in the Windows registry).
- **Regression verified after expansion**: the official Linear_spring example exports a .dfg configuration that is **byte-identical** (58,717 bytes, 0 differing lines) between English mode and Chinese mode launched via the desktop shortcut. All 46,435 files in the EDEM installation directory pass the SHA-256/size audit unchanged.

## Key Features

- **Zero intrusion into the installation directory**: Everything lives in the pack's own folder. No proxy DLLs are placed in EDEM's `bin` folder, and no bytes of `edem.exe` or `Qt6*.dll` are patched. Verified via SHA-256 that all installation files are identical before and after runs.
- **Model data stays untouched (display-layer only)**: Text is translated only at Qt widget display entry points (`setText`, widget constructors, window titles, group-box titles, tooltips, `addAction`, `addTab`, etc.). We deliberately do **not** hook `tr()` or string-construction entry points, so **internal enum values and property names in model memory remain pure English**.
- **Regression-verified**: On official example models, the `.dfg` configuration exported in Chinese mode is **byte-identical** to the one exported by the English UI. Model opening, saving, and module switching are unaffected.
- **Easy Chinese / English switching**:
  - Launch via `EDEM-ZH-Launcher.exe` (or your "EDEM 2026 中文版" shortcut) for Chinese UI.
  - Launch via the original `EDEM 2026` shortcut for the unmodified English UI.
  - Supports `--english` flag and one-click switch scripts.
- **Hot-reloadable dictionary**: A running EDEM checks `zh-CN.dat`'s modification time every 3 seconds. Rebuild the dictionary and updated terms take effect on subsequently refreshed widgets without restarting EDEM.
- **Consistent DEM terminology**: ~5,700+ global and contextual entries following discrete-element (DEM) engineering conventions (e.g. Particle → 颗粒, Bulk Material → 颗粒材料, Contact Model → 接触模型, restitution coefficient → 恢复系数, angle of repose → 休止角).

## Supported Environment

| Item | Requirement |
|---|---|
| OS | Windows 10 / 11 x64 |
| EDEM Version | **EDEM 2026.0.0** (main executable built with Qt 6.5.4 x64; other versions not thoroughly tested) |
| Runtime Dependencies | None (no Python, compiler, or Ghidra/REA required for end users) |
| Build Dependencies (source build only) | Zig 0.17 (or a compatible `zig c++`), Python 3.10+ |

## Usage (Prebuilt Package)

### Option A: Download the ready-to-run release package (Recommended)
Download `EDEM-2026-zh-portable.zip` from the [Releases](https://github.com/LLzzpro/EDEM-2026-zh/releases) page and extract it to any folder, keeping the internal structure intact:

1. Double-click `EDEM-ZH-Launcher.exe` to start EDEM in Chinese. Or double-click `创建桌面中文快捷方式.cmd` to create a separate "EDEM 2026 中文版" desktop shortcut (your original English shortcut is left untouched).
2. To launch in English temporarily: double-click `临时用英文启动EDEM.cmd` (equivalent to `EDEM-ZH-Launcher.exe --english`).
3. To toggle the default mode of the Chinese shortcut: double-click `切换为英文界面模式.cmd` (switch default to English) or `开启中文界面模式.cmd` (switch back to Chinese). Confirm in the popup dialog.
4. The launcher automatically locates `edem.exe` via the Windows registry Uninstall entries. If EDEM is installed in a non-standard location, edit `settings.json` in the pack folder and set the full path in `edem_path`.

An English quick-start guide (`README_EN.txt`) is also included inside the package.

### Scope & Known Limitations (Honest Boundaries)

- **Translated**: Main menus and submenus (with shortcut hints), toolbar labels, field labels / group boxes / checkboxes in settings panels, window and dock panel titles, table headers and safe warning/status cells, dynamic warning sentences, tooltips, main parameter labels in the Options dialog, and standard buttons (OK / Cancel / Yes / No).
- **Intentionally kept in English for safety & stability**:
  1. **The 5 Analyst chart-type tabs** (Histogram, Line, Scatter, Pie, Frequency Spectra: EDEM switches them by matching tab text, so they stay English to keep clicking functional);
  2. **Options dialog left-hand category tree and all dropdown list options** (Options categories are model/index-driven; dropdown strings can be read back into settings via currentText());
  3. **Model tree item labels** (e.g. items in `Creator Tree` / `Analyst Tree`): These strings come directly from internal model object data. Keeping them untranslated prevents internal model names from being altered.
  4. **OpenGL viewport HUD text** (top-left `Time: 0 s`): OpenGL bitmap fonts do not support Chinese glyphs and would render `???`.
  5. Product names and physics model names (EDEM, Altair, Hertz-Mindlin, etc.), unit symbols (mm, Pa, etc.), axis letters X/Y/Z, API identifiers, and most body text of the embedded web-based Data Browser.
- **License compliance**: This tool never touches licensing modules (such as `liblmx`) and performs no cracking, activation bypass, or license circumvention. Because it injects a DLL into a running process, some antivirus software may show a heuristic warning; the tool never disables or bypasses security software.

## Build from Source (One Command)

1. Install [Zig](https://ziglang.org/download/) (0.17 or compatible) and make sure `zig` is on `PATH` (or pass its path via `--zig`).
2. Install Python 3.10+ (standard library only).
3. Run from the repository root:

```bash
# Basic build (works fine without Qt's standard-button .qm file)
python tools/build.py

# Optional: specify Zig path and bundle Qt's official qtbase_zh_CN.qm (localizes native Qt dialog buttons)
python tools/build.py --zig "D:/tools/zig/zig.exe" --qm "D:/qt/translations/qtbase_zh_CN.qm"
```

Output is written to `dist/EDEM-zh-2026/`, and a portable archive `dist/EDEM-2026-zh-portable.zip` is generated alongside it.

> Note: This repository contains **no Altair EDEM binaries** and does not bundle `qtbase_zh_CN.qm` (Qt's official translation file, which you can legally obtain from a Qt installation or a PyQt6/PySide6 wheel and place into `qt-qm/`).

## Customizing the Dictionary & Hot Reload

The source dictionary is `data/zh_dict.json`:

```json
{
  "global": { "English source text": "中文译文" },
  "ctx": { "QCoreApplication context\u001fEnglish source text": "中文译文" }
}
```

After editing `data/zh_dict.json`, rerun `python tools/build.py` (or run `tools/pack_dict.py` directly to write `zh-CN.dat` into a running pack folder). A running Chinese EDEM will detect the file change within 3 seconds and reload automatically.

To pack the dictionary manually:

```bash
python tools/pack_dict.py data/zh_dict.json path/to/zh-CN.dat
```

## How It Works (Brief)

1. The launcher reads `settings.json` or queries the registry to find `edem.exe`, starts EDEM suspended (`CREATE_SUSPENDED`), injects the hook DLL via a remote `LoadLibraryW` thread, immediately resumes the main thread, and exits (no background console window stays open).
2. Inside a worker thread, the hook DLL walks the Import Address Table (IAT) of the target modules (`edem.exe` plus non-system Qt modules loaded later) and atomically swaps pointers only to **Qt6 widget display functions**. Cache misses pass straight through to the original Qt functions, which manage all `QString` memory themselves.
3. Dictionary lookups use a memory-mapped open-addressing FNV-1a hash table — zero disk I/O and zero heap allocation on the lookup hot path.

## Uninstall

1. Run `移除桌面中文快捷方式.cmd` inside the pack folder (it verifies the shortcut target before removing it and never touches your original shortcut).
2. Delete the entire pack folder. Nothing in EDEM's installation directory was ever modified, so no uninstaller is needed.

## License

- The hook, launcher, build scripts, and project documentation in this repository are open-sourced under the **MIT License** (see [LICENSE](LICENSE)).
- The Chinese translations in `data/zh_dict.json` are community-contributed. Pull requests improving terminology or adding entries are welcome!
- During development, the offline PE resource inspection referenced open-source reverse-engineering tool ecosystems (such as REA); the runtime pack itself depends on no third-party reverse-engineering tools.
