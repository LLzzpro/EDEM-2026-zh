#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

static void join_path_w(wchar_t* out, int cap, const wchar_t* dir, const wchar_t* file) {
    wcsncpy(out, dir, cap - 1);
    out[cap - 1] = 0;
    size_t l = wcslen(out);
    if (l > 0 && out[l-1] != L'\\') {
        if ((int)l < cap - 1) { out[l] = L'\\'; out[l+1] = 0; }
    }
    wcsncat(out, file, cap - (int)wcslen(out) - 1);
}

static bool file_exists_w(const wchar_t* p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool read_file_text_w(const wchar_t* path, char* buf, int cap) {
    HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    DWORD rd = 0;
    BOOL ok = ReadFile(hf, buf, (DWORD)(cap - 1), &rd, nullptr);
    CloseHandle(hf);
    if (!ok) return false;
    buf[rd] = 0;
    return true;
}

// Simple tolerant JSON string field reader ("key": "value") handling \\ and \" escapes and UTF-8 pass-through
static bool json_get_string(const char* json, const char* key, wchar_t* out, int out_cap) {
    char pat[128];
    wsprintfA(pat, "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (!p) return false;
    p = strchr(p + strlen(pat), ':');
    if (!p) return false;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p != '\"') return false;
    ++p;

    // Collect UTF-8 bytes unescaped into temp then convert UTF-8 -> UTF-16
    char u8[MAX_PATH * 2];
    int n = 0;
    while (*p && *p != '\"' && n < (int)sizeof(u8) - 2) {
        if (*p == '\\' && *(p + 1)) {
            ++p;
            if (*p == 'n') { u8[n++] = '\n'; ++p; }
            else if (*p == 'r') { u8[n++] = '\r'; ++p; }
            else if (*p == 't') { u8[n++] = '\t'; ++p; }
            else { u8[n++] = *p; ++p; } // handles \\ -> \ and \" -> "
        } else {
            u8[n++] = *p++;
        }
    }
    u8[n] = 0;
    int wn = MultiByteToWideChar(CP_UTF8, 0, u8, -1, out, out_cap);
    return wn > 0;
}

static bool json_get_bool_default(const char* json, const char* key, bool def_val) {
    char pat[128];
    wsprintfA(pat, "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (!p) return def_val;
    p = strchr(p + strlen(pat), ':');
    if (!p) return def_val;
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    if (strncmp(p, "true", 4) == 0) return true;
    if (strncmp(p, "false", 5) == 0) return false;
    return def_val;
}

static bool registry_find_edem(wchar_t* out_exe, int cap) {
    const wchar_t* subkeys[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
        L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"
    };
    for (int s = 0; s < 2; ++s) {
        HKEY hRoot = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkeys[s], 0, KEY_READ | KEY_WOW64_64KEY, &hRoot) != ERROR_SUCCESS) {
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkeys[s], 0, KEY_READ, &hRoot) != ERROR_SUCCESS) continue;
        }
        wchar_t subname[256];
        for (DWORD i = 0; i < 4096; ++i) {
            DWORD snlen = 255;
            LONG er = RegEnumKeyExW(hRoot, i, subname, &snlen, nullptr, nullptr, nullptr, nullptr);
            if (er != ERROR_SUCCESS) break;
            HKEY hSub = nullptr;
            if (RegOpenKeyExW(hRoot, subname, 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
                wchar_t disp[256] = {0};
                DWORD dsize = sizeof(disp);
                DWORD dtype = 0;
                LONG rr = RegQueryValueExW(hSub, L"DisplayName", nullptr, &dtype, (LPBYTE)disp, &dsize);
                if (rr == ERROR_SUCCESS && (dtype == REG_SZ || dtype == REG_EXPAND_SZ) && wcsstr(disp, L"EDEM")) {
                    // Look for matching InstallLocation ending with EDEM or DisplayIcon pointing to edem.exe
                    wchar_t icon[1024] = {0};
                    DWORD isize = sizeof(icon);
                    RegQueryValueExW(hSub, L"DisplayIcon", nullptr, &dtype, (LPBYTE)icon, &isize);
                    if (icon[0]) {
                        // strip surrounding quotes and ",0"
                        wchar_t clean[1024];
                        wcsncpy(clean, icon, 1023);
                        clean[1023] = 0;
                        wchar_t* comma = wcsstr(clean, L",0");
                        if (comma) *comma = 0;
                        if (clean[0] == L'"') {
                            memmove(clean, clean + 1, wcslen(clean) * sizeof(wchar_t));
                            wchar_t* q2 = wcsrchr(clean, L'"');
                            if (q2) *q2 = 0;
                        }
                        if (wcsstr(clean, L"edem.exe") && file_exists_w(clean)) {
                            wcsncpy(out_exe, clean, cap - 1);
                            out_exe[cap - 1] = 0;
                            RegCloseKey(hSub); RegCloseKey(hRoot);
                            return true;
                        }
                    }
                    wchar_t iloc[1024] = {0};
                    DWORD lsize = sizeof(iloc);
                    RegQueryValueExW(hSub, L"InstallLocation", nullptr, &dtype, (LPBYTE)iloc, &lsize);
                    if (iloc[0]) {
                        wchar_t cand[MAX_PATH];
                        // try InstallLocation + \EDEM\bin\edem.exe or \bin\edem.exe
                        join_path_w(cand, MAX_PATH, iloc, L"EDEM\\bin\\edem.exe");
                        if (file_exists_w(cand)) { wcsncpy(out_exe, cand, cap - 1); out_exe[cap-1] = 0; RegCloseKey(hSub); RegCloseKey(hRoot); return true; }
                        join_path_w(cand, MAX_PATH, iloc, L"bin\\edem.exe");
                        if (file_exists_w(cand)) { wcsncpy(out_exe, cand, cap - 1); out_exe[cap-1] = 0; RegCloseKey(hSub); RegCloseKey(hRoot); return true; }
                    }
                }
                RegCloseKey(hSub);
            }
        }
        RegCloseKey(hRoot);
    }
    return false;
}

static void log_launcher(const wchar_t* log_dir, const wchar_t* line) {
    wchar_t path[MAX_PATH];
    join_path_w(path, MAX_PATH, log_dir, L"launcher.log");
    HANDLE hf = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t buf[1600];
    wsprintfW(buf, L"[%04d-%02d-%02d %02d:%02d:%02d] %s\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, line);
    char u8[3200];
    int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, u8, sizeof(u8), nullptr, nullptr);
    if (n > 1) {
        DWORD wr = 0;
        WriteFile(hf, u8, n - 1, &wr, nullptr);
    }
    CloseHandle(hf);
}

int WINAPI WinMain(HINSTANCE hinst, HINSTANCE prev, LPSTR cmdlineA, int show) {
    wchar_t self_path[MAX_PATH];
    GetModuleFileNameW(nullptr, self_path, MAX_PATH);
    wchar_t self_dir[MAX_PATH];
    wcsncpy(self_dir, self_path, MAX_PATH - 1);
    self_dir[MAX_PATH - 1] = 0;
    wchar_t* slash = wcsrchr(self_dir, L'\\');
    if (slash) *slash = 0;

    wchar_t settings_path[MAX_PATH];
    join_path_w(settings_path, MAX_PATH, self_dir, L"settings.json");
    char jsonbuf[8192];
    bool has_settings = read_file_text_w(settings_path, jsonbuf, sizeof(jsonbuf));
    if (!has_settings) jsonbuf[0] = 0;

    // Parse command line for --english / -en / --zh
    wchar_t cmdlineW[4096];
    wcsncpy(cmdlineW, GetCommandLineW(), 4095);
    cmdlineW[4095] = 0;
    bool force_en = (wcsstr(cmdlineW, L"--english") != nullptr || wcsstr(cmdlineW, L" -en") != nullptr);
    bool enabled_cfg = json_get_bool_default(jsonbuf, "enabled", true);
    bool use_zh = enabled_cfg && !force_en;

    wchar_t target[MAX_PATH] = {0};
    json_get_string(jsonbuf, "edem_path", target, MAX_PATH);
    if (!target[0] || !file_exists_w(target)) {
        if (!registry_find_edem(target, MAX_PATH)) {

        }
    }
    if (!file_exists_w(target)) {
        MessageBoxW(nullptr, L"未找到 EDEM 主程序 edem.exe。请在 settings.json 中检查 edem_path 路径是否正确。", L"EDEM 2026 汉化启动器", MB_OK | MB_ICONERROR);
        return 2;
    }

    wchar_t workdir[MAX_PATH];
    if (!json_get_string(jsonbuf, "workdir", workdir, MAX_PATH) || !workdir[0]) {
        // default working directory to Documents\... original official workdir if exists, else target's folder
        if (GetEnvironmentVariableW(L"USERPROFILE", workdir, MAX_PATH - 32) > 0) { wcscat(workdir, L"\\Documents"); }
        if (GetFileAttributesW(workdir) == INVALID_FILE_ATTRIBUTES) {
            wcsncpy(workdir, target, MAX_PATH - 1);
            wchar_t* bs = wcsrchr(workdir, L'\\');
            if (bs) *bs = 0;
        }
    }

    wchar_t log_dir[MAX_PATH];
    join_path_w(log_dir, MAX_PATH, self_dir, L"logs");
    CreateDirectoryW(log_dir, nullptr);

    wchar_t logline[2048];
    wsprintfW(logline, L"Launch mode=%s target=%s", use_zh ? L"ZH" : L"EN", target);
    log_launcher(log_dir, logline);

    // Prepare hook config paths & environment BEFORE CreateProcessW so child inherits them
    wchar_t dict_path[MAX_PATH], wl_path[MAX_PATH], qm_dir[MAX_PATH], dll_path[MAX_PATH];
    join_path_w(dict_path, MAX_PATH, self_dir, L"zh-CN.dat");
    join_path_w(wl_path, MAX_PATH, self_dir, L"whitelist2.bin");
    join_path_w(qm_dir, MAX_PATH, self_dir, L"qt-qm");
    join_path_w(dll_path, MAX_PATH, self_dir, L"edem_zh_hook.dll");

    SetEnvironmentVariableW(L"EDEM_ZH_DICT", dict_path);
    SetEnvironmentVariableW(L"EDEM_ZH_WL", wl_path);
    SetEnvironmentVariableW(L"EDEM_ZH_QM_DIR", qm_dir);
    SetEnvironmentVariableW(L"EDEM_ZH_LOG_DIR", log_dir);
    SetEnvironmentVariableW(L"EDEM_ZH_OBS_FL", L"0");
    SetEnvironmentVariableW(L"EDEM_ZH_OBS_QS", L"0");
    SetEnvironmentVariableW(L"EDEM_ZH_CHANNELS", L"10");

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    wchar_t cmd[MAX_PATH * 2];
    wchar_t openFile[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"EDEM_ZH_OPEN_FILE", openFile, MAX_PATH) > 0 && file_exists_w(openFile)) {
        wsprintfW(cmd, L"\"%s\" \"%s\"", target, openFile);
    } else {
        wsprintfW(cmd, L"\"%s\"", target);
    }

    DWORD creationFlags = use_zh ? CREATE_SUSPENDED : 0;
    BOOL ok = CreateProcessW(target, cmd, nullptr, nullptr, FALSE, creationFlags, nullptr, workdir, &si, &pi);
    if (!ok) {
        wchar_t msg[512];
        wsprintfW(msg, L"启动 EDEM 失败（Windows 错误码 %lu）。\n路径：%s", GetLastError(), target);
        MessageBoxW(nullptr, msg, L"EDEM 汉化启动器", MB_OK | MB_ICONERROR);
        log_launcher(log_dir, L"CreateProcess failed");
        return 3;
    }

    if (!use_zh) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        log_launcher(log_dir, L"Started English without hook.");
        return 0;
    }




    bool injected = false;
    if (file_exists_w(dll_path) && file_exists_w(dict_path)) {
        size_t bytes = (wcslen(dll_path) + 1) * sizeof(wchar_t);
        void* remote_mem = VirtualAllocEx(pi.hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (remote_mem && WriteProcessMemory(pi.hProcess, remote_mem, dll_path, bytes, nullptr)) {
            HMODULE hK32 = GetModuleHandleW(L"kernel32.dll");
            LPTHREAD_START_ROUTINE loadLibAddr = (LPTHREAD_START_ROUTINE)GetProcAddress(hK32, "LoadLibraryW");
            HANDLE hRemoteThread = CreateRemoteThread(pi.hProcess, nullptr, 0, loadLibAddr, remote_mem, 0, nullptr);
            if (hRemoteThread) {
                DWORD wr = WaitForSingleObject(hRemoteThread, 20000);
                DWORD exit_code = 0;
                if (wr == WAIT_OBJECT_0 && GetExitCodeThread(hRemoteThread, &exit_code) && exit_code != 0) {
                    injected = true;
                }
                CloseHandle(hRemoteThread);
            }
        }
        if (remote_mem) VirtualFreeEx(pi.hProcess, remote_mem, 0, MEM_RELEASE);
    }

    // Resume main thread regardless so user is never stuck on a suspended process
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (!injected) {
        log_launcher(log_dir, L"Hook injection failed, EDEM running in English.");
        MessageBoxW(nullptr, L"翻译模块注入失败，已按英文原版启动 EDEM。\n请查看 logs 目录日志，或检查杀毒软件是否拦截。", L"EDEM 汉化启动器", MB_OK | MB_ICONWARNING);
        return 4;
    }
    log_launcher(log_dir, L"Hook injected successfully.");
    return 0;
}
