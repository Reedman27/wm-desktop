#define _DEFAULT_SOURCE
/* Test helper: stands in for an EWMH window manager. Creates a client window with the given
 * WM_CLASS/title, adds it to the root's _NET_CLIENT_LIST, lives for N ms, then removes it.
 *   fakewm INSTANCE CLASS TITLE MS [pid | pid=N] [cmd=WORD] [icon]
 * pid sets _NET_WM_PID to this process (pid=N to a given number), cmd= sets WM_COMMAND,
 * icon gives the window a 1x1 _NET_WM_ICON. */
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int main(int argc, char **argv) {
    if (argc < 5) return 2;
    Display *d = XOpenDisplay(NULL); if (!d) return 1;
    Window root = DefaultRootWindow(d), w = XCreateSimpleWindow(d, root, 0, 0, 50, 50, 0, 0, 0);
    XClassHint ch = { argv[1], argv[2] }; XSetClassHint(d, w, &ch);
    XStoreName(d, w, argv[3]);
    for (int i = 5; i < argc; i++) {
        if (!strcmp(argv[i], "pid") || !strncmp(argv[i], "pid=", 4)) {
            unsigned long pid = argv[i][3] ? strtoul(argv[i] + 4, NULL, 10) : (unsigned long)getpid();
            XChangeProperty(d, w, XInternAtom(d, "_NET_WM_PID", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&pid, 1);
        } else if (!strncmp(argv[i], "cmd=", 4)) {
            char *v[1] = { argv[i] + 4 }; XSetCommand(d, w, v, 1);
        } else if (!strcmp(argv[i], "icon")) {
            unsigned long icon[3] = { 1, 1, 0xff00ff00UL };
            XChangeProperty(d, w, XInternAtom(d, "_NET_WM_ICON", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)icon, 3);
        }
    }
    Atom list = XInternAtom(d, "_NET_CLIENT_LIST", False);
    XChangeProperty(d, root, list, XA_WINDOW, 32, PropModeAppend, (unsigned char *)&w, 1); XSync(d, False);
    usleep((useconds_t)atoi(argv[4]) * 1000);
    unsigned char *data; Atom t; int f; unsigned long n, a;
    XGetWindowProperty(d, root, list, 0, 4096, False, XA_WINDOW, &t, &f, &n, &a, &data);
    Window keep[256]; unsigned long k = 0;
    for (unsigned long i = 0; i < n && k < 256; i++) if (((Window *)data)[i] != w) keep[k++] = ((Window *)data)[i];
    XChangeProperty(d, root, list, XA_WINDOW, 32, PropModeReplace, (unsigned char *)keep, (int)k);
    if (data) XFree(data);
    XDestroyWindow(d, w); XSync(d, False); XCloseDisplay(d); return 0;
}
