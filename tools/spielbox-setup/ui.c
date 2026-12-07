/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The two faces of ui.h: a web view showing setup.html, driven by script
 * calls posted from the work thread, and a terminal. The page calls back
 * through four bindings: sb_drives (the iPods plugged in, polled), sb_start
 * (run a task), sb_answer (a button or a typed path, for ui_choose and
 * ui_text, which wait for it) and sb_open (a link, in the system browser).
 ****************************************************************************/

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/time.h>
#endif
#ifdef __APPLE__
#include <objc/message.h>
#include <objc/runtime.h>
#endif

#define WEBVIEW_STATIC
#include "webview.h"
#include "ui.h"

static const char s_html[] =
#include "setup_html.h"
    ;

static webview_t s_w;
static ui_task s_task;
static ui_list s_list;
static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cv = PTHREAD_COND_INITIALIZER;
static bool s_running, s_closed, s_waiting;
static int s_answer;
static char s_answer_text[1024];
static char s_task_name[32];
static bool s_cli_line;   /* a terminal progress line is waiting for \n */

bool ui_in_window(void)
{
    return s_w != NULL;
}

static long long now_ms(void)
{
#ifdef _WIN32
    return (long long)GetTickCount64();
#else
    struct timeval tv;

    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
#endif
}

/* `s` as a JSON string literal, appended at out[*n]. */
static void json_str(char *out, size_t len, size_t *n, const char *s)
{
    if (*n + 1 < len)
        out[(*n)++] = '"';
    for (; *s && *n + 8 < len; s++)
    {
        unsigned char c = (unsigned char)*s;

        if (c == '"' || c == '\\')
            out[(*n)++] = '\\', out[(*n)++] = (char)c;
        else if (c < 0x20)
            *n += (size_t)snprintf(out + *n, len - *n, "\\u%04x", c);
        else
            out[(*n)++] = (char)c;
    }
    if (*n + 1 < len)
        out[(*n)++] = '"';
    out[*n] = '\0';
}

static void eval_main(webview_t w, void *js)
{
    webview_eval(w, js);
    free(js);
}

/* Runs `fn(args)` in the page, args already JSON. */
static void call(const char *fn, const char *args)
{
    size_t len = strlen(fn) + strlen(args) + 4;
    char *js = malloc(len);

    if (!js)
        return;
    snprintf(js, len, "%s(%s)", fn, args);
    webview_dispatch(s_w, eval_main, js);
}

static void post_text(const char *fn, const char *text)
{
    char args[4200];
    size_t n = 0;

    json_str(args, sizeof(args), &n, text);
    call(fn, args);
}

static void cli_newline(void)
{
    if (s_cli_line)
        printf("\n");
    s_cli_line = false;
}

void ui_step(const char *fmt, ...)
{
    char text[1024];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (s_w)
        post_text("sb.step", text);
    else
    {
        cli_newline();
        printf("\n%s\n", text);
    }
}

void ui_say(const char *fmt, ...)
{
    char text[2048];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (s_w)
        post_text("sb.say", text);
    else
    {
        cli_newline();
        printf("  %s\n", text);
    }
}

void ui_fail(const char *fmt, ...)
{
    char text[2048];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (s_w)
        post_text("sb.fail", text);
    else
    {
        cli_newline();
        printf("  %s\n", text);
    }
}

void ui_progress(double frac, const char *fmt, ...)
{
    static long long last;
    char text[512], args[700];
    size_t n;
    long long t = now_ms();
    va_list ap;

    /* Twenty updates a second is all either face can show. */
    if (frac < 1.0 && t - last < 50)
        return;
    last = t;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (!s_w)
    {
        printf("\r  %s   ", text);
        fflush(stdout);
        s_cli_line = true;
        return;
    }
    n = (size_t)snprintf(args, sizeof(args), "%.4f,", frac);
    json_str(args, sizeof(args), &n, text);
    call("sb.progress", args);
}

/* Posts a question and waits for sb_answer; -1 when the window closed. */
static int ask(const char *question, const char *const *choices, int nc,
               bool text, char *out, size_t len)
{
    char args[8192];
    size_t n = 0;
    int answer;

    json_str(args, sizeof(args), &n, question);
    args[n++] = ',';
    args[n++] = '[';
    for (int i = 0; i < nc; i++)
    {
        if (i)
            args[n++] = ',';
        json_str(args, sizeof(args), &n, choices[i]);
    }
    n += (size_t)snprintf(args + n, sizeof(args) - n, "],%s",
                          text ? "true" : "false");
    pthread_mutex_lock(&s_mu);
    s_waiting = true;
    s_answer = -2;
    call("sb.ask", args);
    while (s_answer == -2 && !s_closed)
        pthread_cond_wait(&s_cv, &s_mu);
    answer = s_closed ? -1 : s_answer;
    if (out)
        snprintf(out, len, "%s", s_answer_text);
    s_waiting = false;
    pthread_mutex_unlock(&s_mu);
    return answer;
}

int ui_choose(const char *question, const char *const *choices, int n)
{
    char line[64];

    if (s_w)
        return ask(question, choices, n, false, NULL, 0);
    /* The window's picture of the buttons; the text names them too. */
    if (strncmp(question, "[hold:", 6) == 0 && strchr(question, ']'))
        for (question = strchr(question, ']') + 1; *question == ' ';)
            question++;
    cli_newline();
    printf("\n%s\n", question);
    for (int i = 0; i < n; i++)
        printf("  %d. %s\n", i + 1, choices[i]);
    for (;;)
    {
        printf("Type a number and press Enter (just Enter for 1): ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin))
            return -1;
        if (line[0] == '\n' || line[0] == '\r')
            return 0;
        if (atoi(line) >= 1 && atoi(line) <= n)
            return atoi(line) - 1;
    }
}

bool ui_text(const char *question, char *out, size_t len)
{
    static const char *const buttons[] = { "OK", "Cancel" };

    if (s_w)
        return ask(question, buttons, 2, true, out, len) == 0 && out[0];
    cli_newline();
    printf("\n%s\n> ", question);
    fflush(stdout);
    return fgets(out, (int)len, stdin) && out[0] != '\n';
}

void ui_done(bool ok, const char *title, const char *fmt, ...)
{
    char body[2048], args[4400];
    size_t n;
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    if (!s_w)
    {
        cli_newline();
        printf("\n%s\n%s\n", title, body);
        return;
    }
    n = (size_t)snprintf(args, sizeof(args), "%s,", ok ? "true" : "false");
    json_str(args, sizeof(args), &n, title);
    args[n++] = ',';
    json_str(args, sizeof(args), &n, body);
    call("sb.done", args);
}

/* ---- Bindings ---- */

static void bind_drives(const char *id, const char *req, void *arg)
{
    char list[8192], out[9000], *line, *next;
    size_t n = 0;

    s_list(list, sizeof(list));
    out[n++] = '[';
    for (line = list; *line; line = next)
    {
        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        else
            next = line + strlen(line);
        if (n > 1)
            out[n++] = ',';
        json_str(out, sizeof(out), &n, line);
    }
    out[n++] = ']';
    out[n] = '\0';
    webview_return(s_w, id, 0, out);
}

static void *task_thread(void *arg)
{
    s_task(s_task_name);
    pthread_mutex_lock(&s_mu);
    s_running = false;
    pthread_mutex_unlock(&s_mu);
    return NULL;
}

/* req is ["name"]. */
static void bind_start(const char *id, const char *req, void *arg)
{
    const char *q = strchr(req, '"');
    size_t k = 0;
    pthread_t t;
    pthread_attr_t attr;
    bool start;

    while (q && q[1] && q[1] != '"' && k + 1 < sizeof(s_task_name))
        s_task_name[k++] = *++q;
    s_task_name[k] = '\0';
    pthread_mutex_lock(&s_mu);
    start = !s_running;
    s_running = true;
    pthread_mutex_unlock(&s_mu);
    if (start)
    {
        /* The texture cache build recurses deeper than a thread's default
         * stack (512 KB on macOS) allows. */
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 64u << 20);
        pthread_create(&t, &attr, task_thread, NULL);
        pthread_detach(t);
    }
    webview_return(s_w, id, 0, start ? "true" : "false");
}

/* req is [index, "text"], text a JSON string. */
static void bind_answer(const char *id, const char *req, void *arg)
{
    const char *p = strchr(req, '[');
    size_t k = 0;

    pthread_mutex_lock(&s_mu);
    if (s_waiting && p)
    {
        s_answer = atoi(p + 1);
        p = strchr(p, '"');
        while (p && *++p && *p != '"' && k + 4 < sizeof(s_answer_text))
        {
            unsigned u;

            if (*p != '\\' || !p[1])
                s_answer_text[k++] = *p;
            else if (*++p == 'u' && sscanf(p + 1, "%4x", &u) == 1)
            {
                /* Control characters only: the page sends text as UTF-8. */
                s_answer_text[k++] = (char)u;
                p += 4;
            }
            else
                s_answer_text[k++] = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p;
        }
        s_answer_text[k] = '\0';
        pthread_cond_broadcast(&s_cv);
    }
    pthread_mutex_unlock(&s_mu);
    webview_return(s_w, id, 0, "null");
}

/* req is ["https://..."]. Only an https link of plain URL characters is
 * opened, since it goes through a shell on macOS and Linux. */
static void bind_open(const char *id, const char *req, void *arg)
{
    char url[512], cmd[600];
    const char *q = strchr(req, '"');
    size_t k = 0;
    bool ok;

    while (q && q[1] && q[1] != '"' && k + 1 < sizeof(url))
        url[k++] = *++q;
    url[k] = '\0';
    ok = strncmp(url, "https://", 8) == 0 &&
         strspn(url, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                     "0123456789-._~:/?#=&%+") == k;
    if (ok)
    {
#if defined(_WIN32)
        ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
#elif defined(__APPLE__)
        snprintf(cmd, sizeof(cmd), "open '%s'", url);
        system(cmd);
#else
        snprintf(cmd, sizeof(cmd), "xdg-open '%s' >/dev/null 2>&1 &", url);
        system(cmd);
#endif
    }
    (void)cmd;
    webview_return(s_w, id, 0, ok ? "true" : "false");
}

#ifdef __APPLE__
#define MSG(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)
#define CLS(n) ((id)objc_getClass(n))
#define SELN(n) sel_registerName(n)

static id ns_string(const char *s)
{
    return MSG(id, const char *)(CLS("NSString"), SELN("stringWithUTF8String:"), s);
}

static void add_item(id menu, const char *title, const char *action,
                     const char *key)
{
    id item = MSG(id)(CLS("NSMenuItem"), SELN("alloc"));

    item = MSG(id, id, SEL, id)(item,
        SELN("initWithTitle:action:keyEquivalent:"), ns_string(title),
        SELN(action), ns_string(key));
    MSG(void, id)(menu, SELN("addItem:"), item);
}

static id add_menu(id bar, const char *title)
{
    id item = MSG(id)(MSG(id)(CLS("NSMenuItem"), SELN("alloc")), SELN("init"));
    id menu = MSG(id, id)(MSG(id)(CLS("NSMenu"), SELN("alloc")),
                          SELN("initWithTitle:"), ns_string(title));

    MSG(void, id)(item, SELN("setSubmenu:"), menu);
    MSG(void, id)(bar, SELN("addItem:"), item);
    return menu;
}

/* The title bar drawn over the page, as a SwiftUI window has it, and the
 * menus that give Quit and copy and paste their keys. */
static void mac_window(webview_t w)
{
    id win = (id)webview_get_window(w);
    id app = MSG(id)(CLS("NSApplication"), SELN("sharedApplication"));
    id bar = MSG(id)(MSG(id)(CLS("NSMenu"), SELN("alloc")), SELN("init"));
    id menu;
    unsigned long mask = MSG(unsigned long)(win, SELN("styleMask"));

    MSG(void, BOOL)(win, SELN("setTitlebarAppearsTransparent:"), YES);
    MSG(void, long)(win, SELN("setTitleVisibility:"), 1);
    MSG(void, unsigned long)(win, SELN("setStyleMask:"), mask | (1ul << 15));
    menu = add_menu(bar, "Spielbox Setup");
    add_item(menu, "Quit Spielbox Setup", "terminate:", "q");
    menu = add_menu(bar, "Edit");
    add_item(menu, "Undo", "undo:", "z");
    add_item(menu, "Cut", "cut:", "x");
    add_item(menu, "Copy", "copy:", "c");
    add_item(menu, "Paste", "paste:", "v");
    add_item(menu, "Select All", "selectAll:", "a");
    MSG(void, id)(app, SELN("setMainMenu:"), bar);
}
#endif

struct pick
{
    bool folder, done;
    const char *prompt;
    void (*add)(const char *path, void *arg);
    void *arg;
    int n;
};

#ifdef __APPLE__
/* NSOpenPanel runs on the main thread, as AppKit requires. */
static void pick_main(webview_t w, void *arg)
{
    struct pick *p = arg;
    id panel = MSG(id)(CLS("NSOpenPanel"), SELN("openPanel"));

    MSG(void, BOOL)(panel, SELN("setCanChooseFiles:"), !p->folder);
    MSG(void, BOOL)(panel, SELN("setCanChooseDirectories:"), YES);
    MSG(void, BOOL)(panel, SELN("setAllowsMultipleSelection:"), !p->folder);
    MSG(void, id)(panel, SELN("setMessage:"), ns_string(p->prompt));
    if (MSG(long)(panel, SELN("runModal")) == 1)
    {
        id urls = MSG(id)(panel, SELN("URLs"));
        unsigned long count = MSG(unsigned long)(urls, SELN("count"));

        for (unsigned long i = 0; i < count; i++)
        {
            id url = MSG(id, unsigned long)(urls, SELN("objectAtIndex:"), i);
            id path = MSG(id)(url, SELN("path"));

            p->add(MSG(const char *)(path, SELN("UTF8String")), p->arg);
            p->n++;
        }
    }
    pthread_mutex_lock(&s_mu);
    p->done = true;
    pthread_cond_broadcast(&s_cv);
    pthread_mutex_unlock(&s_mu);
}
#endif

int ui_pick(bool folder, const char *prompt,
            void (*add)(const char *path, void *arg), void *arg)
{
#ifdef __APPLE__
    struct pick p = { folder, false, prompt, add, arg, 0 };

    if (!s_w)
        return -1;
    webview_dispatch(s_w, pick_main, &p);
    pthread_mutex_lock(&s_mu);
    while (!p.done && !s_closed)
        pthread_cond_wait(&s_cv, &s_mu);
    pthread_mutex_unlock(&s_mu);
    return p.n;
#else
    return -1;
#endif
}

bool ui_window(ui_task task, ui_list list)
{
    webview_t w = webview_create(getenv("SPIELBOX_DEVTOOLS") != NULL, NULL);

    if (!w)
        return false;
    s_task = task;
    s_list = list;
    webview_set_title(w, "Spielbox Setup");
    webview_set_size(w, 620, 560, WEBVIEW_HINT_NONE);
    webview_set_size(w, 520, 520, WEBVIEW_HINT_MIN);
    webview_bind(w, "sb_drives", bind_drives, NULL);
    webview_bind(w, "sb_start", bind_start, NULL);
    webview_bind(w, "sb_answer", bind_answer, NULL);
    webview_bind(w, "sb_open", bind_open, NULL);
#ifdef __APPLE__
    mac_window(w);
    webview_init(w, "document.documentElement.classList.add('mac')");
#endif
    webview_set_html(w, s_html);
    s_w = w;
    webview_run(w);
    pthread_mutex_lock(&s_mu);
    s_closed = true;
    pthread_cond_broadcast(&s_cv);
    pthread_mutex_unlock(&s_mu);
    return true;
}

#ifdef _WIN32
void ui_console(bool own)
{
    if (own ? AllocConsole() : AttachConsole(ATTACH_PARENT_PROCESS))
    {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
        freopen("CONIN$", "r", stdin);
    }
}
#endif
