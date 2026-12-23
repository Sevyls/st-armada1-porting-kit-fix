/*
 * armfix: helper injected into Star Trek Armada (via Strlkup.dll proxy).
 *
 * Problem on macOS/Wine: the GOG DirectX wrapper draws the whole menu into the
 * game window, while Armada's (invisible) shell dialogs sit on top to receive
 * mouse input. The Wine Mac driver keeps a window fully transparent until it
 * has drawn something; macOS then lets clicks fall through it to the
 * (disabled) game window -> beep, no input.
 *
 * Fix: for every caption-less popup dialog owned by the game window, make it
 * layered with a low alpha (armfix.txt, default 13/255 - below ~13 macOS
 * treats the window as click-through) and paint it once, so the Mac driver
 * considers it drawn/opaque and macOS delivers clicks to it.
 *
 * Also:
 * - Cmd+Tab: hide deactivation in favour of another app from the game (it
 *   crashed during loading / minimized to 1x1) and make its windows fully
 *   transparent while another app is in front.
 * - Overlapping menus: redraw the front menu when a covered menu paints
 *   over it (GOG's wrapper composites all menus regardless of z-order).
 * - In-mission mouse: smoothed, scaled cursor deltas ("mouse=" in
 *   armfix.txt); re-hide the macOS pointer when it reappears.
 * - Mouse wheel -> held keypad +/- for camera zoom ("wheel=").
 * - Interface transparency (unit portrait): 32-bit interface textures and
 *   alpha blending instead of colour key / alpha test.
 *
 * Diagnostics (logging, tracers, experiments) only with -DARMFIX_DIAG.
 * Details: docs/INVESTIGATION.md, sections 2-4 and 6-9.
 */
#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef LWA_ALPHA
#define LWA_ALPHA 0x2
#endif

#ifdef ARMFIX_DIAG
static void diag(const char *fmt, ...);
static void diag_hook_dlgproc(HWND h);
#else
#define diag(...) ((void)0)
#define diag_hook_dlgproc(h) ((void)0)
#endif

#define MAX_TRACK 64
static HWND tracked[MAX_TRACK];
static BYTE g_alpha = 13;
static volatile LONG g_mouse_pct = 100;   /* armfix.txt "mouse=<percent>" */

static int ntracked;

static int is_tracked(HWND h)
{
    for (int i = 0; i < ntracked; i++) if (tracked[i] == h) return 1;
    return 0;
}

static void untrack_invisible(void)
{
    int j = 0;
    for (int i = 0; i < ntracked; i++)
        if (IsWindow(tracked[i]) && IsWindowVisible(tracked[i])) tracked[j++] = tracked[i];
    ntracked = j;
}

static void fix_dialog(HWND h)
{
    LONG ex = GetWindowLongA(h, GWL_EXSTYLE);
    RECT rc;
    HDC dc;

    if (g_alpha < 255 && !(ex & WS_EX_LAYERED))
        SetWindowLongA(h, GWL_EXSTYLE, ex | WS_EX_LAYERED);
    if (g_alpha < 255) SetLayeredWindowAttributes(h, 0, g_alpha, LWA_ALPHA);

    /* paint the dialog once so the Mac driver treats it as drawn (opaque);
       at low opacity it is practically invisible but receives clicks. */
    GetClientRect(h, &rc);
    if ((dc = GetDC(h)))
    {
        HBRUSH b = (HBRUSH)GetStockObject(BLACK_BRUSH);
        FillRect(dc, &rc, b);
        ReleaseDC(h, dc);
    }
    GdiFlush();
}

/* a visible menu dialog of the game's shell */
static BOOL is_shell_dialog(HWND h)
{
    DWORD pid;
    char cls[64];
    HWND owner;
    LONG style;

    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return FALSE;
    if (!IsWindowVisible(h)) return FALSE;
    if (!GetClassNameA(h, cls, sizeof(cls)) || lstrcmpA(cls, "#32770")) return FALSE;
    style = GetWindowLongA(h, GWL_STYLE);
    if (!(style & WS_POPUP) || (style & WS_CHILD)) return FALSE;
    if ((style & WS_CAPTION) == WS_CAPTION) return FALSE;  /* real message/config dialogs */
    /* the dialog must belong to the game: its owner chain (shell dialogs
       open nested sub-dialogs owned by other dialogs) must reach the
       "Armada" main window */
    owner = GetWindow(h, GW_OWNER);
    for (int depth = 0; owner && depth < 8; depth++)
    {
        if (GetClassNameA(owner, cls, sizeof(cls)) && !lstrcmpA(cls, "Armada")) return TRUE;
        owner = GetWindow(owner, GW_OWNER);
    }
    return FALSE;
}

static BOOL CALLBACK enum_proc(HWND h, LPARAM lp)
{
    if (!is_shell_dialog(h)) return TRUE;
    if (is_tracked(h)) return TRUE;

    diag("fix_dialog %p", h);
    fix_dialog(h);
    diag_hook_dlgproc(h);
    if (ntracked < MAX_TRACK) tracked[ntracked++] = h;
    return TRUE;
}

static void read_config(void)
{
    char path[MAX_PATH], *s;
    char buf[128] = {0};
    HANDLE f;
    DWORD got = 0;
    GetModuleFileNameA(NULL, path, MAX_PATH);
    if ((s = strrchr(path, '\\'))) s[1] = 0;
    lstrcatA(path, "armfix.txt");
    f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f != INVALID_HANDLE_VALUE)
    {
        if (ReadFile(f, buf, sizeof(buf) - 1, &got, NULL) && got)
        {
            int v = atoi(buf);
            if (v >= 0 && v <= 255) g_alpha = (BYTE)v;
            if ((s = strstr(buf, "mouse=")))
            {
                v = atoi(s + 6);
                if (v >= 10 && v <= 1000) g_mouse_pct = v;
            }
            if ((s = strstr(buf, "wheel=")))
            {
                extern LONG g_wheel_ms;
                v = atoi(s + 6);
                if (v >= -2000 && v <= 2000) g_wheel_ms = v;
            }
#ifdef ARMFIX_DIAG
            { extern volatile LONG g_prof; g_prof = (s = strstr(buf, "prof=")) ? atoi(s + 5) : 0; }
#endif
        }
        CloseHandle(f);
    }
}

static void apply_alpha_all(void)
{
    for (int i = 0; i < ntracked; i++)
    {
        HWND h = tracked[i];
        LONG ex = GetWindowLongA(h, GWL_EXSTYLE);
        if (!(ex & WS_EX_LAYERED)) SetWindowLongA(h, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        SetLayeredWindowAttributes(h, 0, g_alpha, LWA_ALPHA);
    }
}


/* ---- keep the game "active" when the user switches away (Cmd+Tab) -------
 * On deactivation the game and Wine's wined3d minimize the fullscreen window
 * and release/restore Direct3D resources. Under Wine on macOS the window
 * can't be restored afterwards, and doing it during a loading screen crashes
 * the game. We subclass the game window and hide the deactivation (and the
 * matching re-activation) from everything behind us. */
static BOOL g_hid_deactivate;

/* While the game is in the background its fullscreen windows would still
   cover the screen (and catch clicks). Make them fully transparent - macOS
   then shows the other apps and passes clicks through - and restore them
   when the game becomes active again. Nothing is minimized or hidden for
   Windows, so the game and Direct3D don't notice anything. */
#define MAX_FADED 16
static HWND g_faded[MAX_FADED];
static BYTE g_faded_alpha[MAX_FADED];
static int g_nfaded;

static BOOL CALLBACK fade_out_proc(HWND h, LPARAM lp)
{
    char cls[64];
    LONG ex;
    if (g_nfaded >= MAX_FADED || !IsWindowVisible(h)) return TRUE;
    if (!GetClassNameA(h, cls, sizeof(cls))) return TRUE;
    if (lstrcmpA(cls, "Armada") && !is_tracked(h)) return TRUE;
    ex = GetWindowLongA(h, GWL_EXSTYLE);
    if (!(ex & WS_EX_LAYERED)) SetWindowLongA(h, GWL_EXSTYLE, ex | WS_EX_LAYERED);
    SetLayeredWindowAttributes(h, 0, 0, LWA_ALPHA);
    g_faded[g_nfaded] = h;
    g_faded_alpha[g_nfaded] = lstrcmpA(cls, "Armada") ? g_alpha : 255;
    g_nfaded++;
    return TRUE;
}

static void fade_out(void)
{
    g_nfaded = 0;
    EnumThreadWindows(GetCurrentThreadId(), fade_out_proc, 0);
}

static void fade_in(void)
{
    for (int i = 0; i < g_nfaded; i++)
        if (IsWindow(g_faded[i]))
            SetLayeredWindowAttributes(g_faded[i], 0, g_faded_alpha[i], LWA_ALPHA);
    g_nfaded = 0;
}

/* Returns TRUE if the message must be hidden from the procs behind us. */
/* TRUE if h is one of our own windows (e.g. a menu dialog) */
static BOOL own_window(HWND h)
{
    DWORD pid = 0;
    if (!h) return FALSE;
    GetWindowThreadProcessId(h, &pid);
    return pid == GetCurrentProcessId();
}

static BOOL swallow(UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_ACTIVATEAPP:
        if (!wp) { g_hid_deactivate = TRUE; fade_out(); return TRUE; }
        if (g_hid_deactivate) { g_hid_deactivate = FALSE; fade_in(); return TRUE; }
        break;
    case WM_ACTIVATE:
        /* hide only deactivation in favour of another app; switching between
           the game window and its own menu dialogs must reach the game */
        if (LOWORD(wp) == WA_INACTIVE && !own_window((HWND)lp)) return TRUE;
        break;
    }
    return FALSE;
}

/* Several wrapper slots, each with its own "previous" window procedure, so we
   can put ourselves on top again if wined3d or the GOG wrapper subclass the
   window after us, without ever creating a loop in the chain. */
#define NSLOTS 8
static WNDPROC g_prev[NSLOTS];
#define SLOT(n) \
static LRESULT CALLBACK keep_active_proc##n(HWND h, UINT m, WPARAM w, LPARAM l) \
{ \
    if (swallow(m, w, l)) return 0; \
    return CallWindowProcA(g_prev[n], h, m, w, l); \
}
SLOT(0) SLOT(1) SLOT(2) SLOT(3) SLOT(4) SLOT(5) SLOT(6) SLOT(7)
static WNDPROC g_slots[NSLOTS] = {
    keep_active_proc0, keep_active_proc1, keep_active_proc2, keep_active_proc3,
    keep_active_proc4, keep_active_proc5, keep_active_proc6, keep_active_proc7 };
static int g_used;
static HWND g_game;

static void keep_game_active(void)
{
    HWND h = FindWindowA("Armada", NULL);
    DWORD pid;
    WNDPROC cur;
    int i;

    if (!h) return;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return;
    if (h != g_game) { g_game = h; g_used = 0; }   /* new game window */
    cur = (WNDPROC)GetWindowLongA(h, GWL_WNDPROC);
    for (i = 0; i < g_used; i++)
        if (cur == g_slots[i]) return;             /* we are on top */
    if (g_used >= NSLOTS) return;
    g_prev[g_used] = cur;
    SetWindowLongA(h, GWL_WNDPROC, (LONG)g_slots[g_used]);
    g_used++;
}

/*
 * Overlapping menus: GOG's wrapper copies everything the game draws into one
 * picture, without regard to which window is in front. When a menu opens a
 * sub-menu, the menu below stays open (disabled) behind it. If it repaints
 * itself after the sub-menu was drawn (e.g. its pressed button), its buttons
 * end up drawn over the sub-menu - on real Windows they would be hidden.
 *
 * A message hook on the game's thread watches WM_PAINT. When a covered
 * (disabled) menu or one of its buttons paints after the front menu has
 * painted, the front menu is redrawn once, shortly afterwards. Normal menu
 * switches cause no extra redraw (redrawing makes the menu flicker).
 */
static HINSTANCE g_inst;
static HHOOK g_hook;
static DWORD g_hook_tid;
static volatile HWND g_front_painted;  /* front menu that has painted */
static volatile HWND g_dirty_front;    /* front menu to redraw */
static volatile DWORD g_dirty_time;

#ifdef ARMFIX_DIAG
/* ---- diagnostic build only (build.sh diag): writes armfix_log.txt -------- */
#include <stdio.h>
static CRITICAL_SECTION g_log_cs;
static FILE *g_log;
static void diag(const char *fmt, ...)
{
    va_list ap;
    if (!g_log) return;
    EnterCriticalSection(&g_log_cs);
    fprintf(g_log, "%8lu ", GetTickCount());
    va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
    fputc('\n', g_log); fflush(g_log);
    LeaveCriticalSection(&g_log_cs);
}
void armfix_diag_line(const char *s) { diag("%s", s); }
static void diag_open(void)
{
    char path[MAX_PATH], *s;
    GetModuleFileNameA(NULL, path, MAX_PATH);
    if ((s = strrchr(path, '\\'))) s[1] = 0;
    lstrcatA(path, "armfix_log.txt");
    InitializeCriticalSection(&g_log_cs);
    g_log = fopen(path, "a");
}
static void diag_win(const char *tag, HWND h, int depth)
{
    char cls[64] = "", title[64] = "";
    RECT r = {0}, c = {0};
    BYTE a = 0; DWORD fl = 0; COLORREF key = 0;
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    int rt = GetWindowRgn(h, rgn);
    DeleteObject(rgn);
    GetClassNameA(h, cls, sizeof(cls));
    GetWindowTextA(h, title, sizeof(title));
    GetWindowRect(h, &r); GetClientRect(h, &c);
    GetLayeredWindowAttributes(h, &key, &a, &fl);
    diag("%s%*s%p cls=%s id=%ld title='%s' st=%08lx ex=%08lx win=%ld,%ld-%ld,%ld cl=%ldx%ld vis=%d en=%d own=%p par=%p lwa=%lx/%u rgn=%d trk=%d",
         tag, depth * 2, "", h, cls, (long)GetWindowLongA(h, GWL_ID), title,
         GetWindowLongA(h, GWL_STYLE), GetWindowLongA(h, GWL_EXSTYLE),
         r.left, r.top, r.right, r.bottom, c.right, c.bottom,
         IsWindowVisible(h), IsWindowEnabled(h), GetWindow(h, GW_OWNER),
         GetParent(h), fl, a, rt, is_tracked(h));
}
static BOOL CALLBACK diag_child_proc(HWND h, LPARAM lp)
{
    int depth = 1;
    for (HWND p = GetParent(h); p && p != (HWND)lp; p = GetParent(p)) depth++;
    diag_win("    ", h, depth);
    return TRUE;
}
static BOOL CALLBACK diag_top_proc(HWND h, LPARAM lp)
{
    DWORD pid;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    diag_win("  ", h, 0);
    if (IsWindowVisible(h)) EnumChildWindows(h, diag_child_proc, (LPARAM)h);
    return TRUE;
}
/* checksum of the visible top-level windows; dump all windows when it changes */
static DWORD g_diag_sig;
static BOOL CALLBACK diag_sig_proc(HWND h, LPARAM lp)
{
    DWORD pid, *sig = (DWORD *)lp;
    RECT r;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
    GetWindowRect(h, &r);
    *sig = *sig * 31 + (DWORD)(UINT_PTR)h + GetWindowLongA(h, GWL_STYLE) * 7
           + GetWindowLongA(h, GWL_EXSTYLE) * 13 + r.left + r.top * 3 + r.right * 5 + r.bottom * 11
           + IsWindowEnabled(h);
    return TRUE;
}
static void diag_windows(void)
{
    DWORD sig = 1;
    EnumWindows(diag_sig_proc, (LPARAM)&sig);
    if (sig == g_diag_sig) return;
    g_diag_sig = sig;
    diag("windows (front to back):");
    EnumWindows(diag_top_proc, 0);
}
static void diag_msg(const MSG *m)
{
    static DWORD last_move;
    const char *n = NULL;
    switch (m->message)
    {
    case WM_MOUSEMOVE: case WM_NCMOUSEMOVE:
        if (GetTickCount() - last_move < 500) return;
        last_move = GetTickCount();
        n = m->message == WM_MOUSEMOVE ? "WM_MOUSEMOVE" : "WM_NCMOUSEMOVE"; break;
    case WM_LBUTTONDOWN: n = "WM_LBUTTONDOWN"; break;
    case WM_LBUTTONUP: n = "WM_LBUTTONUP"; break;
    case WM_NCLBUTTONDOWN: n = "WM_NCLBUTTONDOWN"; break;
    case WM_RBUTTONDOWN: n = "WM_RBUTTONDOWN"; break;
    default: return;
    }
    {
        char cls[64] = "";
        HWND root = GetAncestor(m->hwnd, GA_ROOT);
        GetClassNameA(m->hwnd, cls, sizeof(cls));
        diag("msg %s hwnd=%p (%s id=%ld) root=%p pt=%ld,%ld lp=%d,%d",
             n, m->hwnd, cls, (long)GetWindowLongA(m->hwnd, GWL_ID), root,
             m->pt.x, m->pt.y, (short)LOWORD(m->lParam), (short)HIWORD(m->lParam));
    }
}
/* Wrap the game's dialog procedure of every shell dialog: logs the mouse
   messages exactly as the game sees them (after GOG's wrapper has translated
   them) and what the game returns. The mission selection popup is
   DialogBoxParamA(template 292, DlgProc 0x547020). */
#define MAX_DLGHOOK 64
static volatile HWND g_dh_wnd[MAX_DLGHOOK];
static volatile DLGPROC g_dh_proc[MAX_DLGHOOK];
static INT_PTR CALLBACK diag_dlgproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    DLGPROC orig = NULL;
    INT_PTR r;
    static DWORD last_move;
    const char *n = NULL;
    for (int i = 0; i < MAX_DLGHOOK; i++)
        if (g_dh_wnd[i] == h) { orig = g_dh_proc[i]; break; }
    if (!orig) return FALSE;
    switch (m)
    {
    case WM_MOUSEMOVE:
        if (GetTickCount() - last_move < 500) break;
        last_move = GetTickCount();
        n = "WM_MOUSEMOVE"; break;
    case WM_LBUTTONDOWN: n = "WM_LBUTTONDOWN"; break;
    case WM_LBUTTONUP: n = "WM_LBUTTONUP"; break;
    case WM_LBUTTONDBLCLK: n = "WM_LBUTTONDBLCLK"; break;
    case WM_COMMAND: n = "WM_COMMAND"; break;
    case WM_PAINT: n = "WM_PAINT"; break;
    case WM_ENABLE: n = "WM_ENABLE"; break;
    case WM_ACTIVATE: n = "WM_ACTIVATE"; break;
    case WM_CAPTURECHANGED: n = "WM_CAPTURECHANGED"; break;
    case WM_CANCELMODE: n = "WM_CANCELMODE"; break;
    }
    r = orig(h, m, w, l);
    if (n)
        diag("dlgproc %p(%p) %s w=%lx l=%d,%d -> %ld", h, orig, n, (long)w,
             (short)LOWORD(l), (short)HIWORD(l), (long)r);
    return r;
}
static void diag_hook_dlgproc(HWND h)
{
    DLGPROC p = (DLGPROC)GetWindowLongA(h, DWL_DLGPROC);
    int i, free_slot = -1;
    if (!p || p == diag_dlgproc) return;
    for (i = 0; i < MAX_DLGHOOK; i++)
    {
        if (g_dh_wnd[i] == h || (free_slot < 0 && (!g_dh_wnd[i] || !IsWindow(g_dh_wnd[i]))))
            free_slot = i;
        if (g_dh_wnd[i] == h) break;
    }
    if (free_slot < 0) return;
    g_dh_wnd[free_slot] = NULL;
    g_dh_proc[free_slot] = p;
    g_dh_wnd[free_slot] = h;
    SetWindowLongA(h, DWL_DLGPROC, (LONG)diag_dlgproc);
    diag("hooked dlgproc %p = %p wndproc=%p", h, p, (void *)GetWindowLongA(h, GWL_WNDPROC));
}
#else
#define diag_open() ((void)0)
#define diag_windows() ((void)0)
#define diag_msg(m) ((void)0)
#endif

static HWND g_find_front;
static BOOL CALLBACK find_front_proc(HWND h, LPARAM lp)
{
    if (IsWindowEnabled(h) && is_shell_dialog(h)) { g_find_front = h; return FALSE; }
    return TRUE;
}

/* the enabled (front) shell menu of this thread, if any */
static HWND front_menu(void)
{
    g_find_front = NULL;
    EnumThreadWindows(GetCurrentThreadId(), find_front_proc, 0);
    return g_find_front;
}

static LRESULT CALLBACK getmsg_proc(int code, WPARAM wp, LPARAM lp)
{
    MSG *m = (MSG *)lp;
    if (code == HC_ACTION && wp == PM_REMOVE) diag_msg(m);
    if (code == HC_ACTION && wp == PM_REMOVE && m->message == WM_PAINT && m->hwnd)
    {
        HWND root = GetAncestor(m->hwnd, GA_ROOT);
        if (root && is_shell_dialog(root))
        {
            HWND front = front_menu();
            if (root == front)
                g_front_painted = front;
            else if (front && front == g_front_painted && !IsWindowEnabled(root))
            {
                g_dirty_front = front;      /* covered menu painted over it */
                g_dirty_time = GetTickCount();
            }
        }
    }
    return CallNextHookEx(g_hook, code, wp, lp);
}

static void install_paint_hook(void)
{
    DWORD tid;
    if (!g_game) return;
    tid = GetWindowThreadProcessId(g_game, NULL);
    if (!tid || tid == g_hook_tid) return;
    if (g_hook) UnhookWindowsHookEx(g_hook);
    g_hook = SetWindowsHookExA(WH_GETMESSAGE, getmsg_proc, g_inst, tid);
    g_hook_tid = g_hook ? tid : 0;
}

/* Mouse redirect. Under the Mac driver a nested menu (the campaign mission
   list) ends up behind its disabled owner, or behind the disabled game
   window, in both the Cocoa and the Win32 window order, and nothing keeps
   it in front. Every click on it is then hit-tested to a disabled window and
   dropped with a beep. A low-level mouse hook sees each event before the hit
   test: if the point lies inside the enabled shell menu but the window under
   it is a disabled one, post the event to the menu in its client coordinates
   and swallow the original. */
static BOOL g_lbutton, g_rbutton;

static LRESULT CALLBACK mouse_ll_proc(int code, WPARAM wp, LPARAM lp)
{
    MSLLHOOKSTRUCT *m = (MSLLHOOKSTRUCT *)lp;
    HWND hit, menu;
    RECT rc;
    POINT pt;
    WPARAM keys;
    DWORD pid;

    if (code != HC_ACTION) return CallNextHookEx(NULL, code, wp, lp);
    switch (wp)
    {
    case WM_LBUTTONDOWN: g_lbutton = TRUE; break;
    case WM_LBUTTONUP: g_lbutton = FALSE; break;
    case WM_RBUTTONDOWN: g_rbutton = TRUE; break;
    case WM_RBUTTONUP: g_rbutton = FALSE; break;
    case WM_MOUSEMOVE: break;
    default: return CallNextHookEx(NULL, code, wp, lp);
    }

    hit = WindowFromPoint(m->pt);
    if (!hit || IsWindowEnabled(hit)) return CallNextHookEx(NULL, code, wp, lp);
    GetWindowThreadProcessId(hit, &pid);
    if (pid != GetCurrentProcessId()) return CallNextHookEx(NULL, code, wp, lp);

    g_find_front = NULL;
    EnumWindows(find_front_proc, 0);
    menu = g_find_front;
    if (!menu || !GetWindowRect(menu, &rc) || !PtInRect(&rc, m->pt))
        return CallNextHookEx(NULL, code, wp, lp);

    pt = m->pt;
    ScreenToClient(menu, &pt);
    keys = (g_lbutton ? MK_LBUTTON : 0) | (g_rbutton ? MK_RBUTTON : 0);
    if (wp != WM_MOUSEMOVE)
        diag("redirect %s pt=%ld,%ld from %p to %p",
             wp == WM_LBUTTONDOWN ? "ldown" : wp == WM_LBUTTONUP ? "lup" : "rbutton",
             m->pt.x, m->pt.y, hit, menu);
    PostMessageA(menu, (UINT)wp, keys, MAKELPARAM(pt.x, pt.y));
    return 1;
}

static DWORD WINAPI mouse_thread(LPVOID p)
{
    MSG msg;
    HHOOK h = SetWindowsHookExA(WH_MOUSE_LL, mouse_ll_proc, g_inst, 0);
    diag("mouse hook %p", h);
    if (!h) return 0;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) DispatchMessageA(&msg);
    return 0;
}

/* A nested menu (e.g. the campaign mission list, a small dialog owned by the
   full-screen campaign menu) ends up behind its disabled owner in the Mac
   driver's (Cocoa) window order. Raising it with SetWindowPos does not
   stick, and an empty window region does not help either: Cocoa still
   delivers the clicks to the owner, which the Mac driver drops because the
   window is disabled. Mouse moves still arrive, so the game looks alive but
   the menu cannot be clicked and the game is stuck.
   So while a shell dialog is disabled (a menu it opened is in front), hide
   it; show and repaint it again when it is enabled. */
#define MAX_HIDDEN 16
static HWND g_hidden[MAX_HIDDEN];
static int g_nhidden;

static BOOL CALLBACK hide_proc(HWND h, LPARAM lp)
{
    if (!is_shell_dialog(h) || IsWindowEnabled(h)) return TRUE;
    if (g_nhidden >= MAX_HIDDEN) return TRUE;
    diag("hide %p (disabled)", h);
    g_hidden[g_nhidden++] = h;
    ShowWindow(h, SW_HIDE);
    return TRUE;
}

static void fix_covered_menus(void)
{
    int j = 0;
    for (int i = 0; i < g_nhidden; i++)
    {
        HWND h = g_hidden[i];
        if (!IsWindow(h)) continue;
        if (IsWindowEnabled(h))
        {
            diag("show %p (enabled)", h);
            ShowWindow(h, SW_SHOWNA);
            fix_dialog(h);
            continue;
        }
        g_hidden[j++] = h;
    }
    g_nhidden = j;
    /* the worker is not the game thread: search all top-level windows */
    g_find_front = NULL;
    EnumWindows(find_front_proc, 0);
    if (g_find_front) EnumWindows(hide_proc, 0);
}

/* redraw the front menu once the covered menu has finished painting */
static void repaint_front(void)
{
    HWND h = g_dirty_front;
    if (!h || GetTickCount() - g_dirty_time < 100) return;
    g_dirty_front = NULL;
    if (IsWindow(h) && IsWindowVisible(h))
        RedrawWindow(h, NULL, NULL, RDW_INVALIDATE | RDW_NOERASE);
}

/* In-mission mouse (Armada.exe 0x477430): each poll the game reads
   GetCursorPos, takes the offset from the window centre divided by the
   window size as the movement, and warps the pointer back to the centre
   with SetCursorPos. Two problems on a modern screen:
   - speed: the movement is relative to the window size, so at 1920x1080 the
     cursor is three times slower than at 640x480 the game was tuned for;
   - stutter: a warp on every poll; macOS/Wine drop or delay pointer motion
     around warps.
   Hook both for the exe only. GetCursorPos reports the centre plus the
   pointer's movement since the last poll, scaled by width/640 (times
   armfix.txt "mouse=<percent>"); SetCursorPos really warps only when the
   pointer has drifted far from the centre. */
static BOOL (WINAPI *real_GetCursorPos)(POINT *);
static BOOL (WINAPI *real_SetCursorPos)(int, int);
static POINT g_mc;            /* centre the game last warped to */
static POINT g_mlast;         /* real pointer at the last poll */
static int g_mhave;
static double g_mrx, g_mry;   /* fractional remainders */
static DWORD g_mwarp_t, g_mpoll_t;
static int g_mhooks;
static volatile LONG g_mpolls, g_mwarps, g_mraw, g_mpump, g_mchg;
static volatile LONGLONG g_mother;
static double g_mk;

/* the game's width: it warps to the centre of its (wrapper-scaled) window */
static double mouse_scale(void)
{
    double k = 1.0;
    if (g_mc.x * 2 >= 640) k = g_mc.x * 2 / 640.0;
    return k * g_mouse_pct / 100.0;
}

#define MSMOOTH 1.0
static int g_mpending;          /* warp issued, not yet seen in readings */
#ifdef ARMFIX_DIAG
/* trace: real pointer, value returned, drawn cursor (device object +4/+8) */
#define MTR 600
static struct { DWORD t; short rx, ry, px, py, cx, cy; char w; } g_mtr[MTR];
static volatile LONG g_mtrn;
static DWORD *g_dev;
static void find_dev(void)
{
    MEMORY_BASIC_INFORMATION mi;
    BYTE *q = (BYTE *)0x10000;
    while (!g_dev && VirtualQuery(q, &mi, sizeof mi) && (ULONG_PTR)q < 0x7fff0000)
    {
        if (mi.State == MEM_COMMIT && mi.Protect == PAGE_READWRITE && mi.Type == MEM_PRIVATE)
        {
            DWORD *d = mi.BaseAddress, *e = (DWORD *)((BYTE *)mi.BaseAddress + mi.RegionSize);
            for (; d < e; d++) if (*d == 0x5d3d8c) { g_dev = d; break; }
        }
        q = (BYTE *)mi.BaseAddress + mi.RegionSize;
    }
}
static void mtr_dump(void)
{
    static int done;
    LONG n = g_mtrn, i;
    if (n < MTR || done) return;
    done = 1;
    for (i = 0; i < MTR; i++)
        diag("mtr %lu real %d,%d ret %d,%d drawn %d,%d%s", g_mtr[i].t, g_mtr[i].rx, g_mtr[i].ry,
             g_mtr[i].px, g_mtr[i].py, g_mtr[i].cx, g_mtr[i].cy, g_mtr[i].w ? " WARP" : "");
}
#endif
static POINT g_mwarp_to;

static BOOL WINAPI hk_GetCursorPos(POINT *p)
{
    POINT r;
    double k, dx, dy;
    if (!real_GetCursorPos(&r)) return FALSE;
    g_mraw++;
    if (!g_mhave) { *p = r; return TRUE; }
    /* first poll after a pause (menu, loading): start from here */
    if (GetTickCount() - g_mpoll_t > 500) { g_mlast = r; g_mrx = g_mry = 0; g_mpending = 0; }
    g_mpoll_t = GetTickCount();
    if (g_mpending)
    {
        /* macOS applies a warp late: readings still show the old position
           for a while. A reading closer to the warp target than to the last
           position is the first one after the warp: measure from the target. */
        long dw = labs(r.x - g_mwarp_to.x) + labs(r.y - g_mwarp_to.y);
        long dl = labs(r.x - g_mlast.x) + labs(r.y - g_mlast.y);
        if (dw < dl) { g_mlast = g_mwarp_to; g_mpending = 0; }
        else if (GetTickCount() - g_mwarp_t > 500) g_mpending = 0;   /* warp lost */
    }
    dx = r.x - g_mlast.x; dy = r.y - g_mlast.y;
    if (dx || dy) g_mchg++;
    g_mlast = r;
    k = g_mk = mouse_scale();
    g_mpolls++;
    /* g_mrx/g_mry: scaled movement not yet handed to the game. The game
       drops a whole poll whose point lies outside its window (|d| > centre),
       and the real pointer only moves every ~100 ms under Wine, so hand the
       backlog out over a few polls, clamped well inside the window. */
    g_mrx += dx * k; g_mry += dy * k;
    {
        double ox = g_mrx * MSMOOTH, oy = g_mry * MSMOOTH, lx = g_mc.x * 0.6, ly = g_mc.y * 0.6;
        if (fabs(g_mrx) < 2) ox = g_mrx;
        if (fabs(g_mry) < 2) oy = g_mry;
        if (ox > lx) ox = lx; else if (ox < -lx) ox = -lx;
        if (oy > ly) oy = ly; else if (oy < -ly) oy = -ly;
        p->x = g_mc.x + (LONG)ox; p->y = g_mc.y + (LONG)oy;
        g_mrx -= (LONG)ox; g_mry -= (LONG)oy;
    }
#ifdef ARMFIX_DIAG
    if (g_dev && g_mtrn < MTR)
    {
        LONG i = g_mtrn++;
        g_mtr[i].t = GetTickCount(); g_mtr[i].rx = r.x; g_mtr[i].ry = r.y; g_mtr[i].px = p->x; g_mtr[i].py = p->y;
        g_mtr[i].cx = g_dev[1]; g_mtr[i].cy = g_dev[2]; g_mtr[i].w = g_mpending;
    }
#endif
    return TRUE;
}

static BOOL WINAPI hk_SetCursorPos(int x, int y)
{
    BOOL ok = TRUE;
    int leash = y * 3 / 4;   /* 3/8 of the game's height (y is its centre) */
    g_mc.x = x; g_mc.y = y;
    if (leash < 100) leash = 100;
    if (!g_mhave || (!g_mpending &&
        (abs(g_mlast.x - x) > leash || abs(g_mlast.y - y) > leash)))
    {
        ok = real_SetCursorPos(x, y);
        g_mwarps++;
        g_mwarp_to.x = x; g_mwarp_to.y = y;
        g_mwarp_t = GetTickCount();
        g_mpending = g_mhave;
        if (!g_mhave) g_mlast = g_mwarp_to;   /* else keep: readings may predate the warp */
        g_mhave = 1;
    }
    return ok;
}

/* GOG's ddraw.dll replaces the exe's user32 cursor imports with its own
   (screen <-> game coordinates) after we load, so hook the IAT slot by name
   and chain to whatever it holds; re-checked by the worker. */
static void hook_exe_import(const char *dll, const char *fn, void *hook, void **orig)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dd->VirtualAddress);
    if (!dd->VirtualAddress) return;
    for (; d->Name; d++)
    {
        IMAGE_THUNK_DATA *t = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        IMAGE_THUNK_DATA *n = (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        if (lstrcmpiA((char *)base + d->Name, dll) || !d->OriginalFirstThunk) continue;
        for (; n->u1.AddressOfData; n++, t++)
        {
            IMAGE_IMPORT_BY_NAME *ibn;
            if (IMAGE_SNAP_BY_ORDINAL(n->u1.Ordinal)) continue;
            ibn = (IMAGE_IMPORT_BY_NAME *)(base + n->u1.AddressOfData);
            if (strcmp((char *)ibn->Name, fn)) continue;
            if ((void *)t->u1.Function != hook)
            {
                DWORD old;
                VirtualProtect(&t->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
                *orig = (void *)t->u1.Function;
                t->u1.Function = (ULONG_PTR)hook;
                VirtualProtect(&t->u1.Function, sizeof(void *), old, &old);
                g_mhooks++;
                diag("hooked %s!%s, chained to %p", dll, fn, *orig);
            }
        }
    }
}


/* Under Wine's Mac driver, macOS pointer events become Wine's cursor
   position only when the game window's thread checks its queue, which the
   game does about 10 times a second: the cursor moves in ~100 ms steps. The
   window thread spends that time in waits; split them into short slices
   and let the driver process its events in between (GetQueueStatus does
   that without dispatching any message). */
static DWORD g_wtid;
static volatile LONG g_wslices, g_wcalls;
static DWORD (WINAPI *real_WFSO)(HANDLE, DWORD);
static DWORD (WINAPI *real_WFMO)(DWORD, const HANDLE *, BOOL, DWORD);
static void (WINAPI *real_Sleep)(DWORD);
#define WSLICE 4
static int on_wthread(void)
{
    static DWORD tried;
    if (!g_wtid && GetTickCount() - tried > 200)
    {
        HWND h = FindWindowA("Armada", NULL);
        tried = GetTickCount();
        if (h) g_wtid = GetWindowThreadProcessId(h, NULL);
    }
    return g_wtid == GetCurrentThreadId();
}
static volatile LONG g_pk_n, g_pk_gap50, g_pk_max, g_wpumps;
static DWORD g_pk_t, g_pump_t;
/* let Wine's Mac driver turn queued macOS events (pointer motion) into
   input on the window thread, at most every 4 ms */
static void wpump(void)
{
    DWORD now = GetTickCount();
    if (now - g_pump_t < WSLICE) return;
    g_pump_t = now;
    GetQueueStatus(QS_ALLINPUT);
    g_wpumps++;
}
/* After the window thread stalls for a second or so, macOS shows its own
   pointer again while Wine still believes it is hidden (the game draws its
   own cursor); only a focus change used to fix that. Wine's Mac driver
   ignores a repeated "no cursor", and wineserver merges queued cursor
   changes, so a show-and-hide in one go never reaches the driver. Instead
   show a fully transparent cursor for one frame (phase 1), then restore the
   game's hidden state on the next frame (phase 2): the driver unhides and
   hides again, so macOS really hides its pointer. Done after a stall and
   every couple of seconds, only while the pointer is meant to be hidden. */
static volatile LONG g_rehides;
static HCURSOR g_tcur, g_rh_prev;
static int g_rh_phase, g_rh_n;
static DWORD g_rh_t;
static void rehide_cursor(DWORD now, int stalled)
{
    if (g_rh_phase)
    {
        if (now - g_rh_t < 40) return;
        while (g_rh_n-- > 0) ShowCursor(FALSE);
        if (GetCursor() == g_tcur) SetCursor(g_rh_prev);
        g_rh_phase = 0;
        g_rh_t = now;
        return;
    }
    if (!stalled && now - g_rh_t < 2000) return;
    {
        CURSORINFO ci;
        HWND fg = GetForegroundWindow();
        ci.cbSize = sizeof ci;
        if (!fg || GetWindowThreadProcessId(fg, NULL) != GetCurrentThreadId()) return;
        if (!GetCursorInfo(&ci) || ((ci.flags & CURSOR_SHOWING) && ci.hCursor)) return;
    }
    if (!g_tcur)
    {
        BYTE andm[128], xorm[128];
        memset(andm, 0xff, sizeof andm);
        memset(xorm, 0, sizeof xorm);
        if (!(g_tcur = CreateCursor(GetModuleHandleA(NULL), 0, 0, 32, 32, andm, xorm))) return;
    }
    g_rh_prev = SetCursor(g_tcur);
    g_rh_n = 0;
    while (ShowCursor(TRUE) < 0 && g_rh_n < 50) g_rh_n++;
    g_rh_n++;
    g_rh_phase = 1;
    g_rh_t = now;
    g_rehides++;
}
static void pk_note(void)
{
    DWORD now = GetTickCount(), gap = now - g_pk_t;
    g_pump_t = now;
    if (g_pk_t) { if (gap > 50) g_pk_gap50++; if ((LONG)gap > g_pk_max) g_pk_max = gap; }
    g_pk_t = now; g_pk_n++;
    rehide_cursor(now, gap > 400 && gap < 600000);
}
/* the render (window) thread checks its queue once per frame (~17-20 Hz in
   missions); pump from time queries it makes during the frame as well */
static volatile LONG g_tq_tick, g_tq_qpc;
static void wheel_tick(void);
static DWORD (WINAPI *real_GetTickCount)(void);
static BOOL (WINAPI *real_QPC)(LARGE_INTEGER *);
static DWORD WINAPI hk_GetTickCount(void)
{ if (on_wthread()) { g_tq_tick++; wpump(); wheel_tick(); } return real_GetTickCount(); }
static BOOL WINAPI hk_QPC(LARGE_INTEGER *c)
{ if (on_wthread()) { g_tq_qpc++; wpump(); } return real_QPC(c); }
static BOOL (WINAPI *real_PeekMessageA)(MSG *, HWND, UINT, UINT, UINT);
static BOOL (WINAPI *real_GetMessageA)(MSG *, HWND, UINT, UINT);
/* Mouse wheel zoom: the game has no wheel input, but zooms while numeric
   keypad + or - is held (zoom_factor_plus/minus in Input.map). Each wheel
   notch holds the matching key for g_wheel_ms ms: post WM_KEYDOWN now and
   WM_KEYUP once the hold runs out. g_wheel_ms 0 turns this off; a negative
   value reverses the direction. */
LONG g_wheel_ms = 150;
static UINT g_wvk;
static HWND g_whwnd;
static DWORD g_wuntil;
static void wheel_key(UINT vk, int up)
{
    LPARAM sc = vk == VK_ADD ? 0x4e : 0x4a;
    PostMessageA(g_whwnd, up ? WM_KEYUP : WM_KEYDOWN, vk, 1 | (sc << 16) | (up ? 0xC0000000 : 0));
}
static void wheel_tick(void)
{
    if (g_wvk && (LONG)(GetTickCount() - g_wuntil) >= 0) { wheel_key(g_wvk, 1); g_wvk = 0; }
}
static void wheel_msg(MSG *m)
{
    LONG d = (short)HIWORD(m->wParam), ms = g_wheel_ms, add;
    DWORD now = GetTickCount();
    UINT vk;
    m->message = WM_NULL;
    if (!ms || !d) return;
    if (ms < 0) { ms = -ms; d = -d; }
    vk = d > 0 ? VK_ADD : VK_SUBTRACT;
    add = (d < 0 ? -d : d) * ms / WHEEL_DELTA;
    if (add < 15) add = 15;     /* trackpads send small deltas */
    if (g_wvk && g_wvk != vk) { wheel_key(g_wvk, 1); g_wvk = 0; }
    g_whwnd = m->hwnd ? m->hwnd : FindWindowA("Armada", NULL);
    if (!g_wvk) { g_wvk = vk; g_wuntil = now; wheel_key(vk, 0); }
    if ((LONG)(g_wuntil - now) < 0) g_wuntil = now;
    g_wuntil += add;
    if (g_wuntil - now > 1000) g_wuntil = now + 1000;
}
static BOOL WINAPI hk_PeekMessageA(MSG *m, HWND h, UINT a, UINT b, UINT f)
{
    BOOL r;
    if (on_wthread()) { pk_note(); wheel_tick(); }
    r = real_PeekMessageA(m, h, a, b, f);
    if (r && m->message == WM_MOUSEWHEEL && (f & PM_REMOVE)) wheel_msg(m);
    return r;
}
static BOOL WINAPI hk_GetMessageA(MSG *m, HWND h, UINT a, UINT b)
{
    BOOL r;
    if (on_wthread()) { pk_note(); wheel_tick(); }
    r = real_GetMessageA(m, h, a, b);
    if (r > 0 && m->message == WM_MOUSEWHEEL) wheel_msg(m);
    return r;
}

/* where does the window thread wait, and for how long (per caller) */
#define WT 16
static struct { DWORD ret, n, ms, max; } g_wt[WT];
static void wt_note(DWORD ret, DWORD ms)
{
    int i;
    for (i = 0; i < WT && g_wt[i].ret && g_wt[i].ret != ret; i++);
    if (i == WT) return;
    g_wt[i].ret = ret; g_wt[i].n++; g_wt[i].ms += ms; if (ms > g_wt[i].max) g_wt[i].max = ms;
}
static void wt_dump(void)
{
    int i;
    for (i = 0; i < WT && g_wt[i].ret; i++)
    {
        if (g_wt[i].n) diag("  wait from %08lx: %lu calls %lu ms max %lu", g_wt[i].ret, g_wt[i].n, g_wt[i].ms, g_wt[i].max);
        g_wt[i].n = g_wt[i].ms = g_wt[i].max = 0;
    }
}
static DWORD hk_WFSO_in(HANDLE h, DWORD t)
{
    DWORD start, r;
    if (!on_wthread()) return real_WFSO(h, t);
    wpump();
    if (t <= WSLICE) return real_WFSO(h, t);
    g_wcalls++;
    start = GetTickCount();
    for (;;)
    {
        DWORD el = GetTickCount() - start, s = WSLICE;
        if (t != INFINITE) { if (el >= t) s = 0; else if (t - el < s) s = t - el; }
        r = real_WFSO(h, s);
        if (r != WAIT_TIMEOUT || (t != INFINITE && GetTickCount() - start >= t)) return r;
        GetQueueStatus(QS_ALLINPUT);
        g_wslices++;
    }
}
static DWORD hk_WFMO_in(DWORD n, const HANDLE *hs, BOOL all, DWORD t)
{
    DWORD start, r;
    if (!on_wthread()) return real_WFMO(n, hs, all, t);
    wpump();
    if (t <= WSLICE) return real_WFMO(n, hs, all, t);
    g_wcalls++;
    start = GetTickCount();
    for (;;)
    {
        DWORD el = GetTickCount() - start, s = WSLICE;
        if (t != INFINITE) { if (el >= t) s = 0; else if (t - el < s) s = t - el; }
        r = real_WFMO(n, hs, all, s);
        if (r != WAIT_TIMEOUT || (t != INFINITE && GetTickCount() - start >= t)) return r;
        GetQueueStatus(QS_ALLINPUT);
        g_wslices++;
    }
}
static void hk_Sleep_in(DWORD t)
{
    DWORD start;
    if (!on_wthread()) { real_Sleep(t); return; }
    wpump();
    if (t <= WSLICE || t == INFINITE) { real_Sleep(t); return; }
    g_wcalls++;
    start = GetTickCount();
    while (GetTickCount() - start < t)
    {
        DWORD el = GetTickCount() - start, s = t - el < WSLICE ? t - el : WSLICE;
        real_Sleep(s);
        GetQueueStatus(QS_ALLINPUT);
        g_wslices++;
    }
}

static DWORD WINAPI hk_WFSO(HANDLE h, DWORD t)
{
    DWORD r, s = GetTickCount(), ra = (DWORD)__builtin_return_address(0);
    r = hk_WFSO_in(h, t);
    if (g_wtid == GetCurrentThreadId()) wt_note(ra, GetTickCount() - s);
    return r;
}
static DWORD WINAPI hk_WFMO(DWORD n, const HANDLE *hs, BOOL all, DWORD t)
{
    DWORD r, s = GetTickCount(), ra = (DWORD)__builtin_return_address(0);
    r = hk_WFMO_in(n, hs, all, t);
    if (g_wtid == GetCurrentThreadId()) wt_note(ra | 0x80000000, GetTickCount() - s);
    return r;
}
static void WINAPI hk_Sleep(DWORD t)
{
    DWORD s = GetTickCount(), ra = (DWORD)__builtin_return_address(0);
    hk_Sleep_in(t);
    if (g_wtid == GetCurrentThreadId()) wt_note(ra | 0x40000000, GetTickCount() - s);
}

#ifdef ARMFIX_DIAG
/* where does the window thread spend its time?  Continuous: every 10 s log
   frames presented, the top exe call sites (EIP in the exe, or the first exe
   return address on the stack) and the top modules the EIP was in. */
static volatile LONG g_frames;
volatile LONG g_prof;
static DWORD WINAPI wsample(LPVOID p)
{
    enum { H = 128, M = 24 };
    static struct { DWORD a, n; } h[H];
    static struct { HMODULE m; DWORD n; } mh[M];
    HANDLE t;
    int j, nh, nm, ns;
    DWORD t0;
    if (!g_wtid || !(t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, g_wtid))) return 0;
    for (;;)
    {
        LONG f0 = g_frames;
        nh = nm = ns = 0; t0 = GetTickCount();
        memset(h, 0, sizeof h); memset(mh, 0, sizeof mh);
        if (!g_prof)
        {
            Sleep(10000);
            diag("prof: off, %ld frames in %lu ms", g_frames - f0, GetTickCount() - t0);
            continue;
        }
        while (GetTickCount() - t0 < 10000)
        {
            /* nothing that can take a lock while the thread is suspended:
               copy context and stack, resume, then look things up */
            static DWORD stk[512];
            static DWORD stop;
            CONTEXT c; DWORD key = 0, n = 0; HMODULE mod = NULL; BOOL ok;
            c.ContextFlags = CONTEXT_CONTROL;
            if (SuspendThread(t) == (DWORD)-1) { CloseHandle(t); return 0; }
            ok = GetThreadContext(t, &c);
            if (ok && stop > c.Esp)
            {
                n = (stop - c.Esp) / 4;
                if (n > 512) n = 512;
                memcpy(stk, (void *)c.Esp, n * 4);
            }
            ResumeThread(t);
            if (!ok) { Sleep(5); continue; }
            if (!stop || c.Esp >= stop)
            {
                MEMORY_BASIC_INFORMATION mbi;
                if (VirtualQuery((void *)c.Esp, &mbi, sizeof mbi)) stop = (DWORD)mbi.BaseAddress + mbi.RegionSize;
                Sleep(5);
                continue;
            }
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)c.Eip, &mod);
            if (c.Eip >= 0x400000 && c.Eip < 0x6e0000) key = c.Eip;
            else for (j = 0; j < (int)n && !key; j++)
                if (stk[j] >= 0x401000 && stk[j] < 0x5d0000) key = stk[j] | 0x80000000;
            ns++;
            for (j = 0; j < nh && h[j].a != key; j++);
            if (j == nh && nh < H) { h[nh].a = key; nh++; }
            if (j < H) h[j].n++;
            for (j = 0; j < nm && mh[j].m != mod; j++);
            if (j == nm && nm < M) { mh[nm].m = mod; nm++; }
            if (j < M) mh[j].n++;
            Sleep(5);
        }
        diag("prof: %d samples, %ld frames in %lu ms", ns, g_frames - f0, GetTickCount() - t0);
        for (j = 0; j < nm; j++)
        {
            char name[MAX_PATH] = "?", *b;
            if (mh[j].m) GetModuleFileNameA(mh[j].m, name, sizeof name);
            b = strrchr(name, '\\');
            if (mh[j].n * 100 >= (DWORD)ns * 2) diag("prof mod %-20s %3lu%%", b ? b + 1 : name, mh[j].n * 100 / ns);
        }
        {
            int k;
            for (k = 0; k < 15; k++)
            {
                int best = -1;
                for (j = 0; j < nh; j++) if (h[j].n && (best < 0 || h[j].n > h[best].n)) best = j;
                if (best < 0 || h[best].n * 100 < (DWORD)ns) break;
                diag("prof site %08lx%s %3lu%%", h[best].a & 0x7fffffff, h[best].a & 0x80000000 ? " (ret)" : " (eip)", h[best].n * 100 / ns);
                h[best].n = 0;
            }
        }
    }
}
#endif

#ifdef ARMFIX_DIAG
/* frame trace: the device's present (vtable slot 0x4c, draws the cursor then
   flips) and cursor-image changes (slot 0x3c) */
#define FTR 900
static struct { DWORD t; short x, y, dx, dy; DWORD img, save, ret; char kind; } g_ftr[FTR];
static volatile LONG g_ftrn;
typedef int (__fastcall *present_fn)(DWORD *, void *);
typedef int (__fastcall *setimg_fn)(DWORD *, void *, DWORD, DWORD);
static present_fn real_present;
static setimg_fn real_setimg;
static void ftr_add(char kind, DWORD *d, DWORD ret)
{
    LONG i = InterlockedIncrement(&g_ftrn) - 1;
    if (i >= FTR) return;
    g_ftr[i].t = GetTickCount(); g_ftr[i].kind = kind;
    g_ftr[i].x = d[1]; g_ftr[i].y = d[2]; g_ftr[i].dx = d[3]; g_ftr[i].dy = d[4];
    g_ftr[i].img = d[0x90 / 4]; g_ftr[i].save = d[0x1fc / 4]; g_ftr[i].ret = ret;
}
static int __fastcall hk_present(DWORD *self, void *edx)
{
    int r = real_present(self, edx);
    InterlockedIncrement(&g_frames);
    if (g_mtrn) ftr_add('P', self, r);
    return r;
}
static int __fastcall hk_setimg(DWORD *self, void *edx, DWORD img, DWORD force)
{
    int r = real_setimg(self, edx, img, force);
    if (g_mtrn) { ftr_add(img ? 'S' : 'H', self, (DWORD)__builtin_return_address(0)); }
    return r;
}
static void hook_vtable(void)
{
    static int done;
    DWORD *vt = (DWORD *)0x5d3d8c, old;
    if (done || vt[0x4c / 4] != 0x581fb0 || vt[0x3c / 4] != 0x5838b0) return;
    done = 1;
    if (!VirtualProtect(vt, 0x50, PAGE_READWRITE, &old)) return;
    real_present = (present_fn)vt[0x4c / 4]; vt[0x4c / 4] = (DWORD)hk_present;
    real_setimg = (setimg_fn)vt[0x3c / 4]; vt[0x3c / 4] = (DWORD)hk_setimg;
    VirtualProtect(vt, 0x50, old, &old);
    diag("vtable hooked");
}
static void ftr_dump(void)
{
    static int done;
    LONG i;
    static DWORD first;
    if (done || !g_ftrn) return;
    if (!first) first = GetTickCount();
    if (g_ftrn < FTR && GetTickCount() - first < 30000) return;
    diag("ftr: %ld entries", g_ftrn);
    if (g_ftrn > FTR) g_ftrn = FTR;
    done = 1;
    for (i = 0; i < g_ftrn; i++)
        diag("ftr %lu %c pos %d,%d last %d,%d img %08lx save %08lx r %08lx", g_ftr[i].t, g_ftr[i].kind,
             g_ftr[i].x, g_ftr[i].y, g_ftr[i].dx, g_ftr[i].dy, g_ftr[i].img, g_ftr[i].save, g_ftr[i].ret);
}
#endif

#ifdef ARMFIX_DIAG
/* which texture pixel formats the ddraw wrapper reports to the game's
   EnumTextureFormats callback (0x583a30), and which ones the game picks:
   slot +0x94 opaque, +0x98 alpha (0xff = none; the game then warns
   "does not support alpha channels" and uses the opaque format) */
static HRESULT (WINAPI *const tf_orig)(DWORD *, BYTE *) = (void *)0x583a30;
static BYTE *volatile g_tf_ctx;
static HRESULT WINAPI tf_cb(DWORD *pf, BYTE *ctx)
{
    g_tf_ctx = ctx;
    diag("texfmt flags %08lx fourcc %08lx bpp %lu masks %08lx %08lx %08lx %08lx",
         pf[1], pf[2], pf[3], pf[4], pf[5], pf[6], pf[7]);
    return tf_orig(pf, ctx);
}
static void tf_install(void)
{
    BYTE *p = (BYTE *)0x583cf9;   /* push 0x583a30 */
    DWORD old;
    if (p[0] != 0x68 || *(DWORD *)(p + 1) != 0x583a30) return;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    *(DWORD *)(p + 1) = (DWORD)tf_cb;
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    /* experiment: in the 16-bit texture mode use the A8888-first alpha list
       (lea ebx,[ebp-0x28] -> lea ebx,[ebp-0x18]) instead of 4444-first */
    p = (BYTE *)0x583af0;
    if (p[0] == 0x8d && p[1] == 0x5d && p[2] == 0xd8 && VirtualProtect(p, 3, PAGE_EXECUTE_READWRITE, &old))
    {
        p[2] = 0xe8;
        VirtualProtect(p, 3, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, 3);
    }
}
/* wireframe portrait: log each part drawn by 0x48fff0(this, idx, sprites[]) */
static volatile LONG g_wf_n;
static void *g_wf_seen[32];
__attribute__((used)) void __cdecl wf_log(BYTE *self, DWORD idx, DWORD *arr)
{
    BYTE *sp;
    float *c;
    int i;
    if (g_wf_n > 300 || IsBadReadPtr(arr, 20)) return;
    {
        /* D3D7 state as left by the previous wireframe part */
        static int nst;
        BYTE *gc = *(BYTE **)0x6d4aa0, *ctx;
        void **dev, **tex = 0;
        if (idx >= 1 && nst < 12 && gc && (ctx = *(BYTE **)(gc + 0xe4 + 4 * *(DWORD *)(gc + 0xd8))) &&
            (dev = *(void ***)(ctx + 0xdc)))
        {
            typedef HRESULT (WINAPI *grs_t)(void *, DWORD, DWORD *);
            typedef HRESULT (WINAPI *gt_t)(void *, DWORD, void ***);
            static const DWORD rs[] = { 0x0f, 0x18, 0x19, 0x1b, 0x13, 0x14, 0x29, 0x1a, 0x0e };
            DWORD v[9] = { 0 }, sd[31] = { 0 }, ck[2] = { 0 };
            HRESULT hc = -1;
            int k;
            nst++;
            for (k = 0; k < 9; k++) ((grs_t)((void **)*dev)[0x54 / 4])(dev, rs[k], &v[k]);
            ((gt_t)((void **)*dev)[0x88 / 4])(dev, 0, &tex);
            if (tex)
            {
                sd[0] = 124;
                ((HRESULT (WINAPI *)(void *, DWORD *))((void **)*tex)[0x58 / 4])(tex, sd);
                hc = ((HRESULT (WINAPI *)(void *, DWORD, DWORD *))((void **)*tex)[0x40 / 4])(tex, 8, ck);
                {
                    static void *tseen[4];
                    int t;
                    for (t = 0; t < 4 && tseen[t] && tseen[t] != tex; t++) ;
                    if (t < 4 && !tseen[t])
                    {
                        DWORD ld[31] = { 124 }, hist[4] = { 0 }, first[4] = { 0 };
                        HRESULT hl;
                        tseen[t] = tex;
                        hl = ((HRESULT (WINAPI *)(void *, RECT *, DWORD *, DWORD, HANDLE))((void **)*tex)[0x64 / 4])(
                            tex, NULL, ld, 0x811 /* READONLY|WAIT|NOSYSLOCK */, NULL);
                        if (hl == 0 && ld[9] && ld[21] == 32)
                        {
                            DWORD y, x, px;
                            for (y = 0; y < ld[2]; y++)
                                for (x = 0; x < ld[3]; x++)
                                {
                                    px = *(DWORD *)((BYTE *)ld[9] + y * ld[4] + x * 4);
                                    k = (px >> 24) == 0 ? 0 : (px >> 24) == 255 ? 3 : (px >> 24) < 0x80 ? 1 : 2;
                                    if (!hist[k]) first[k] = px;
                                    hist[k]++;
                                }
                            ((HRESULT (WINAPI *)(void *, RECT *))((void **)*tex)[0x80 / 4])(tex, NULL);
                        }
                        diag("wftex %p lock %08lx pitch %ld | a0 %lu a<80 %lu a>=80 %lu aFF %lu | eg %08lx %08lx %08lx %08lx",
                             tex, hl, (LONG)ld[4], hist[0], hist[1], hist[2], hist[3], first[0], first[1], first[2], first[3]);
                    }
                }
                ((ULONG (WINAPI *)(void *))((void **)*tex)[2])(tex);
            }
            diag("wfst idx %lu atest %lu aref %lx afunc %lu ablend %lu src %lu dst %lu ckey %lu zw %lu ze %lu | "
                 "tex %p %lux%lu caps %08lx pf fl %08lx bpp %lu m %08lx %08lx %08lx a %08lx | ck hr %08lx %08lx",
                 idx, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], tex, sd[3], sd[2], sd[26],
                 sd[19], sd[21], sd[22], sd[23], sd[24], sd[25], hc, ck[0]);
        }
    }
    sp = (BYTE *)arr[idx];
    for (i = 0; i < 32 && g_wf_seen[i]; i++) if (g_wf_seen[i] == sp) return;
    if (i < 32) g_wf_seen[i] = sp;
    g_wf_n++;
    diag("wf part %lu spr %p rect %ld %ld %ld %ld base %p", idx, sp, *(LONG *)(self + 8), *(LONG *)(self + 12),
         *(LONG *)(self + 16), *(LONG *)(self + 20), *(void **)(self + 4));
    if (sp && !IsBadReadPtr(sp, 0x60))
    {
        DWORD *d = (DWORD *)sp;
        c = (float *)(sp + 0x24);
        diag("wf   spr dw %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx | col %.2f %.2f %.2f %.2f | %08lx %08lx %08lx %08lx %08lx %08lx",
             d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], c[0], c[1], c[2], c[3],
             d[13], d[14], d[15], d[16], d[17], d[18]);
    }
}
__asm__(".text\n"
        "_wf_stub:\n"
        "  pushal\n"
        "  pushl 40(%esp)\n"
        "  pushl 40(%esp)\n"
        "  pushl %ecx\n"
        "  call _wf_log\n"
        "  addl $12, %esp\n"
        "  popal\n"
        "  pushl %ebp\n"
        "  movl %esp, %ebp\n"
        "  subl $0x14, %esp\n"
        "  movl $0x48fff6, %eax\n"
        "  jmp *%eax\n");
extern void wf_stub(void);
static void wf_install(void)
{
    BYTE *p = (BYTE *)0x48fff0;
    DWORD old;
    if (memcmp(p, "\x55\x8b\xec\x83\xec\x14", 6)) return;
    if (!VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xe9; *(DWORD *)(p + 1) = (DWORD)wf_stub - (DWORD)(p + 5); p[5] = 0x90;
    VirtualProtect(p, 6, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 6);
}
#endif /* ARMFIX_DIAG */

/* Interface transparency (unit wireframe portraits).
   Materials with flag bit0 (interface, alphathreshold) create their textures
   in the primary surface's format (device +0x9c; 565 here, no alpha).  The
   loader then turns the TGA alpha into a DirectDraw colour key and SetTexture
   (0x582370) sets COLORKEYENABLE; their blend is ONE/ZERO with alpha test
   (ref 0x80, GE).  Under the GOG ddraw->d3d9 wrapper + Wine neither the colour
   key nor the alpha test takes effect, so each wireframe part's navy
   background covers the parts drawn before it and only the last (a dot) shows.
   Fix, two parts:
   1. store A8R8G8B8 (class 8) in +0x9c at both writers (0x5817a1, 0x584ad0:
      mov [ebx+0x9c],eax) so those textures keep the TGA alpha;
   2. in the blend setter 0x582480(src, dst, atest), turn ONE/ZERO + alpha
      test into SRCALPHA/INVSRCALPHA, which the wrapper does honour.
      The art is 0/255 alpha, so the result matches the intended cut-out. */
__asm__(".text\n_s9c_stub:\n  movl $8, 0x9c(%ebx)\n  ret\n");
extern void s9c_stub(void);
static void s9c_install(void)
{
    static const DWORD at[2] = { 0x5817a1, 0x584ad0 };
    int i;
    for (i = 0; i < 2; i++)
    {
        BYTE *p = (BYTE *)at[i];
        DWORD old;
        if (memcmp(p, "\x89\x83\x9c\x00\x00\x00", 6)) continue;
        if (!VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old)) continue;
        p[0] = 0xe8; *(DWORD *)(p + 1) = (DWORD)s9c_stub - (DWORD)(p + 5); p[5] = 0x90;
        VirtualProtect(p, 6, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, 6);
    }
}
__asm__(".text\n"
        "_bl_stub:\n"
        "  cmpl $0, 12(%esp)\n"
        "  je 1f\n"
        "  cmpl $2, 4(%esp)\n"
        "  jne 1f\n"
        "  cmpl $1, 8(%esp)\n"
        "  jne 1f\n"
        "  movl $5, 4(%esp)\n"
        "  movl $6, 8(%esp)\n"
        "1:\n"
        "  pushl %ebp\n"
        "  movl %esp, %ebp\n"
        "  pushl %ebx\n"
        "  pushl %esi\n"
        "  pushl $0x582485\n"
        "  ret\n");
extern void bl_stub(void);
static void bl_install(void)
{
    BYTE *p = (BYTE *)0x582480;
    DWORD old;
    if (memcmp(p, "\x55\x8b\xec\x53\x56\x8b\xf1", 7)) { diag("bl_install: bytes differ"); return; }
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xe9; *(DWORD *)(p + 1) = (DWORD)bl_stub - (DWORD)(p + 5);
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    diag("bl_install: ok");
}
#ifdef ARMFIX_DIAG
static void tf_dump(void)
{
    static DWORD last[4] = { 1, 1, 1, 1 };
    BYTE *c = g_tf_ctx, *g;
    DWORD v[4];
    if (!c) return;
    v[0] = *(DWORD *)(c + 0x94); v[1] = *(DWORD *)(c + 0x98); v[2] = *(DWORD *)(c + 0x9c);
    g = *(BYTE **)0x6d4aa0;
    v[3] = (g && *(BYTE **)(g + 0x11c)) ? *(DWORD *)(*(BYTE **)(g + 0x11c) + 0x2c) : 0xdead;
    if (!memcmp(v, last, sizeof v)) return;
    memcpy(last, v, sizeof v);
    diag("texfmt chosen opaque %lu alpha %lu slot9c %08lx mode %lu", v[0], v[1], v[2], v[3]);
}
#endif

static void hook_mouse(void)
{
    /* wait until GOG's ddraw.dll is loaded and has patched the imports */
    if (!GetModuleHandleA("ddraw.dll")) return;
    hook_exe_import("user32.dll", "GetCursorPos", hk_GetCursorPos, (void **)&real_GetCursorPos);
    hook_exe_import("user32.dll", "SetCursorPos", hk_SetCursorPos, (void **)&real_SetCursorPos);
    hook_exe_import("kernel32.dll", "WaitForSingleObject", hk_WFSO, (void **)&real_WFSO);
    hook_exe_import("kernel32.dll", "WaitForMultipleObjects", hk_WFMO, (void **)&real_WFMO);
    hook_exe_import("kernel32.dll", "Sleep", hk_Sleep, (void **)&real_Sleep);
    hook_exe_import("user32.dll", "PeekMessageA", hk_PeekMessageA, (void **)&real_PeekMessageA);
    hook_exe_import("user32.dll", "GetMessageA", hk_GetMessageA, (void **)&real_GetMessageA);
    hook_exe_import("kernel32.dll", "GetTickCount", hk_GetTickCount, (void **)&real_GetTickCount);
    hook_exe_import("kernel32.dll", "QueryPerformanceCounter", hk_QPC, (void **)&real_QPC);
}

static DWORD WINAPI worker(LPVOID p)
{
    unsigned tick = 0;
    read_config();
    diag_open();
    CloseHandle(CreateThread(NULL, 0, mouse_thread, NULL, 0, NULL));
    diag("armfix diag started, alpha=%u mouse=%ld%%", g_alpha, g_mouse_pct);
    for (;;)
    {
        diag_windows();
#ifdef ARMFIX_CWATCH
        { extern void cwatch_tick(void); cwatch_tick(); }
#endif
#ifdef ARMFIX_D3DPROBE
        { extern void d3dprobe_dump_devices(void); d3dprobe_dump_devices(); }
#endif
        if (++tick % 20 == 0)   /* re-read armfix.txt every ~5 s only */
        {
            diag("mouse: wthread %lx waits %ld slices %ld pumps %ld peeks %ld gaps>50 %ld maxgap %ld tick %ld qpc %ld | polls %ld changed %ld warps %ld scale %.2f rehides %ld",
                 g_wtid, g_wcalls, g_wslices, g_wpumps, g_pk_n, g_pk_gap50, g_pk_max, g_tq_tick, g_tq_qpc, g_mpolls, g_mchg, g_mwarps, g_mk, g_rehides);
            g_mpolls = g_mwarps = g_mchg = 0; g_wcalls = g_wslices = g_wpumps = 0; g_pk_n = g_pk_gap50 = g_pk_max = 0; g_tq_tick = g_tq_qpc = 0;
            wt_dump();
            BYTE old = g_alpha;
            read_config();
            if (old != g_alpha) apply_alpha_all();
        }
        keep_game_active();
        hook_mouse();
#ifdef ARMFIX_DIAG
        if (g_mpolls && !g_dev) find_dev();
        { static int st; if (g_mpolls && !st) { st = 1; CloseHandle(CreateThread(NULL, 0, wsample, NULL, 0, NULL)); } }
        mtr_dump();
        hook_vtable();
        ftr_dump();
        tf_dump();
#endif
        install_paint_hook();
        untrack_invisible();
        EnumWindows(enum_proc, 0);
        fix_covered_menus();
        repaint_front();
        Sleep(250);
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_inst = inst;
        DisableThreadLibraryCalls(inst);
        s9c_install();
        bl_install();
#ifdef ARMFIX_DIAG
        tf_install();
        wf_install();
#endif
#ifdef ARMFIX_D3DPROBE
        { extern void d3dprobe_install(void); d3dprobe_install(); }
#endif
        CloseHandle(CreateThread(NULL, 0, worker, NULL, 0, NULL));
    }
    return TRUE;
}
