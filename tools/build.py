# -*- coding: utf-8 -*-
"""
一键编译并打包 EDEM 2026 中文汉化包（纯界面控件显示层翻译）。
用法：
  python tools/build.py                     # 使用 PATH 中的 zig（或脚本所在 tools/zig 目录内的 zig）
  python tools/build.py --zig C:/path/zig.exe --qm C:/path/qtbase_zh_CN.qm
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DIST = REPO_ROOT / "dist" / "EDEM-zh-2026"

def find_zig(custom: str | None) -> str:
    if custom:
        p = Path(custom).resolve()
        if p.is_file(): return str(p)
        raise SystemExit(f"找不到指定的 zig.exe: {p}")
    w = shutil.which("zig")
    if w: return w
    # fallback: search repo tools/zig recursively
    zdir = REPO_ROOT / "tools" / "zig"
    if zdir.exists():
        hits = list(zdir.rglob("zig.exe"))
        if hits: return str(hits[0])
    raise SystemExit("未找到 zig。请先安装 Zig 0.14+/0.17 或执行 --zig 指定 zig.exe 路径。")

def main():
    ap = argparse.ArgumentParser(description="构建 EDEM 2026 中文汉化包")
    ap.add_argument("--zig", help="zig.exe 路径（可选）")
    ap.add_argument("--qm", help="可选：Qt 官方 qtbase_zh_CN.qm 路径（放入成品后用于 Qt 原生弹窗按钮中文化）")
    args = ap.parse_args()

    zig = find_zig(args.zig)
    build_tmp = REPO_ROOT / "build" / "tmp"
    build_tmp.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env["TMP"] = str(build_tmp); env["TEMP"] = str(build_tmp)
    env["ZIG_GLOBAL_CACHE_DIR"] = str(REPO_ROOT / "build" / "zig-cache")

    if DIST.exists():
        shutil.rmtree(DIST)
    (DIST / "qt-qm").mkdir(parents=True)
    (DIST / "logs").mkdir(parents=True)

    print("[0/3] 生成动态模板匹配表 src/patterns.inc...")
    subprocess.run([sys.executable, str(REPO_ROOT / "tools" / "gen_patterns.py")], check=True, env=env)
    print("[1/3] 编译 Hook DLL 与启动器...")
    subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++17", "-O2", "-shared",
                    "-fno-exceptions", "-fno-rtti", "-o", str(DIST / "edem_zh_hook.dll"),
                    str(REPO_ROOT / "src" / "hook.cpp"), "-luser32", "-lpsapi"], check=True, env=env)
    subprocess.run([zig, "c++", "-target", "x86_64-windows-gnu", "-std=c++17", "-O2", "-fno-exceptions",
                    "-fno-rtti", "-Wl,--subsystem,windows", "-o", str(DIST / "EDEM-ZH-Launcher.exe"),
                    str(REPO_ROOT / "src" / "launcher.cpp"), "-luser32", "-ladvapi32"], check=True, env=env)

    print("[2/3] 打包词典 zh-CN.dat...")
    subprocess.run([sys.executable, str(REPO_ROOT / "tools" / "pack_dict.py"),
                    str(REPO_ROOT / "data" / "zh_dict.json"), str(DIST / "zh-CN.dat")], check=True, env=env)

    print("[3/3] 复制辅助脚本、图标与说明文档...")
    shutil.copytree(REPO_ROOT / "dist_templates", DIST, dirs_exist_ok=True)
    if args.qm:
        qm_src = Path(args.qm).resolve()
        if not qm_src.is_file(): raise SystemExit(f"找不到 .qm 文件: {qm_src}")
        shutil.copy2(qm_src, DIST / "qt-qm" / "qtbase_zh_CN.qm")
    else:
        (DIST / "qt-qm").mkdir(exist_ok=True)

    # settings.json: 默认 edem_path 留空，由启动器从注册表 Uninstall 项自动探测 EDEM 路径
    settings = {"enabled": True, "edem_path": "", "workdir": ""}
    (DIST / "settings.json").write_text(json.dumps(settings, ensure_ascii=False, indent=2), encoding="utf-8")

    # 生成便携 ZIP
    zip_base = REPO_ROOT / "dist" / "EDEM-2026-zh-portable"
    zip_path = shutil.make_archive(str(zip_base), "zip", root_dir=str(DIST.parent), base_dir="EDEM-zh-2026")
    print("构建完成：", DIST)
    print("便携 ZIP：", zip_path)

if __name__ == "__main__":
    main()