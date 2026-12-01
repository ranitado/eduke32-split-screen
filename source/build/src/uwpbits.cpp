// UWP / Xbox replacement for winbits.cpp.
//
// winbits.cpp drives desktop-only Windows features (multimedia timers, DWM,
// power plans, keyboard layouts, single-instance semaphore, MessageBox).
// None of that exists inside a UWP app container, so this file provides the
// same entry points as safe no-ops or SDL-based equivalents.

#ifdef EDUKE32_UWP

#include "winbits.h"

#include "baselayer.h"
#include "build.h"
#include "osd.h"

int32_t win_boostpriority;
char    win_silentvideomodeswitch;

int32_t windowsCheckForUpdates(char *buffer)
{
    (void)buffer;
    return 0;
}

// The Xbox only ever runs one instance of an app.
int  windowsCheckAlreadyRunning(void) { return 1; }
int  windowsPreInit(void) { return 0; }
void windowsPlatformInit(void) { }
void windowsPlatformCleanup(void) { }
void windowsDwmSetupComposition(int const compEnable) { (void)compEnable; }
void windowsHandleFocusChange(int const appactive) { (void)appactive; }
void windowsWaitForVBlank(void) { }

void windowsSetKeyboardLayout(char const *layout, int focusChanged)
{
    (void)layout;
    (void)focusChanged;
}

LPTSTR windowsGetErrorMessage(DWORD code)
{
    static TCHAR lpMsgBuf[1024];

    if (!FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code,
                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), lpMsgBuf, ARRAY_SIZE(lpMsgBuf), NULL))
        Bsnprintf(lpMsgBuf, ARRAY_SIZE(lpMsgBuf), "error 0x%08lx", (unsigned long)code);

    return lpMsgBuf;
}

void windowsShowError(const char *m)
{
    LOG_F(ERROR, "%s: %s", m, windowsGetErrorMessage(GetLastError()));
    wm_msgbox(apptitle, "%s: %s", m, windowsGetErrorMessage(GetLastError()));
}

// ---------------------------------------------------------------------------
// USB drive import
//
// broadFileSystemAccess only applies to the WinRT storage APIs and to the
// "FromApp" Win32 variants. The plain CRT/Win32 calls the engine uses
// (open, fopen, _findfirst) are still confined to the app's own folders, so
// files on a USB drive are copied into LocalState with the FromApp calls and
// the engine then reads them from there like any other file.
// ---------------------------------------------------------------------------

#include <fcntl.h>
#include <fileapifromapp.h>
#include <io.h>
#include <string>

static std::wstring uwp_widen(char const *s)
{
    int const len = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (len <= 1)
        return std::wstring();
    std::wstring out(len - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &out[0], len);
    for (auto &c : out)
        if (c == L'/')
            c = L'\\';
    while (!out.empty() && out.back() == L'\\')
        out.pop_back();
    return out;
}

int uwp_open_read(char const *path)
{
    std::wstring const wpath = uwp_widen(path);
    if (wpath.empty())
        return -1;

    HANDLE const handle = CreateFileFromAppW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return -1;

    int const fd = _open_osfhandle((intptr_t)handle, _O_RDONLY | _O_BINARY);
    if (fd < 0)
        CloseHandle(handle);
    return fd;
}

int uwp_import_folder(char const *srcdir, char const *dstdir, char const *pattern, int (*accept)(char const *path, uint64_t size))
{
    std::wstring const src = uwp_widen(srcdir), dst = uwp_widen(dstdir);
    std::wstring const wpattern = uwp_widen(pattern ? pattern : "*");
    if (src.empty() || dst.empty() || wpattern.empty())
        return -1;

    WIN32_FIND_DATAW fd;
    HANDLE const find = FindFirstFileExFromAppW((src + L"\\" + wpattern).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : -1;  // the folder exists, nothing matches

    int copied = 0;

    do
    {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
            continue;

        std::wstring const from = src + L"\\" + fd.cFileName;
        std::wstring const to   = dst + L"\\" + fd.cFileName;

        WIN32_FILE_ATTRIBUTE_DATA existing;
        if (GetFileAttributesExFromAppW(to.c_str(), GetFileExInfoStandard, &existing) &&
            existing.nFileSizeHigh == fd.nFileSizeHigh && existing.nFileSizeLow == fd.nFileSizeLow)
            continue;

        char name[MAX_PATH * 3];
        if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof(name), nullptr, nullptr))
            Bstrcpy(name, "?");

        if (accept)
        {
            char path[MAX_PATH * 4];
            Bsnprintf(path, sizeof(path), "%s/%s", srcdir, name);
            if (!accept(path, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow))
                continue;
        }

        if (CopyFileFromAppW(from.c_str(), to.c_str(), FALSE))
        {
            LOG_F(INFO, "Imported \"%s\" from %s.", name, srcdir);
            ++copied;
        }
        else
            LOG_F(ERROR, "Unable to import \"%s\" from %s: %s", name, srcdir, windowsGetErrorMessage(GetLastError()));
    }
    while (FindNextFileW(find, &fd));

    FindClose(find);
    return copied;
}

// ---------------------------------------------------------------------------
// Crash and exit logging
//
// There is no debugger attached on the console, loguru installs no signal
// handlers on Windows, and a UWP app that calls exit() simply disappears. So
// the call stack of any exit or unhandled exception goes to the log, one
// "module+offset" per frame; offsets into the game's exe can be resolved
// against its PDB.
// ---------------------------------------------------------------------------

static void uwp_log_frame(loguru::Verbosity verbosity, unsigned num, void *pc)
{
    PVOID base = nullptr;
    char  name[MAX_PATH] = "?";

    if (RtlPcToFileHeader(pc, &base) && base)
    {
        wchar_t wpath[MAX_PATH];
        DWORD const len = GetModuleFileNameW((HMODULE)base, wpath, ARRAY_SIZE(wpath));
        if (len && len < ARRAY_SIZE(wpath))
        {
            wchar_t const *slash = wcsrchr(wpath, L'\\');
            WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : wpath, -1, name, sizeof(name), nullptr, nullptr);
        }
    }

    VLOG_F(verbosity, "  #%02u %s+0x%llx", num, name, (unsigned long long)((uintptr_t)pc - (uintptr_t)base));
}

static void uwp_log_stack(loguru::Verbosity verbosity, unsigned skip)
{
    void *frames[48];
    USHORT const n = RtlCaptureStackBackTrace(skip + 1, ARRAY_SIZE(frames), frames, nullptr);

    for (USHORT i = 0; i < n; i++)
        uwp_log_frame(verbosity, i, frames[i]);
}

static LONG WINAPI uwp_unhandled_exception(EXCEPTION_POINTERS *ep)
{
    static volatile LONG entered;
    if (InterlockedExchange(&entered, 1))
        return EXCEPTION_CONTINUE_SEARCH;

    EXCEPTION_RECORD const *rec = ep->ExceptionRecord;
    LOG_F(ERROR, "Unhandled exception 0x%08lx, faulting address:", (unsigned long)rec->ExceptionCode);
    uwp_log_frame(loguru::Verbosity_ERROR, 0, rec->ExceptionAddress);
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2)
        LOG_F(ERROR, "Access violation %s address 0x%llx", rec->ExceptionInformation[0] ? "writing" : "reading",
              (unsigned long long)rec->ExceptionInformation[1]);
    LOG_F(ERROR, "Call stack:");
    uwp_log_stack(loguru::Verbosity_ERROR, 0);
    loguru::flush();

    return EXCEPTION_CONTINUE_SEARCH;
}

static void uwp_log_exit(void)
{
    LOG_F(INFO, "Process exiting, call stack:");
    uwp_log_stack(loguru::Verbosity_INFO, 0);
    loguru::flush();
}

void uwp_install_crash_logging(void)
{
    SetUnhandledExceptionFilter(uwp_unhandled_exception);
    atexit(uwp_log_exit);
}

#endif // EDUKE32_UWP
