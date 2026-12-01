// Windows layer-independent code

#ifndef winbits_h__
#define winbits_h__

#ifndef EDUKE32_UWP
# define NEED_DWMAPI_H
# define NEED_BCRYPT_H
#endif

#include "windows_inc.h"

#include "compat.h"

#ifdef APPNAME
# define WindowClass APPNAME
#else
# define WindowClass "buildapp"
#endif

// TODO: actually make the layout switching unnecessary :/

extern int32_t win_boostpriority;
extern char    win_silentvideomodeswitch;
#ifndef EDUKE32_UWP
extern DWM_TIMING_INFO timingInfo;
#endif

// On UWP (EDUKE32_UWP) these are implemented by uwpbits.cpp instead of winbits.cpp;
// the desktop-only ones (command line, keyboard layouts, version) are not available there.
int32_t windowsCheckForUpdates(char *buffer);
int     windowsCheckAlreadyRunning(void);
void    windowsDwmSetupComposition(int compEnable);
LPTSTR  windowsGetErrorMessage(DWORD code);
#ifndef EDUKE32_UWP
int     windowsGetCommandLine(char **argvbuf);
HKL     windowsGetSystemKeyboardLayout(void);
char *  windowsGetSystemKeyboardLayoutName(void);
BOOL    windowsGetVersion(void);
#endif
void    windowsHandleFocusChange(int const appactive);
void    windowsShowError(const char *m);
void    windowsPlatformCleanup(void);
void    windowsPlatformInit(void);
int     windowsPreInit(void);
void    windowsSetKeyboardLayout(char const *layout, int focusChanged = false);
void    windowsWaitForVBlank(void);
#endif // winbits_h__
