/***********************************************************************
 *          C_CLI.C
 *          Cli GClass.
 *
 *          Yuneta Command Line Interface
 *
 *          Copyright (c) 2015 Niyamaka.
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
***********************************************************************/
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <pwd.h>
#include <limits.h>
#include <errno.h>
#include <ctype.h>
#include <sys/ioctl.h>

#include <help_ncurses.h>
#include <g_ev_console.h>
#include <c_editline.h>
#include "c_wn_box.h"
#include "c_wn_stsline.h"
#include "c_wn_toolbar.h"
#include "c_wn_layout.h"
#include "c_wn_stdscr.h"
#include "c_cli.h"

#include "c_wn_list.h"
#include "c_wn_static.h"


/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CTRL_A  {1}
#define CTRL_B  {2}
#define CTRL_C  {3}

#define CTRL_D  {4}
#define CTRL_E  {5}
#define CTRL_F  {6}
#define CTRL_H  {8}
#define BACKSPACE {0x7F}
#define TAB     {9}
#define CTRL_K  {11}
#define CTRL_L  {12}
#define ENTER   {13}
#define CTRL_N  {14}
#define CTRL_P  {16}
#define CTRL_R  {18}
#define CTRL_S  {19}
#define CTRL_T  {20}
#define CTRL_U  {21}
#define CTRL_W  {23}
#define CTRL_Y  {25}
#define ESCAPE  {27}

#define MKEY_START              {0x1B, 0x5B, 0x48} // .[H
#define MKEY_END                {0x1B, 0x5B, 0x46} // .[F
#define MKEY_UP                 {0x1B, 0x5B, 0x41} // .[A
#define MKEY_DOWN               {0x1B, 0x5B, 0x42} // .[B
#define MKEY_LEFT               {0x1B, 0x5B, 0x44} // .[D
#define MKEY_RIGHT              {0x1B, 0x5B, 0x43} // .[C

#define MKEY_PREV_PAGE          {0x1B, 0x5B, 0x35, 0x7E} // .[5~
#define MKEY_NEXT_PAGE          {0x1B, 0x5B, 0x36, 0x7E} // .[6~
#define MKEY_INS                {0x1B, 0x5B, 0x32, 0x7E} // .[2~
#define MKEY_DEL                {0x1B, 0x5B, 0x33, 0x7E} // .[3~

#define MKEY_START2             {0x1B, 0x4F, 0x48} // .[H
#define MKEY_END2               {0x1B, 0x4F, 0x46} // .[F
#define MKEY_UP2                {0x1B, 0x4F, 0x41} // .OA
#define MKEY_DOWN2              {0x1B, 0x4F, 0x42} // .OB
#define MKEY_LEFT2              {0x1B, 0x4F, 0x44} // .OD
#define MKEY_RIGHT2             {0x1B, 0x4F, 0x43} // .OC

#define MKEY_ALT_START          {0x1B, 0x5B, 0x31, 0x3B, 0x33, 0x48} // .[1;3H
#define MKEY_ALT_PREV_PAGE      {0x1B, 0x5B, 0x35, 0x3B, 0x33, 0x7E} // .[5;3~
#define MKEY_ALT_NEXT_PAGE      {0x1B, 0x5B, 0x36, 0x3B, 0x33, 0x7E} // .[6;3~
#define MKEY_ALT_END            {0x1B, 0x5B, 0x31, 0x3B, 0x33, 0x46} // .[1;3F

#define MKEY_CTRL_START         {0x1B, 0x5B, 0x31, 0x3B, 0x35, 0x48} // .[1;5H
#define MKEY_CTRL_END           {0x1B, 0x5B, 0x31, 0x3B, 0x35, 0x46} // .[1;5F

#define MKEY_ALT_LEFT           {0x1B, 0x5B, 0x31, 0x3B, 0x33, 0x44} // .[1;3D
#define MKEY_CTRL_LEFT          {0x1B, 0x5B, 0x31, 0x3B, 0x35, 0x44} // .[1;5D
#define MKEY_ALT_RIGHT          {0x1B, 0x5B, 0x31, 0x3B, 0x33, 0x43} // .[1;3C
#define MKEY_CTRL_RIGHT         {0x1B, 0x5B, 0x31, 0x3B, 0x35, 0x43} // .[1;5C

#define MKEY_ALT_UP             {0x1B, 0x5B, 0x31, 0x3B, 0x33, 0x41} // .[1;3A
#define MKEY_CTRL_UP            {0x1B, 0x5B, 0x31, 0x3B, 0x35, 0x41} // .[1;5A
#define MKEY_ALT_DOWN           {0x1B, 0x5B, 0x31, 0x3B, 0x33, 0x42} // .[1;3B
#define MKEY_CTRL_DOWN          {0x1B, 0x5B, 0x31, 0x3B, 0x35, 0x42} // .[1;5B

#define MKEY_CTRLALT_UP         {0x1B, 0x5B, 0x31, 0x3B, 0x37, 0x41} // .[1;7A
#define MKEY_CTRLALT_DOWN       {0x1B, 0x5B, 0x31, 0x3B, 0x37, 0x42} // .[1;7B

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void new_line(hgobj gobj, hgobj wn_display);
PRIVATE void try_to_stop_yevents(hgobj gobj);  // IDEMPOTENT
PRIVATE int yev_callback(yev_event_h yev_event);
PRIVATE int on_read_cb(hgobj gobj, gbuffer_t *gbuf);
// PRIVATE int try_parse_mouse_sgr(const char *buf, size_t len, int *b, int *x, int *y, int *is_press, size_t *used);

PRIVATE int create_display_framework(hgobj gobj);
PRIVATE hgobj create_display_window(hgobj gobj, const char* name, json_t* kw_display_window);
PRIVATE hgobj get_display_window(hgobj gobj, const char *name);
PRIVATE int destroy_display_window(hgobj gobj, const char *name);
PRIVATE hgobj create_static(hgobj gobj, const char* name, json_t* kw_static);
PRIVATE int destroy_static(hgobj gobj, const char *name);
PRIVATE int set_top_window(hgobj gobj, const char *name);
PUBLIC int msg2display(hgobj gobj, const char *fmt, ...) JANSSON_ATTRS((format(printf, 2, 3)));
PRIVATE int msg2statusline(hgobj gobj, BOOL error, const char *fmt, ...) JANSSON_ATTRS((format(printf, 3, 4)));
PRIVATE char *get_primary_ip(hgobj gobj, char *bf, int bfsize);
PRIVATE int ac_agent_response(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE char *get_history_file(char *bf, int bfsize);
PRIVATE BOOL names_a_request(const char *command);
PRIVATE void count_pending_request(hgobj gobj, hgobj conn, int delta);
PRIVATE BOOL take_pending_request(hgobj gobj, gobj_event_t event, hgobj src);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
hgobj __top_display_window__ = 0;

typedef struct keytable_s {
    const char *dst_gobj;
    const char *event;
    uint8_t keycode[8+1];
} keytable_t;

keytable_t keytable1[] = {
{"ycli",            "EV_PREVIOUS_WINDOW",           MKEY_ALT_LEFT},
{"ycli",            "EV_PREVIOUS_WINDOW",           MKEY_CTRL_LEFT},
{"ycli",            "EV_PREVIOUS_WINDOW",           CTRL_P},
{"ycli",            "EV_NEXT_WINDOW",               MKEY_ALT_RIGHT},
{"ycli",            "EV_NEXT_WINDOW",               MKEY_CTRL_RIGHT},
{"ycli",            "EV_NEXT_WINDOW",               CTRL_N},
{0}
};

keytable_t keytable2[] = {
{"editline",    "EV_EDITLINE_MOVE_START",       CTRL_A},
{"editline",    "EV_EDITLINE_MOVE_START",       MKEY_START},
{"editline",    "EV_EDITLINE_MOVE_START",       MKEY_START2},
{"editline",    "EV_EDITLINE_MOVE_END",         CTRL_E},
{"editline",    "EV_EDITLINE_MOVE_END",         MKEY_END},
{"editline",    "EV_EDITLINE_MOVE_END",         MKEY_END2},
{"editline",    "EV_EDITLINE_MOVE_LEFT",        CTRL_B},
{"editline",    "EV_EDITLINE_MOVE_LEFT",        MKEY_LEFT},
{"editline",    "EV_EDITLINE_MOVE_LEFT",        MKEY_LEFT2},
{"editline",    "EV_EDITLINE_MOVE_RIGHT",       CTRL_F},
{"editline",    "EV_EDITLINE_MOVE_RIGHT",       MKEY_RIGHT},
{"editline",    "EV_EDITLINE_MOVE_RIGHT",       MKEY_RIGHT2},
{"editline",    "EV_EDITLINE_DEL_CHAR",         CTRL_D},
{"editline",    "EV_EDITLINE_DEL_CHAR",         MKEY_DEL},
{"editline",    "EV_EDITLINE_BACKSPACE",        CTRL_H},
{"editline",    "EV_EDITLINE_BACKSPACE",        BACKSPACE},
{"editline",    "EV_EDITLINE_COMPLETE_LINE",    TAB},
{"editline",    "EV_EDITLINE_ENTER",            ENTER},
{"editline",    "EV_EDITLINE_PREV_HIST",        MKEY_UP},
{"editline",    "EV_EDITLINE_PREV_HIST",        MKEY_UP2},
//{"editline",    "EV_EDITLINE_PREV_HIST",        MKEY_ALT_UP},
//{"editline",    "EV_EDITLINE_PREV_HIST",        MKEY_CTRL_UP},

{"editline",    "EV_EDITLINE_NEXT_HIST",        MKEY_DOWN},
{"editline",    "EV_EDITLINE_NEXT_HIST",        MKEY_DOWN2},
//{"editline",    "EV_EDITLINE_NEXT_HIST",        MKEY_ALT_DOWN},
//{"editline",    "EV_EDITLINE_NEXT_HIST",        MKEY_CTRL_DOWN},

{"editline",    "EV_EDITLINE_SWAP_CHAR",        CTRL_T},
{"editline",    "EV_EDITLINE_DEL_EOL",          CTRL_K},
{"editline",    "EV_EDITLINE_DEL_LINE",         CTRL_U},
{"editline",    "EV_EDITLINE_DEL_LINE",         CTRL_Y},
{"editline",    "EV_EDITLINE_DEL_PREV_WORD",    CTRL_W},
{"editline",    "EV_EDITLINE_REVERSE_SEARCH",   CTRL_R},
{"editline",    "EV_EDITLINE_FORWARD_SEARCH",   CTRL_S},

{"__top_display_window__",    "EV_CLRSCR",                    CTRL_L},
{"__top_display_window__",    "EV_SCROLL_PAGE_UP",            MKEY_PREV_PAGE},
{"__top_display_window__",    "EV_SCROLL_PAGE_DOWN",          MKEY_NEXT_PAGE},
{"__top_display_window__",    "EV_SCROLL_LINE_UP",            MKEY_ALT_PREV_PAGE},
{"__top_display_window__",    "EV_SCROLL_LINE_DOWN",          MKEY_ALT_NEXT_PAGE},
{"__top_display_window__",    "EV_SCROLL_TOP",                MKEY_CTRL_START},
{"__top_display_window__",    "EV_SCROLL_BOTTOM",             MKEY_CTRL_END},

{"__top_display_window__",    "EV_SCROLL_PAGE_UP",            MKEY_CTRL_UP},
{"__top_display_window__",    "EV_SCROLL_PAGE_DOWN",          MKEY_CTRL_DOWN},
{"__top_display_window__",    "EV_SCROLL_LINE_UP",            MKEY_ALT_UP},
{"__top_display_window__",    "EV_SCROLL_LINE_DOWN",          MKEY_ALT_DOWN},
{"__top_display_window__",    "EV_SCROLL_TOP",                MKEY_CTRLALT_UP},
{"__top_display_window__",    "EV_SCROLL_BOTTOM",             MKEY_CTRLALT_DOWN},

/* Cancel bindings must sit at the end: standalone ESCAPE (0x1B) is also
 * the prefix of every MKEY_* above. Keeping it last lets the longer
 * sequences win the memcmp race in event_by_key(). Ctrl+G (0x07) has no
 * such ambiguity but is declared here for symmetry. */
{"editline",    "EV_EDITLINE_CANCEL",           {7}},
{"editline",    "EV_EDITLINE_CANCEL",           ESCAPE},

{0}
};

PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_quit(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_connect(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
//PRIVATE json_t *cmd_disconnect(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_open_log(hgobj gobj, const char *command, json_t *kw, hgobj src);
PRIVATE json_t *cmd_display_mode(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_editor(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_refresh(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_open_output(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_close_output(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_add_shortkey(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_remove_shortkey(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_shortkey(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_history(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_clear_history(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_do_authenticate_task(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_connect[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "url",          0,              "ws://127.0.0.1:1991",  "Agent's url to connect. Can be a ip/hostname or a full url"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              "",                     "Yuno name"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              "yuneta_agent",         "Yuno role"),
SDATAPM (DTP_STRING,    "service",      0,              "agent",                "Yuno service"),
SDATAPM (DTP_BOOLEAN,   "ssl_use_system_ca",0,          "1",                    "Validate server cert against the OS CA store (default on)"),
SDATAPM (DTP_STRING,    "ssl_trusted_certificate",0,    "",                     "PEM file/dir of trusted CA(s) for server-cert validation"),
SDATAPM (DTP_STRING,    "ssl_server_name",0,            "",                     "Name to check the server cert against (SNI too). Empty: the host of the url"),
SDATAPM (DTP_BOOLEAN,   "ssl_allow_insecure_client",0,  "0",                    "Connect WITHOUT validating the server cert (MITM risk)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_log[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "url",          0,              "",         "Url of log server. Ip must bind to a local ip"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_quit[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "timeout",      0,              0,          "delay exit in x seconds"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_display_mode[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "mode",         0,              "",         "Display mode: table or form"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_editor[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "editor",       0,              "",         "Editor (cannot be a console editor)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_save[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "filename",     0,              "",         "Filename to save display output"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_history[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "command",      0,              0,          "Command"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_shortkey[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "key",          0,              0,          "Shortkey"),
SDATAPM (DTP_STRING,    "command",      0,              0,          "Command"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authenticate[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "issuer",               0,      "",         "OIDC issuer URL (e.g. https://auth.example.com/realms/foo/). Triggers discovery"),
SDATAPM (DTP_STRING,    "token_endpoint",       0,      "",         "Explicit OAuth2 token endpoint URL. Skips discovery when set together with --end-session-endpoint"),
SDATAPM (DTP_STRING,    "end_session_endpoint", 0,      "",         "Explicit OIDC end_session endpoint URL. Skips discovery when set together with --token-endpoint"),
SDATAPM (DTP_STRING,    "client_id",    0,              "",         "OAuth2 client_id (Keycloak/Auth0/Azure AD/...)"),
SDATAPM (DTP_STRING,    "user_id",      0,              "",         "OAuth2 User Id (interactive jwt)"),
SDATAPM (DTP_STRING,    "user_passw",   SDF_SECRET,     "",         "OAuth2 User password (interactive jwt)"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};
PRIVATE const char *a_quit[] = {"q", 0};
PRIVATE const char *a_conn[] = {"c", 0};
PRIVATE const char *a_log[] = {"l", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-------json_fn-----description---------- */
SDATACM (DTP_SCHEMA,    "",                 0,                  0,          0,          "\nEdit line shortcuts\n-------------------"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Move start             -> Home, Ctrl+A"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Move end               -> End, Ctrl+E"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Move left              -> Left, Ctrl+B"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Move right             -> Right, Ctrl+F"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Delete char            -> Del, Ctrl+D"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Backspace (del)        -> Backspace, Ctrl+H"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Execute command        -> Enter"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Previous history       -> Up"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Next history           -> Down"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Swap char              -> Ctrl+T"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Delete to EOL          -> Ctrl+K"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Delete line            -> Ctrl+U, Ctrl+Y"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Delete previous word   -> Ctrl+W"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "TAB completion         -> Tab   (!cmd local, cmd remote)"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "                          Tab cycles, Up/Down move, Enter commits, Esc cancels"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Reverse i-search       -> Ctrl+R (Ctrl+S forward, Esc/Ctrl+G cancel)"),
SDATACM (DTP_SCHEMA,    "",                 0,                  0,          0,          "\nOutput window shortcuts\n-----------------------"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Previous Window        -> Alt+Left, Ctrl+P"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Next Window            -> Alt+Right, Ctrl+N"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Clear Screen           -> Ctrl+L"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Scroll Line up         -> Ctrl+Prev.Page, Alt+Up"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Scroll Line down       -> Ctrl+Next.Page, Alt+Down"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Scroll Page up         -> Prev.Page, Ctrl+Up"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Scroll Page down       -> Next.Page, Ctrl+Down"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Scroll Top             -> Ctrl+Home, Ctrl+Alt+Up"),
SDATACM (DTP_STRING,    "", 0,  0,  0,  "Scroll Bottom          -> Ctrl+End, Ctrl+Alt+Down"),

SDATACM (DTP_SCHEMA,    "",                 0,                  0,          0,          "\nConsole commands\n----------------"),
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,    cmd_help,   "Command's help"),
SDATACM (DTP_STRING,    "connect",          a_conn,             pm_connect, cmd_connect,"Connect to some yuno and service (by default to Agent/agent)."),
SDATACM (DTP_STRING,    "open-log",         a_log,              pm_log,     cmd_open_log,"Open a log console (Use command-yuno service=__yuno__ yuno_role=logcenter command=add-log-handler name=test type=udp url=udp://???:1994)."),
SDATACM (DTP_STRING,    "quit",             a_quit,             pm_quit,    cmd_quit,   "Quit of Yuneta."),
SDATACM (DTP_STRING,    "display-mode",     0,                  pm_display_mode, cmd_display_mode,"Change display mode: table or form."),
SDATACM (DTP_STRING,    "editor",           0,                  pm_editor,  cmd_editor, "Change editor."),
SDATACM (DTP_STRING,    "refresh",          0,                  0,          cmd_refresh,"Refresh console display."),
SDATACM (DTP_STRING,    "save-output",      0,                  pm_save,    cmd_open_output, "Open file to save display output."),
SDATACM (DTP_STRING,    "close-output",     0,                  0,          cmd_close_output, "Close file saving display output."),
SDATACM (DTP_STRING,    "add-shortkey",     0,                  pm_shortkey,cmd_add_shortkey, "Add new shortkey."),
SDATACM (DTP_STRING,    "remove-shortkey",  0,                  pm_shortkey,cmd_remove_shortkey, "Remove shortkey."),
SDATACM (DTP_STRING,    "shortkeys",        0,                  0,          cmd_list_shortkey, "List shortkeys."),
SDATACM (DTP_STRING,    "history",          0,                  pm_history, cmd_list_history, "List command history."),
SDATACM (DTP_STRING,    "clear-history",    0,                  0,          cmd_clear_history, "Delete command history."),
SDATACM (DTP_STRING,    "authenticate",     0,                  pm_authenticate,cmd_do_authenticate_task, "Authenticate to get a jwt to do remote connection."),
SDATACM (DTP_STRING,    "",                 0,                  0,          0,          ""),
SDATACM (DTP_STRING,    "",                 0,                  0,          0,          "You can execute console commands in connection windows with ! prefix."),
SDATACM (DTP_STRING,    "",                 0,                  0,          0,          "You can force display mode form with * prefix."),
SDATACM (DTP_STRING,    "",                 0,                  0,          0,          "History expansion: !N repeats entry N from `history`, !! repeats the previous line."),
SDATACM (DTP_STRING,    "",                 0,                  0,          0,          ""),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    BOOL use_ncurses;
    hgobj gwin_stdscr;
    hgobj gobj_toptoolbar;
    hgobj gobj_workareabox;
    hgobj gobj_editbox;
    hgobj gobj_editline;
    hgobj gobj_bottomtoolbarbox;
    hgobj gobj_stsline;

    int tty_fd;
    yev_event_h yev_reading;

    BOOL on_mirror_tty;
    char mirror_tty_name[NAME_MAX];
    char mirror_tty_uuid[NAME_MAX];

    FILE *file_saving_output;
    json_t *jn_shortkeys;


    hgobj last_connection; // To use in not use_ncurses, work with the last agent connection

    /* TAB completion cache of remote commands, keyed by connection pointer
     * (as hex string). Each entry is a flat dict name -> command-descriptor,
     * populated from `list-gobj-commands`. Per-connection so switching
     * windows swaps the candidate set. */
    json_t *remote_caches;
    json_t *pending_cache_fetches;   /* hex-ptr -> int counter */

    /* Answers still to come of the agent's own requests (read-file...),
     * per connection: hex-ptr -> int counter (take_pending_request()) */
    json_t *requests_pending;
} PRIVATE_DATA;


/***************************************************************************
 *  Hex-pointer key used to index the per-connection command caches. Using
 *  a pointer value keeps the key unique even across agents that share a
 *  name and avoids another attribute on the connection gclass.
 ***************************************************************************/
PRIVATE void conn_key(hgobj conn, char *out, size_t out_size)
{
    snprintf(out, out_size, "%p", (void *)conn);
}

/***************************************************************************
 *  The bytes, besides ASCII letters and digits, of a config id (or a yuno
 *  id) that edit-config writes on the operator's line, and of the name of
 *  a command or of a parameter that a TAB writes there.
 ***************************************************************************/
#define PEER_ID_EXTRA_CHARS         "._-^@:+"
#define PEER_COMMAND_EXTRA_CHARS    "_-"

/***************************************************************************
 *  Is `s` ONE token: ASCII letters and digits plus the bytes of `extra`,
 *  `maxlen` bytes at most, and no "^^"? It is the shape a name of a PEER
 *  must have before it is written on the command line of the operator,
 *  where a quote, a space and a `;` are syntax and `$$(file)` (or
 *  `^^(file)`) is replaced by the base64 of that LOCAL file
 *  (replace_cli_vars()): the line is the operator's, and what a peer
 *  writes in it is read as typed by the operator.
 ***************************************************************************/
PRIVATE BOOL is_peer_token(const char *s, const char *extra, size_t maxlen)
{
    if(empty_string(s) || strlen(s) > maxlen || strstr(s, "^^")) {
        return FALSE;
    }
    for(const char *p = s; *p; p++) {
        char c = *p;
        if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            continue;
        }
        if(!strchr(extra, c)) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  `text` of a peer, to show it to the operator or to log it: a byte that
 *  is not printable ASCII (and the backslash) as \xNN, so no escape
 *  sequence of the peer reaches the terminal, cut with "..." at what fits
 *  in `dst`. Returns `dst`.
 ***************************************************************************/
PRIVATE char *peer_text_to_show(char *dst, int dstsize, const char *text)
{
    int j = 0;
    if(!text) {
        text = "";
    }
    for(const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if(j > dstsize - 8) {   // room for one \xNN, the "..." and the 0
            j += snprintf(dst + j, (size_t)(dstsize - j), "...");
            break;
        }
        if(*p >= 0x20 && *p < 0x7F && *p != '\\') {
            dst[j++] = (char)*p;
        } else {
            j += snprintf(dst + j, (size_t)(dstsize - j), "\\x%02X", *p);
        }
    }
    dst[j] = 0;
    return dst;
}

/***************************************************************************
 *  Who gave the answer `kw`, to name it to the operator: the node a
 *  control center relayed it from (the `cc_answered_by` it writes in the
 *  __md_iev__ of what it relays: host and uuid), or `peer`, the other end
 *  of the connection. Returns `dst`.
 ***************************************************************************/
PRIVATE char *answer_node_to_show(char *dst, int dstsize, json_t *kw, const char *peer)
{
    json_t *jn_by = json_object_get(json_object_get(kw, "__md_iev__"), "cc_answered_by");
    char shown[NAME_MAX];
    char shown_id[NAME_MAX];
    if(jn_by) {
        snprintf(dst, (size_t)dstsize, "node '%s' (%s)",
            peer_text_to_show(shown, sizeof(shown),
                json_string_value(json_object_get(jn_by, "host"))),
            peer_text_to_show(shown_id, sizeof(shown_id),
                json_string_value(json_object_get(jn_by, "id")))
        );
    } else {
        snprintf(dst, (size_t)dstsize, "peer '%s'", peer_text_to_show(shown, sizeof(shown), peer));
    }
    return dst;
}

/***************************************************************************
 *  Can the command `jn_cmd` of a peer's `list-gobj-commands` be offered by
 *  the TAB completion? A TAB writes its name, and the names of its
 *  parameters, on the operator's line: each must be one token
 *  (is_peer_token()). A command with one that is not is left out, with a
 *  WARNING that names it.
 ***************************************************************************/
PRIVATE BOOL peer_command_is_tokens(hgobj gobj, json_t *jn_cmd, const char *peer)
{
    const char *name = json_string_value(json_object_get(jn_cmd, "command"));
    const char *bad = NULL;
    if(!is_peer_token(name, PEER_COMMAND_EXTRA_CHARS, NAME_MAX)) {
        bad = name? name : "";
    }
    size_t idx;
    json_t *jn_p;
    json_array_foreach(json_object_get(jn_cmd, "parameters"), idx, jn_p) {
        const char *pname = json_string_value(json_object_get(jn_p, "parameter"));
        if(!bad && !empty_string(pname) &&
                !is_peer_token(pname, PEER_COMMAND_EXTRA_CHARS, NAME_MAX)) {
            bad = pname;
        }
    }
    if(bad) {
        char shown[80];
        char shown_peer[NAME_MAX];
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "command of a peer with a name that is not a token, not offered by TAB",
            "name",         "%s", peer_text_to_show(shown, sizeof(shown), bad),
            "peer",         "%s", peer_text_to_show(shown_peer, sizeof(shown_peer), peer),
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Match the shape of a `list-gobj-commands` response body.
 *  Copied from c_ycommand's warm-up path — keeping shape-recognition local
 *  avoids pulling ycommand's whole cache machinery into ycli.
 ***************************************************************************/
PRIVATE BOOL is_commands_list_response(json_t *jn_data)
{
    if(!json_is_array(jn_data) || json_array_size(jn_data) == 0) {
        return FALSE;
    }
    json_t *first = json_array_get(jn_data, 0);
    return json_is_object(first)
        && json_object_get(first, "gclass") != NULL
        && json_object_get(first, "commands") != NULL;
}

/***************************************************************************
 *  Merge a `list-gobj-commands` response into the per-connection cache,
 *  first-seen wins (keeps the set stable across repeat fetches).
 ***************************************************************************/
PRIVATE void merge_commands_into_remote_cache(hgobj gobj, hgobj conn, json_t *jn_raw_data)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!json_is_array(jn_raw_data) || !conn) {
        return;
    }
    char key[32];
    conn_key(conn, key, sizeof(key));

    json_t *cache = json_object_get(priv->remote_caches, key);
    if(!cache) {
        cache = json_object();
        json_object_set_new(priv->remote_caches, key, cache);
    }

    size_t idx;
    json_t *jn_gclass;
    json_array_foreach(jn_raw_data, idx, jn_gclass) {
        json_t *jn_commands = json_object_get(jn_gclass, "commands");
        if(!json_is_array(jn_commands)) {
            continue;
        }
        size_t jdx;
        json_t *jn_cmd;
        json_array_foreach(jn_commands, jdx, jn_cmd) {
            const char *name = json_string_value(json_object_get(jn_cmd, "command"));
            if(empty_string(name)) {
                continue;
            }
            if(!peer_command_is_tokens(gobj, jn_cmd, gobj_short_name(conn))) {
                continue;   // Warning already logged
            }
            if(!json_object_get(cache, name)) {
                json_object_set(cache, name, jn_cmd);
            }
        }
    }
}

/***************************************************************************
 *  Warm a fresh connection's command cache. Silent: the response is
 *  intercepted in ac_mt_command_answer and does NOT reach the display.
 *  `list-gobj-commands` lives on the yuno so route it via service=__yuno__
 *  (same convention as ycommand).
 ***************************************************************************/
PRIVATE int request_remote_commands(hgobj gobj, hgobj conn)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!conn) {
        return -1;
    }
    json_t *kw = json_pack("{s:s, s:s, s:i, s:b}",
        "service", "__yuno__",
        "gobj_name", "__default_service__",
        "details", 1,
        "bottoms", 1
    );
    char key[32];
    conn_key(conn, key, sizeof(key));
    int pending = (int)kw_get_int(gobj, priv->pending_cache_fetches, key, 0, KW_CREATE);
    json_object_set_new(priv->pending_cache_fetches, key,
        json_integer(pending + 1));

    json_t *webix = gobj_command(conn, "list-gobj-commands", kw, gobj);
    if(webix) {
        /* Synchronous response: consume and decrement here, nothing to show. */
        json_t *jn_data = kw_get_dict_value(gobj, webix, "data", 0, 0);
        if(is_commands_list_response(jn_data)) {
            merge_commands_into_remote_cache(gobj, conn, jn_data);
        }
        json_object_set_new(priv->pending_cache_fetches, key,
            json_integer(pending));
        JSON_DECREF(webix);
    }
    return 0;
}

/***************************************************************************
 *  True if `line` already contains a `name=` token at a word boundary.
 *  Used to hide params the user has already set from TAB candidates.
 ***************************************************************************/
PRIVATE BOOL line_has_param(const char *line, const char *name)
{
    if(empty_string(name) || !line) {
        return FALSE;
    }
    size_t nlen = strlen(name);
    const char *p = line;
    while((p = strstr(p, name)) != NULL) {
        const char *after = p + nlen;
        BOOL word_boundary = (p == line) || (*(p-1) == ' ') || (*(p-1) == '\t');
        if(word_boundary && *after == '=') {
            return TRUE;
        }
        p = after;
    }
    return FALSE;
}

/***************************************************************************
 *  Lookup a command_table entry by name or alias.
 *  Section headers (empty .name) are skipped.
 ***************************************************************************/
PRIVATE const sdata_desc_t *find_cli_local_command(const char *name, size_t namelen)
{
    for(const sdata_desc_t *p = command_table; p->name; p++) {
        if(empty_string(p->name)) {
            continue;
        }
        if(strlen(p->name) == namelen && strncmp(p->name, name, namelen) == 0) {
            return p;
        }
        if(p->alias) {
            for(const char **a = p->alias; *a; a++) {
                if(strlen(*a) == namelen && strncmp(*a, name, namelen) == 0) {
                    return p;
                }
            }
        }
    }
    return NULL;
}

/***************************************************************************
 *  TAB completion callback for ycli.
 *  Two branches:
 *   - '!cmd …'  → the local command_table of this gclass.
 *   - 'cmd …'   → the remote cache of the connection attached to the
 *                 currently focused display window (__top_display_window__).
 *  The remote set swaps automatically when the user switches windows.
 ***************************************************************************/
PRIVATE void cli_completion_cb(
    hgobj editline_gobj,
    const char *buf,
    editline_completions_t *lc,
    void *user_data)
{
    if(!buf) {
        return;
    }
    hgobj gobj = (hgobj)user_data;
    PRIVATE_DATA *priv = gobj ? gobj_priv_data(gobj) : NULL;

    const char *start = buf;
    while(*start == ' ' || *start == '\t') start++;
    const char *body = (*start == '*') ? start + 1 : start;
    size_t prefix_len = (size_t)(body - buf);
    char candidate[1024];

    /*----------------------------*
     *  Local '!cmd' branch
     *----------------------------*/
    if(body[0] == '!') {
        const char *after_bang = body + 1;
        size_t bang_prefix_len = prefix_len + 1;  /* keep the '!' in candidates */
        const char *first_space_local = strchr(after_bang, ' ');

        if(!first_space_local) {
            size_t token_len = strlen(after_bang);
            for(const sdata_desc_t *p = command_table; p->name; p++) {
                if(empty_string(p->name)) {
                    continue;
                }
                if(strncmp(p->name, after_bang, token_len) == 0) {
                    snprintf(candidate, sizeof(candidate), "%.*s%s",
                        (int)bang_prefix_len, buf, p->name);
                    editline_add_completion(lc, candidate, p->description);
                }
            }
            return;
        }

        size_t cmd_len = (size_t)(first_space_local - after_bang);
        const sdata_desc_t *cmd_entry = find_cli_local_command(after_bang, cmd_len);
        if(!cmd_entry || !cmd_entry->schema) {
            return;
        }
        const char *last_token = strrchr(buf, ' ');
        last_token = last_token ? last_token + 1 : buf;
        if(strchr(last_token, '=')) {
            return;
        }
        size_t ltoken_len = strlen(last_token);
        size_t head_len = (size_t)(last_token - buf);
        for(const sdata_desc_t *pp = cmd_entry->schema; pp->name; pp++) {
            if(empty_string(pp->name)) {
                continue;
            }
            if(line_has_param(body, pp->name)) {
                continue;
            }
            if(strncmp(pp->name, last_token, ltoken_len) == 0) {
                snprintf(candidate, sizeof(candidate), "%.*s%s=",
                    (int)head_len, buf, pp->name);
                editline_add_completion(lc, candidate, pp->description);
            }
        }
        return;
    }

    /*----------------------------*
     *  Remote branch
     *----------------------------*/
    if(!priv || !__top_display_window__) {
        return;
    }
    hgobj conn = gobj_read_pointer_attr(__top_display_window__, "user_data");
    if(!conn) {
        return;
    }
    char key[32];
    conn_key(conn, key, sizeof(key));
    json_t *cache = json_object_get(priv->remote_caches, key);
    if(!cache) {
        return;
    }

    const char *first_space = strchr(body, ' ');
    if(!first_space) {
        /* Completing the command name. */
        size_t token_len = strlen(body);
        const char *name;
        json_t *jn_cmd;
        json_object_foreach(cache, name, jn_cmd) {
            if(strncmp(name, body, token_len) == 0) {
                const char *desc = json_string_value(
                    json_object_get(jn_cmd, "description"));
                snprintf(candidate, sizeof(candidate), "%.*s%s",
                    (int)prefix_len, buf, name);
                editline_add_completion(lc, candidate, desc);
            }
        }
        return;
    }

    /* "<cmd> …" → complete parameter names from the cached schema. */
    size_t cmd_len = (size_t)(first_space - body);
    char cmd_name[128];
    if(cmd_len == 0 || cmd_len >= sizeof(cmd_name)) {
        return;
    }
    memcpy(cmd_name, body, cmd_len);
    cmd_name[cmd_len] = 0;

    json_t *jn_cmd = json_object_get(cache, cmd_name);
    if(!jn_cmd) {
        return;
    }
    json_t *jn_params = json_object_get(jn_cmd, "parameters");
    if(!json_is_array(jn_params)) {
        return;
    }
    const char *last_token = strrchr(buf, ' ');
    last_token = last_token ? last_token + 1 : buf;
    if(strchr(last_token, '=')) {
        return;
    }
    size_t ltoken_len = strlen(last_token);
    size_t head_len = (size_t)(last_token - buf);

    size_t idx;
    json_t *jn_p;
    json_array_foreach(jn_params, idx, jn_p) {
        const char *pname = json_string_value(
            json_object_get(jn_p, "parameter"));
        if(empty_string(pname)) {
            continue;
        }
        if(line_has_param(body, pname)) {
            continue;
        }
        if(strncmp(pname, last_token, ltoken_len) == 0) {
            const char *pdesc = json_string_value(
                json_object_get(jn_p, "description"));
            snprintf(candidate, sizeof(candidate), "%.*s%s=",
                (int)head_len, buf, pname);
            editline_add_completion(lc, candidate, pdesc);
        }
    }
}

/***************************************************************************
 *  Short labels shown inside the hint ("[param=str]", "<req=int>", ...).
 ***************************************************************************/
PRIVATE const char *short_type_label(const char *type)
{
    if(empty_string(type))                return "";
    if(strcmp(type, "string") == 0)       return "str";
    if(strcmp(type, "integer") == 0)      return "int";
    if(strcmp(type, "boolean") == 0)      return "bool";
    return type;
}

PRIVATE const char *short_dtp_label(uint8_t dtp)
{
    if(DTP_IS_STRING(dtp))  return "str";
    if(DTP_IS_BOOLEAN(dtp)) return "bool";
    if(DTP_IS_INTEGER(dtp)) return "int";
    if(DTP_IS_REAL(dtp))    return "real";
    if(DTP_IS_JSON(dtp))    return "json";
    return "";
}

/***************************************************************************
 *  Inline hint callback: after the user has typed "<cmd> ", list the
 *  remaining parameters in gray (required as <name=type>, optional as
 *  [name=type]). Params already on the line are skipped. Mirrors
 *  ycommand's hint, splitting by '!' prefix (local table) vs remote cache.
 ***************************************************************************/
PRIVATE char *cli_hints_cb(
    hgobj editline_gobj,
    const char *buf,
    int *out_color,
    int *out_bold,
    void *user_data)
{
    hgobj gobj = (hgobj)user_data;
    if(!gobj || empty_string(buf)) {
        return NULL;
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *body = buf;
    while(*body == ' ' || *body == '\t') body++;
    if(*body == '*') body++;

    BOOL is_local = (body[0] == '!');
    if(is_local) {
        body++;
    }

    const char *first_space = strchr(body, ' ');
    if(!first_space) {
        return NULL;
    }
    size_t cmd_len = (size_t)(first_space - body);
    if(cmd_len == 0) {
        return NULL;
    }

    gbuffer_t *gbuf = gbuffer_create(128, 4 * 1024);

    if(is_local) {
        const sdata_desc_t *cmd_entry = find_cli_local_command(body, cmd_len);
        if(!cmd_entry || !cmd_entry->schema) {
            gbuffer_decref(gbuf);
            return NULL;
        }
        for(const sdata_desc_t *pp = cmd_entry->schema; pp->name; pp++) {
            if(empty_string(pp->name)) {
                continue;
            }
            if(line_has_param(body, pp->name)) {
                continue;
            }
            BOOL required = (pp->flag & SDF_REQUIRED) ? TRUE : FALSE;
            gbuffer_printf(gbuf, " %c%s=%s%c",
                required ? '<' : '[',
                pp->name,
                short_dtp_label(pp->type),
                required ? '>' : ']'
            );
        }
    } else {
        if(!__top_display_window__) {
            gbuffer_decref(gbuf);
            return NULL;
        }
        hgobj conn = gobj_read_pointer_attr(__top_display_window__, "user_data");
        if(!conn) {
            gbuffer_decref(gbuf);
            return NULL;
        }
        char ckey[32];
        conn_key(conn, ckey, sizeof(ckey));
        json_t *cache = json_object_get(priv->remote_caches, ckey);
        if(!cache) {
            gbuffer_decref(gbuf);
            return NULL;
        }
        char cmd_name[128];
        if(cmd_len >= sizeof(cmd_name)) {
            gbuffer_decref(gbuf);
            return NULL;
        }
        memcpy(cmd_name, body, cmd_len);
        cmd_name[cmd_len] = 0;
        json_t *jn_cmd = json_object_get(cache, cmd_name);
        if(!jn_cmd) {
            gbuffer_decref(gbuf);
            return NULL;
        }
        json_t *jn_params = json_object_get(jn_cmd, "parameters");
        if(!json_is_array(jn_params) || json_array_size(jn_params) == 0) {
            gbuffer_decref(gbuf);
            return NULL;
        }
        size_t idx;
        json_t *jn_p;
        json_array_foreach(jn_params, idx, jn_p) {
            const char *pname = json_string_value(json_object_get(jn_p, "parameter"));
            if(empty_string(pname)) {
                continue;
            }
            if(line_has_param(body, pname)) {
                continue;
            }
            const char *ptype = json_string_value(json_object_get(jn_p, "type"));
            const char *flag = json_string_value(json_object_get(jn_p, "flag"));
            BOOL required = (flag && strstr(flag, "SDF_REQUIRED") != NULL);
            gbuffer_printf(gbuf, " %c%s=%s%c",
                required ? '<' : '[',
                pname,
                short_type_label(ptype),
                required ? '>' : ']'
            );
        }
    }

    if(gbuffer_leftbytes(gbuf) == 0) {
        gbuffer_decref(gbuf);
        return NULL;
    }
    char *hint = gbmem_strdup(gbuffer_cur_rd_pointer(gbuf));
    gbuffer_decref(gbuf);
    if(out_color) *out_color = 90;
    if(out_bold)  *out_bold  = 0;
    return hint;
}

PRIVATE void cli_free_hint_cb(char *hint, void *user_data)
{
    gbmem_free(hint);
}

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description---------- */
SDATA (DTP_STRING,      "jwt",              SDF_SECRET,                  "",         "Jwt"),
SDATA (DTP_STRING,      "display_mode",     SDF_WR|SDF_PERSIST, "table",    "Display mode: table or form"),
SDATA (DTP_STRING,      "editor",           SDF_WR|SDF_PERSIST, "vim",      "Editor"),
SDATA (DTP_JSON,        "shortkeys",        SDF_WR|SDF_PERSIST, 0,          "Shortkeys. A dict {key: command}."),
// TODO set to "1"
SDATA (DTP_BOOLEAN,     "use_ncurses",      0,                  "1",        "True to use ncurses, set False for easy testing"),

SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_KB = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"trace-kb",            "Trace keyboard codes"},
{0, 0},
};



            /******************************
             *      Framework Methods
             ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    /*
     *  `shortkeys` is DTP_JSON with a null default, so a config that never
     *  saved one arrives as json_null(), a valid pointer: `if(!...)` was
     *  dead code and the dict was never created. Ask for the SHAPE.
     */
    priv->jn_shortkeys = gobj_read_json_attr(gobj, "shortkeys");
    if(!json_is_object(priv->jn_shortkeys)) {
        json_t *jn_dict = json_object();
        gobj_write_json_attr(gobj, "shortkeys", jn_dict);
        priv->jn_shortkeys = gobj_read_json_attr(gobj, "shortkeys");
        JSON_DECREF(jn_dict);
    }
    priv->remote_caches = json_object();
    priv->pending_cache_fetches = json_object();
    priv->requests_pending = json_object();

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(use_ncurses,      gobj_read_bool_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
//     PRIVATE_DATA *priv = gobj_priv_data(gobj);
//
//     IF_EQ_SET_PRIV(timeout,         gobj_read_integer_attr)
//     END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  WARNING no decref of jn_shortkeys: gobj_read_json_attr() returns a
     *  BORROWED reference, the attr owns it. The decref that used to be here
     *  was harmless only while the guard above was dead and the value was the
     *  json_null() singleton (refcount -1); with the dict actually created it
     *  is a double free at exit.
     */
    JSON_DECREF(priv->remote_caches);
    JSON_DECREF(priv->pending_cache_fetches);
    JSON_DECREF(priv->requests_pending);
    EXEC_AND_RESET(yev_destroy_event, priv->yev_reading)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);

    /*
     *  Ncurses
     */
    if(priv->use_ncurses) {
        create_display_framework(gobj);
    }
    if(priv->gwin_stdscr) {
        gobj_start(priv->gwin_stdscr);
    }

    /*
     *  Input screen size
     */
    struct winsize winsz;
    if(ioctl(STDIN_FILENO, TIOCGWINSZ, &winsz)<0) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "ioctl() FAILED",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    if(winsz.ws_row <= 0) {
        winsz.ws_row = 1;
    }
    if(winsz.ws_col <= 0) {
        winsz.ws_col = 80;
    }

    /*
     *  History filename, for editline
     */
    char history_file[PATH_MAX];
    get_history_file(history_file, sizeof(history_file));

    /*
     *  Editline
     */
    json_t *kw_editline = json_pack("{s:s, s:s, s:b, s:s, s:s, s:i, s:i, s:I}",
        "prompt", "> ",
        "history_file", history_file,
        "use_ncurses", priv->use_ncurses,
        "bg_color", "white",
        "fg_color", "black",
        "cx", winsz.ws_col,
        "cy", winsz.ws_row,
        "subscriber", (json_int_t)(uintptr_t)gobj
    );
    priv->gobj_editline = gobj_create_service(
        "editline",
        C_EDITLINE,
        kw_editline,
        priv->gobj_editbox?priv->gobj_editbox:gobj
    );

    if(priv->gobj_editline) {
        editline_set_completion_callback(
            priv->gobj_editline, cli_completion_cb, gobj
        );
        editline_set_hints_callback(
            priv->gobj_editline, cli_hints_cb, cli_free_hint_cb, gobj
        );
        priv->tty_fd = tty_keyboard_init();
        if(priv->tty_fd < 0) {
            if(priv->gwin_stdscr) {
                gobj_stop(priv->gwin_stdscr);
                gobj_destroy(priv->gwin_stdscr);
                priv->gwin_stdscr = NULL;
                priv->gobj_toptoolbar = NULL;
                priv->gobj_workareabox = NULL;
                priv->gobj_editbox = NULL;
                priv->gobj_bottomtoolbarbox = NULL;
                priv->gobj_stsline = NULL;
                priv->gobj_editline = NULL;     // a child of the edit box
            }

            print_error(0, "\r\n\r\nCannot open a tty device. Are you in a valid login session?\r\n");
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cannot open a tty window",
                NULL
            );
            gobj_set_exit_code(-1);
            stop_services();
            return -1;
        }

        /*-------------------------------*
         *      Setup reading event
         *-------------------------------*/
        json_int_t rx_buffer_size = 1024;
        if(!priv->yev_reading) {
            priv->yev_reading = yev_create_read_event(
                yuno_event_loop(),
                yev_callback,
                gobj,
                priv->tty_fd,
                gbuffer_create(rx_buffer_size, rx_buffer_size)
            );
        }

        if(priv->yev_reading) {
            yev_set_fd(priv->yev_reading, priv->tty_fd);

            if(!yev_get_gbuf(priv->yev_reading)) {
                yev_set_gbuffer(priv->yev_reading, gbuffer_create(rx_buffer_size, rx_buffer_size));
            } else {
                gbuffer_clear(yev_get_gbuf(priv->yev_reading));
            }

            yev_start_event(priv->yev_reading);
        }

        if(!gobj_is_running(priv->gobj_editline)) {
            gobj_start(priv->gobj_editline);
        }
    }

    msg2statusline(gobj, 0, "Wellcome to Yuneta. Type help for assistance.");
    SetDefaultFocus(priv->gobj_editline);

    if(priv->use_ncurses && priv->gobj_workareabox) {
        /*
         *  Create display window of console
         */
        hgobj wn_disp = create_display_window(gobj, "console", 0);
        /*
         *  Each display window has a gobj to send the commands (saved in user_data).
         *  For console window his gobj is this gobj
         */
        gobj_write_pointer_attr(wn_disp, "user_data", gobj);
        gobj_write_pointer_attr(gobj, "user_data", wn_disp);

        /*
         *  Create button window of console (right now implemented as static window)
         */
        create_static(gobj, "console", 0);
    }

    set_top_window(gobj, "console");

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    // TODO destroy agent's windows
    destroy_display_window(gobj, "console");
    destroy_static(gobj, "console");

    if(priv->file_saving_output) {
        fclose(priv->file_saving_output);
        priv->file_saving_output = 0;
    }

    try_to_stop_yevents(gobj);

    gobj_stop_tree(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method inject_event
 ***************************************************************************/
PRIVATE int mt_inject_event(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    // TODO esto se usa??
    // Por aquí entran eventos que no están definidos en el automata
    // En ac_agent_response se displaya kw
    return ac_agent_response(gobj, event, kw, src);
}




            /***************************
             *      Commands
             ***************************/




PRIVATE char agent_config[]= "\
{                                               \n\
    'name': '(^^__service_name__^^)',           \n\
    'gclass': 'C_IEVENT_CLI',                   \n\
    'priority': 2,                              \n\
    'as_service': true,                         \n\
    'kw': {                                     \n\
        'jwt': '(^^__jwt__^^)',                         \n\
        'remote_yuno_name': '(^^__remote_yuno_name__^^)',      \n\
        'remote_yuno_role': '(^^__remote_yuno_role__^^)',      \n\
        'remote_yuno_service': '(^^__remote_yuno_service__^^)' \n\
    },                                          \n\
    'children': [                                 \n\
        {                                               \n\
            'name': 'agent_client',                    \n\
            'gclass': 'C_IOGATE',                         \n\
            'kw': {                                     \n\
            },                                          \n\
            'children': [                                 \n\
                {                                               \n\
                    'name': 'agent_client',                    \n\
                    'gclass': 'C_CHANNEL',                        \n\
                    'kw': {                                     \n\
                    },                                          \n\
                    'children': [                                 \n\
                        {                                               \n\
                            'name': 'agent_client',                    \n\
                            'gclass': 'C_WEBSOCKET',                     \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'agent_client',         \n\
                                    'gclass': 'C_TCP',              \n\
                                    'kw': {                         \n\
                                        'url':'(^^__url__^^)',      \n\
                                        'crypto': %s                \n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                       \n\
                    ]                                           \n\
                }                                               \n\
            ]                                           \n\
        }                                               \n\
    ]                                           \n\
}                                               \n\
";

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_connect(hgobj gobj, const char *command, json_t *kw, hgobj src)
{
    static int n_agent = 0;
    const char *url = kw_get_str(gobj, kw, "url", "", 0);
    const char *jwt = gobj_read_str_attr(gobj, "jwt");
    const char *yuno_name = kw_get_str(gobj, kw, "yuno_name", "", 0);
    const char *yuno_role = kw_get_str(gobj, kw, "yuno_role", "", 0);
    const char *yuno_service = kw_get_str(gobj, kw, "service", "", 0);
    const char *service_name = url;

    hgobj gobj_agent = gobj_find_service(url, 0);
    if(gobj_agent) {
        n_agent++;
        static char url_[NAME_MAX];
        snprintf(url_, sizeof(url_), "%s-%d", url, n_agent);
        service_name = url_;
    }

    /*
     *  Each display window has a gobj to send the commands (saved in user_data).
     *  For external agents create a filter-chain of gobjs
     */
    json_t * jn_config_variables = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s}",
        "__service_name__", service_name,
        "__jwt__", jwt,
        "__url__", url,
        "__remote_yuno_name__", yuno_name,         // remote
        "__remote_yuno_role__", yuno_role,         // remote
        "__remote_yuno_service__", yuno_service    // remote
    );

    /*
     *  Get schema to select tls or not
     */
    char schema[20]={0}, host[120]={0}, port[40]={0};
    if(parse_url(
        gobj,
        url,
        schema,
        sizeof(schema),
        host, sizeof(host),
        port, sizeof(port),
        0, 0,
        0, 0,
        FALSE
    )<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "parse_http_url() FAILED",
            "url",          "%s", url,
            NULL
        );
    }

    /*
     *  The crypto config is a JSON object: it cannot travel through the
     *  (^^var^^) substitution (string-only), so embed it as JSON text.
     *
     *  ssl_server_name is for the agent, which serves one long-life
     *  certificate of its own (CN yuneta_agent.yuneta.io) on every node:
     *  without it, the name never matches the host dialed and the
     *  handshake is rejected.
     */
    json_t *jn_crypto = json_object();
    if(kw_get_bool(gobj, kw, "ssl_allow_insecure_client", 0, 0)) {
        json_object_set_new(jn_crypto, "ssl_allow_insecure_client", json_true());
    } else {
        const char *trusted = kw_get_str(gobj, kw, "ssl_trusted_certificate", "", 0);
        if(!empty_string(trusted)) {
            json_object_set_new(jn_crypto, "ssl_trusted_certificate", json_string(trusted));
        }
        const char *server_name = kw_get_str(gobj, kw, "ssl_server_name", "", 0);
        if(!empty_string(server_name)) {
            json_object_set_new(jn_crypto, "ssl_server_name", json_string(server_name));
        }
        if(kw_get_bool(gobj, kw, "ssl_use_system_ca", 1, 0)) {
            json_object_set_new(jn_crypto, "ssl_use_system_ca", json_true());
        }
    }
    char *crypto_str = json_dumps(jn_crypto, JSON_COMPACT|JSON_ENCODE_ANY);
    JSON_DECREF(jn_crypto)

    char agent_config_built[8*1024];
    snprintf(agent_config_built, sizeof(agent_config_built),
        agent_config, crypto_str? crypto_str : "{}"
    );
    GBMEM_FREE(crypto_str)

    hgobj gobj_remote_agent = gobj_create_tree(
        gobj,
        agent_config_built,
        jn_config_variables
    );

    gobj_start_tree(gobj_remote_agent);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Connecting to %s...", url),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
/*
PRIVATE json_t *cmd_disconnect(hgobj gobj, const char *command, json_t *kw)
{
    const char *agent = kw_get_str(gobj, kw, "agent", 0, 0);

    hgobj gobj_router = gobj_find_service("router", FALSE);
    json_t *kw_route = json_pack("{s:s}",
        "name", agent
    );
    json_t *jn_resp;
    if(gobj_send_event(gobj_router, EV_DEL_STATIC_ROUTE, kw_route, gobj)<0) {
         jn_resp = json_sprintf("Agent '%s' NOT FOUND.", agent);
    } else {
         jn_resp = json_sprintf("Disconnecting from %s...", agent);
    }

    KW_DECREF(kw);
    return jn_resp;
}
*/

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE char *get_primary_ip(hgobj gobj, char *bf, int bfsize)
{
    json_t *webix = gobj_stats(gobj_yuno(), "ifs", 0, gobj);
    int result = (int)kw_get_int(gobj, webix, "result", -1, 0);
    json_t *jn_data = kw_get_list(gobj, webix, "data", 0, 0);

    if(result!=0 || json_array_size(jn_data)==0) {
        snprintf(bf, bfsize, "%s", "?.?.?.?");
        JSON_DECREF(webix);
        return bf;
    }
    int idx;
    json_t *jn_value;
    json_array_foreach(jn_data, idx, jn_value) {
        BOOL is_internal = kw_get_bool(gobj, jn_value, "is_internal", 1, 0);
        if(is_internal) {
            continue;
        }
        const char *ip_v4 = kw_get_str(gobj, jn_value, "ip-v4", "", 0);
        if(empty_string(ip_v4)) {
            continue;
        }
        snprintf(bf, bfsize, "%s", ip_v4);
        break;
    }
    JSON_DECREF(webix);
    return bf;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_open_log(hgobj gobj, const char *command, json_t *kw, hgobj src)
{
    const char *url = kw_get_str(gobj, kw, "url", "", 0);
    char temp[80];
    if(empty_string(url)) {
        char ip[30];
        snprintf(temp, sizeof(temp), "udp://%s:1994", get_primary_ip(gobj, ip, sizeof(ip)));
        url = temp;
    }
    /*
     *  Create display window of external agent
     */
    hgobj wn_disp = get_display_window(gobj, url);
    if(wn_disp) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("Log server at %s already opened.", url),
            0,
            0,
            kw
        );
    }
    wn_disp = create_display_window(gobj, url, 0);

    json_t *kw_gss_udps = json_pack("{s:s}",
        "url", url
    );
    hgobj gobj_gss_udp_s = gobj_create("", C_GSS_UDP_S, kw_gss_udps, wn_disp);
    if(!gobj_gss_udp_s) {
        gobj_destroy(wn_disp);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("Log server at %s failed to open.", url),
            0,
            0,
            kw
        );
    }
    gobj_start(gobj_gss_udp_s);

    /*
     *  Create button window of console (right now implemented as static window)
     */
    create_static(gobj, url, 0);
    set_top_window(gobj, url);

    gobj_write_pointer_attr(wn_disp, "user_data", gobj_gss_udp_s);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Log server at %s.", url),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_quit(hgobj gobj, const char *command, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    gobj_send_event(gobj, EV_QUIT, kw, gobj);
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Exiting..."),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_display_mode(hgobj gobj, const char *command, json_t *kw, hgobj src)
{
    const char *_mode[] = {"table", "form", 0};
    const char *display_mode = kw_get_str(gobj, kw, "mode", "", 0);
    if(!empty_string(display_mode)) {
        if(str_in_list(_mode, display_mode, TRUE)) {
            gobj_write_str_attr(gobj, "display_mode", display_mode);
            gobj_save_persistent_attrs(gobj, json_string("display_mode"));
        }
    }

    display_mode = gobj_read_str_attr(gobj, "display_mode");

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Mode '%s'.", display_mode),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_editor(hgobj gobj, const char *command, json_t *kw, hgobj src)
{
    const char *editor = kw_get_str(gobj, kw, "editor", "", 0);
    if(!empty_string(editor)) {
        gobj_write_str_attr(gobj, "editor", editor);
        gobj_save_persistent_attrs(gobj, json_string("editor"));
    }

    editor = gobj_read_str_attr(gobj, "editor");

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Editor '%s'.", editor),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_refresh(hgobj gobj, const char *command, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event_to_children_tree(priv->gwin_stdscr, EV_PAINT, kw_incref(kw), gobj);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Done!"),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_open_output(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *filename = kw_get_str(gobj, kw, "filename", "", 0);
    if(!empty_string(filename)) {
        if(priv->file_saving_output) {
            fclose(priv->file_saving_output);
        }
        priv->file_saving_output = open_file_to_write(filename, 0666 & ~umask_of_children());   // the umask of its user
    } else {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What file?"),
            0,
            0,
            kw
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Done!"),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_close_output(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->file_saving_output) {
        fclose(priv->file_saving_output);
        priv->file_saving_output = 0;
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Done!"),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_add_shortkey(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!json_is_object(priv->jn_shortkeys)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("Shortkeys dict NULL"),
            0,
            0,
            kw
        );
    }

    const char *key = kw_get_str(gobj, kw, "key", 0, 0);
    const char *command = kw_get_str(gobj, kw, "command", 0, 0);
    if(empty_string(key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What key?"),
            0,
            0,
            kw
        );
    }
    if(empty_string(command)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What command?"),
            0,
            0,
            kw
        );
    }

    json_object_set_new(priv->jn_shortkeys, key, json_string(command));
    gobj_save_persistent_attrs(gobj, json_string("shortkeys"));

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Done! \"%s\": \"%s\"", key, command),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_remove_shortkey(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!json_is_object(priv->jn_shortkeys)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("Shortkeys dict NULL"),
            0,
            0,
            kw
        );
    }

    const char *key = kw_get_str(gobj, kw, "key", 0, 0);
    if(empty_string(key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What key?"),
            0,
            0,
            kw
        );
    }

    if(!kw_has_key(priv->jn_shortkeys, key)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("Key '%s' not found.", key),
            0,
            0,
            kw
        );
    } else {
        json_object_del(priv->jn_shortkeys, key);
    }
    gobj_save_persistent_attrs(gobj, json_string("shortkeys"));

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("Done!"),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_shortkey(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!json_is_object(priv->jn_shortkeys)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("Shortkeys dict NULL"),
            0,
            0,
            kw
        );
    }

    JSON_INCREF(priv->jn_shortkeys);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        priv->jn_shortkeys,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_history(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *filter = kw_get_str(gobj, kw, "command", 0, 0);
    json_t *jn_data = json_array();

    /* Live in-memory history with 1-based indices, mirroring ycommand's
     * `history` output — the indices match the `!N` bang expansion
     * performed up in ac_command. */
    if(priv->gobj_editline) {
        int n = editline_history_count(priv->gobj_editline);
        char line[1100];
        for(int i = 1; i <= n; i++) {
            const char *h = editline_history_get(priv->gobj_editline, i);
            if(!h || !*h) {
                continue;
            }
            if(!empty_string(filter) && !strstr(h, filter)) {
                continue;
            }
            snprintf(line, sizeof(line), "%5d  %s", i, h);
            json_array_append_new(jn_data, json_string(line));
        }
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_data,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_clear_history(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gobj_send_event(priv->gobj_editline, EV_CLEAR_HISTORY, 0, gobj);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("History cleared.\n"),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_do_authenticate_task(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*-----------------------------*
     *      Get parameters
     *-----------------------------*/
    const char *issuer = kw_get_str(gobj, kw, "issuer", "", 0);
    const char *token_endpoint = kw_get_str(gobj, kw, "token_endpoint", "", 0);
    const char *end_session_endpoint = kw_get_str(gobj, kw, "end_session_endpoint", "", 0);
    const char *user_id = kw_get_str(gobj, kw, "user_id", "", 0);
    const char *user_passw = kw_get_str(gobj, kw, "user_passw", "", 0);
    const char *client_id = kw_get_str(gobj, kw, "client_id", "", 0);

    if(empty_string(issuer) && empty_string(token_endpoint)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What IdP? (set --issuer, or --token-endpoint and --end-session-endpoint)"),
            0,
            0,
            kw
        );
    }
    if(empty_string(client_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What client_id? (OAuth2 client_id)"),
            0,
            0,
            kw
        );
    }
    if(empty_string(user_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What user_id? (OAuth2 User Id)"),
            0,
            0,
            kw
        );
    }
    if(empty_string(user_passw)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("What user_passw? (OAuth2 User Password)"),
            0,
            0,
            kw
        );
    }

    /*-----------------------------*
     *      Create the task
     *-----------------------------*/
    hgobj gobj_task = gobj_find_service("task-authenticate", FALSE);
    if(!gobj_task) {
        json_t *kw_task = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:o}",
            "issuer", issuer,
            "token_endpoint", token_endpoint,
            "end_session_endpoint", end_session_endpoint,
            "user_id", user_id,
            "user_passw", user_passw,
            "client_id", client_id,
            "crypto", json_pack("{s:b}", "ssl_use_system_ca", 1)
        );
        gobj_task = gobj_create_service("task-authenticate", C_TASK_AUTHENTICATE, kw_task, gobj);
    } else {
        gobj_write_str_attr(gobj_task, "issuer", issuer);
        gobj_write_str_attr(gobj_task, "token_endpoint", token_endpoint);
        gobj_write_str_attr(gobj_task, "end_session_endpoint", end_session_endpoint);
        gobj_write_str_attr(gobj_task, "user_id", user_id);
        gobj_write_str_attr(gobj_task, "user_passw", user_passw);
        gobj_write_str_attr(gobj_task, "client_id", client_id);
    }
    if(gobj_task) {
        gobj_subscribe_event(gobj_task, EV_ON_TOKEN, 0, gobj);
        gobj_set_volatil(gobj_task, TRUE); // auto-destroy

        /*-----------------------*
         *      Start task
         *-----------------------*/
        gobj_start(gobj_task);
    }

    KW_DECREF(kw);
    return 0;
}




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int yev_callback(yev_event_h yev_event)
{
    if(!yev_event) {
        /*
         *  It's the timeout
         */
        return 0;
    }

    hgobj gobj = yev_get_gobj(yev_event);

    uint32_t trace_level = gobj_trace_level(gobj);
    int trace = trace_level & TRACE_URING;
    if(trace) {
        json_t *jn_flags = bits2jn_strlist(yev_flag_strings(), yev_get_flag(yev_event));
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_YEV_LOOP,
            "msg",          "%s", "yev callback",
            "msg2",         "%s", "🌐🌐💥 yev callback",
            "event type",   "%s", yev_event_type_name(yev_event),
            "state",        "%s", yev_get_state_name(yev_event),
            "result",       "%d", yev_get_result(yev_event),
            "sres",         "%s", (yev_get_result(yev_event)<0)? strerror(-yev_get_result(yev_event)):"",
            "flag",         "%j", jn_flags,
            "p",            "%p", yev_event,
            "fd",           "%d", yev_get_fd(yev_event),
            "gbuffer",      "%p", yev_get_gbuf(yev_event),
            NULL
        );
        json_decref(jn_flags);
    }

    yev_state_t yev_state = yev_get_state(yev_event);

    switch(yev_get_type(yev_event)) {
        case YEV_READ_TYPE:
            {
                if(yev_state == YEV_ST_IDLE) {
                    /*
                     *  yev_get_gbuf(yev_event) can be null if yev_stop_event() was called
                     */
                    int ret = 0;

                    ret = on_read_cb(gobj, yev_get_gbuf(yev_event));

                    /*
                     *  Clear buffer, re-arm read
                     *  Check ret is 0 because the EV_RX_DATA could provoke
                     *      stop or destroy of gobj
                     *      or order to disconnect (EV_DROP)
                     *  If try_to_stop_yevents() has been called (mt_stop, EV_DROP,...)
                     *      this event will be in stopped state.
                     *  If it's in idle then re-arm
                     */
                    if(ret == 0 && yev_event_is_idle(yev_event)) {
                        gbuffer_clear(yev_get_gbuf(yev_event));
                        yev_start_event(yev_event);
                    }

                } else {
                    /*
                     *  Disconnected
                     */
                    gobj_log_set_last_message("%s", strerror(-yev_get_result(yev_event)));

                    if(trace) {
                        gobj_log_debug(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                            "msg",          "%s", "read FAILED",
                            "errno",        "%d", -yev_get_result(yev_event),
                            "strerror",     "%s", strerror(-yev_get_result(yev_event)),
                            "p",            "%p", yev_event,
                            "fd",           "%d", yev_get_fd(yev_event),
                            NULL
                        );
                    }
                    stop_services();
                }
            }
            break;

        default:
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "TCP: event type NOT IMPLEMENTED",
                "msg2",         "%s", "🌐TCP: event type NOT IMPLEMENTED",
                "url",          "%s", gobj_read_str_attr(gobj, "url"),
                "remote-addr",  "%s", gobj_read_str_attr(gobj, "peername"),
                "local-addr",   "%s", gobj_read_str_attr(gobj, "sockname"),
                "event_type",   "%s", yev_event_type_name(yev_event),
                "p",            "%p", yev_event,
                NULL
            );
            break;
    }

    return 0;
}

/***************************************************************************
 *  Stop all events, is someone is running go to WAIT_STOPPED else STOPPED
 *  IMPORTANT this is the only place to set ST_WAIT_STOPPED state
 ***************************************************************************/
PRIVATE void try_to_stop_yevents(hgobj gobj)  // IDEMPOTENT
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL to_wait_stopped = FALSE;

    if(gobj_current_state(gobj)==ST_STOPPED) {
        gobj_set_exit_code(-1);
        stop_services();
        return;
    }

    uint32_t trace_level = gobj_trace_level(gobj);
    if(trace_level & TRACE_URING) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_YEV_LOOP,
            "msg",          "%s", "try_to_stop_yevents",
            "msg2",         "%s", "🟥🟥 try_to_stop_yevents",
            "gobj_",        "%s", gobj?gobj_short_name(gobj):"",
            NULL
        );
    }

    if(priv->tty_fd > 0) {
        if(trace_level & TRACE_URING) {
            gobj_log_debug(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_YEV_LOOP,
                "msg",          "%s", "close socket fd_clisrv",
                "msg2",         "%s", "💥🟥 close socket fd_clisrv",
                "fd",           "%d", priv->tty_fd ,
                NULL
            );
        }

        close(priv->tty_fd);
        priv->tty_fd = -1;
    }

    if(priv->yev_reading) {
        if(!yev_event_is_stopped(priv->yev_reading)) {
            yev_stop_event(priv->yev_reading);
            if(!yev_event_is_stopped(priv->yev_reading)) {
                to_wait_stopped = TRUE;
            }
        }
    }

    if(to_wait_stopped) {
        gobj_change_state(gobj, ST_WAIT_STOPPED);
    } else {
        gobj_change_state(gobj, ST_STOPPED);
        gobj_set_exit_code(-1);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE keytable_t *event_by_key(keytable_t *keytable, uint8_t kb[8])
{
    for(int i=0; keytable[i].event!=0; i++) {
        if(memcmp(kb, keytable[i].keycode, strlen((const char *)keytable[i].keycode))==0) {
            return &keytable[i];
        }
    }
    return 0;
}

/***************************************************************************
 *  process read
 ***************************************************************************/

/*--------------------------------------------------------------*
 *  Parse xterm SGR mouse: ESC [ < b ; x ; y (M|m)
 *  Returns 1 if parsed, 0 otherwise. Sets *used to bytes consumed.
 *--------------------------------------------------------------*/
// PRIVATE int try_parse_mouse_sgr(
//     const char *buf,
//     size_t len,
//     int *b,
//     int *x,
//     int *y,
//     int *is_press,
//     size_t *used
// )
// {
//     if(len < 6) {
//         return 0;
//     }
//     if(!(buf[0]==0x1B && buf[1]=='[' && buf[2]=='<')) {
//         return 0;
//     }
//     size_t i = 3;
//     int v[3] = {0,0,0};
//     for(int k=0; k<3; k++) {
//         int got = 0;
//         int val = 0;
//         while(i < len && buf[i]>='0' && buf[i]<='9') {
//             val = val*10 + (buf[i]-'0');
//             i++;
//             got = 1;
//         }
//         if(!got) {
//             return 0;
//         }
//         v[k] = val;
//         if(k<2) {
//             if(i>=len || buf[i]!=';') {
//                 return 0;
//             }
//             i++;
//         }
//     }
//     if(i >= len) {
//         return 0;
//     }
//     char act = buf[i++];
//     if(act!='M' && act!='m') {
//         if(i < len && (buf[i]=='M' || buf[i]=='m')) {
//             act = buf[i++];
//         } else {
//             return 0;
//         }
//     }
//     *b = v[0];
//     *x = v[1];
//     *y = v[2];
//     *is_press = (act=='M');
//     *used = i;
//     return 1;
// }

PRIVATE int process_read(hgobj gobj, char *base, size_t nread)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(base[0] == 3) {
        if(!priv->on_mirror_tty) {
            yuno_shutdown();
            return -1;
        }
    }

    // Original code V6
    if(nread > 8) {
        // It must be the mouse cursor
        char *p = strchr(base+1, 0x1B);
        if(p) {
            *p = 0;
            nread = (int)(p - base);
            if(gobj_trace_level(gobj) & (TRACE_KB)) {
                gobj_trace_dump(
                    gobj,
                    base,
                    nread,
                    "REDUCE!"
                );
            }
        }
    }

    // /* Handle possibly multiple mouse packets in this chunk (SGR 1006).
    //  * Wheel → send Scroll Line events to the top display window.
    //  * Other mouse packets (click/move) are ignored here (consumed).
    //  */
    // while(nread >= 6 && base[0]==0x1B && base[1]=='[' && base[2]=='<') {
    //     int b = 0;
    //     int x = 0;
    //     int y = 0;
    //     int is_press = 0; /* unused for wheel */
    //     size_t used = 0;
    //
    //     if(!try_parse_mouse_sgr(base, nread, &b, &x, &y, &is_press, &used)) {
    //         break;
    //     }
    //
    //     if(b & 64) {
    //         /* Wheel: bit 0 is direction (0=up, 1=down); modifiers may be OR’ed in. */
    //         int dir = (b & 1) ? -1 : +1;
    //
    //         hgobj dst = __top_display_window__; /* scroll the visible output window */
    //         if(dst) {
    //             const char *ev = (dir > 0) ? EV_SCROLL_LINE_UP : EV_SCROLL_LINE_DOWN;
    //             gobj_send_event(dst, ev, 0, gobj);
    //         }
    //
    //         base  += used;
    //         nread -= used;
    //         continue;
    //     }
    //
    //     /* Not a wheel packet (click/move): consume silently and continue. */
    //     base  += used;
    //     nread -= used;
    // }

    // /* Handle possibly multiple mouse packets in this chunk (SGR 1006) */
    // while(nread >= 6 && base[0]==0x1B && base[1]=='[' && base[2]=='<') {
    //     int b = 0;
    //     int x = 0;
    //     int y = 0;
    //     int is_press = 0;
    //     size_t used = 0;
    //     if(!try_parse_mouse_sgr(base, nread, &b, &x, &y, &is_press, &used)) {
    //         break;
    //     }
    //
    //     /* xterm button codes:
    //      * low 2 bits: 0=L,1=M,2=R ; +32=motion ; +64=wheel (64=up,65=down common)
    //      */
    //     int wheel = 0;
    //     if(b & 64) {
    //         /* Most terminals: 64=wheel up, 65=wheel down */
    //         wheel = (b==64) ? +1 : (b==65) ? -1 : 0;
    //     }
    //
    //     hgobj dst_gobj = GetFocus(); /* route to focused widget/window manager */
    //     if(dst_gobj) {
    //         if(wheel != 0) {
    //             /* Wheel → scroll line up/down (requested) */
    //             const char *ev = (wheel > 0) ? EV_SCROLL_LINE_UP : EV_SCROLL_LINE_DOWN;
    //             gobj_send_event(dst_gobj, ev, 0, gobj);
    //         } else {
    //             const char *type = is_press ? "down" : "up";
    //             if(b & 32) {
    //                 type = "move";
    //             }
    //             int button = (b & 3); /* 0=L,1=M,2=R */
    //             json_t *kw = json_pack(
    //                 "{s:i,s:i,s:i,s:s}",
    //                 "x", x,
    //                 "y", y,
    //                 "button", button,
    //                 "type", type
    //             );
    //             gobj_send_event(dst_gobj, EV_MOUSE, kw, gobj);
    //         }
    //     }
    //
    //     base  += used;
    //     nread -= used;
    // }

    uint8_t b[8] = {0}; // To search keys in keytable
    memmove(b, base, MIN(sizeof(b), nread));

    do {
        if(priv->on_mirror_tty) {
            hgobj gobj_cmd = gobj_read_pointer_attr(gobj, "gobj_connector");

            gbuffer_t *gbuf2 = gbuffer_create(nread, nread);
            gbuffer_append(gbuf2, base, nread);
            gbuffer_t *gbuf_content64 = gbuffer_encode_base64(
                gbuf2 // owned
            );
            char *content64 = gbuffer_cur_rd_pointer(gbuf_content64);

            json_t *kw_command = json_pack("{s:s, s:s, s:s}",
                "name", priv->mirror_tty_name,
                "agent_id", priv->mirror_tty_uuid,
                "content64", content64
            );

            json_decref(gobj_command(gobj_cmd, "write-tty", kw_command, gobj));

            GBUFFER_DECREF(gbuf_content64)
            break;
        }

        /*
         *  Level 1, window management functions
         */
        struct keytable_s *kt = event_by_key(keytable1, b);
        if(kt) {
            const char *dst = kt->dst_gobj;
            const char *event = kt->event;

            hgobj dst_gobj = gobj_find_service(dst, FALSE);
            if(!dst_gobj) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "service gobj NOT FOUND",
                    "service",      "%s", dst,
                    NULL
                );
            } else {
                event_type_t *event_type = gobj_event_type_by_name(dst_gobj, event);
                if(event_type) {
                    gobj_send_event(dst_gobj, event_type->event_name, 0, gobj);
                } else {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "event NOT FOUND",
                        "service",      "%s", gobj_short_name(dst_gobj),
                        "event",        "%s", event,
                        NULL
                    );
                }
            }
            return 0;
        }

        /*
         *  Level 2, top window or editline functions
         */
        kt = event_by_key(keytable2, b);
        if(kt) {
            const char *dst = kt->dst_gobj;
            const char *event = kt->event;

            hgobj dst_gobj;
            if(!empty_string(dst)) {
                if(strcmp(dst, "__top_display_window__")==0) {
                    dst_gobj = __top_display_window__;
                } else {
                    dst_gobj = gobj_find_service(dst, FALSE);
                }
            } else {
                dst_gobj = GetFocus();
            }
            if(!dst_gobj) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "service gobj NOT FOUND",
                    "service",       "%s", dst,
                    NULL
                );
            } else {
                event_type_t *event_type = gobj_event_type_by_name(dst_gobj, event);
                if(event_type) {
                    gobj_send_event(dst_gobj, event_type->event_name, 0, gobj);
                    if(event_type->event_name == EV_EDITLINE_DEL_LINE) {
                        msg2statusline(gobj, 0, "%s", "");
                        /* msg2statusline wrefresh's the status line and
                         * steals the terminal cursor; repaint the editline
                         * so the caret lands back on the input row. */
                        gobj_send_event(priv->gobj_editline, EV_PAINT,
                            json_object(), gobj);
                    }
                } else {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "event NOT FOUND",
                        "service",      "%s", gobj_short_name(dst_gobj),
                        "event",        "%s", event,
                        NULL
                    );
                }
            }
            return 0;
        }

        /*
         *  Level 3, chars to window with focus
         */
        if(base[0] >= 0x20 && base[0] < 0x7f) {
            // No pases escapes ni utf8
            gbuffer_t *gbuf2 = gbuffer_create(nread, nread);
            gbuffer_append(gbuf2, base, nread);

            json_t *kw_keychar = json_pack("{s:I}",
                "gbuffer", (json_int_t)(uintptr_t)gbuf2
            );

            // Only one editline, SetFocus has no sense by now
            gobj_send_event(priv->gobj_editline, EV_KEYCHAR, kw_keychar, gobj);
        }

    } while(0);

    return 0;
}

/***************************************************************************
 *  on read callback
 ***************************************************************************/
PRIVATE int on_read_cb(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t nread = gbuffer_leftbytes(gbuf);
    char *base = gbuffer_cur_rd_pointer(gbuf);

    if(nread == 0) {
        // Yes, sometimes arrive with nread 0.
        return 0;
    }

    if(gobj_trace_level(gobj) & (TRACE_KB)) {
        gobj_trace_dump(
            gobj,
            base,
            nread,
            "on_read_cb"
        );
    }

    if(!priv->use_ncurses) {
        /*
         *  Testing mode using CLion
         */
        for(int i=0; i<nread; i++) {
            if(base[i]==0x0A) {
                base[i]=0x0D;
            }
            process_read(gobj, base+i, 1);
        }
    } else {
        process_read(gobj, base, nread);
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE char *get_history_file(char *bf, int bfsize)
{
    char *home = getenv("HOME");
    memset(bf, 0, bfsize);
    if(home) {
        if(!build_path(bf, bfsize, home, ".yuneta", NULL)) {
            *bf = 0;
            return bf; // Error already logged
        }
        mkdir(bf, 0700);
        if(!build_path(bf, bfsize, home, ".yuneta", "history.txt", NULL)) {
            *bf = 0;
            return bf; // Error already logged
        }
    }
    return bf;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_display_framework(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gwin_stdscr = gobj_create("ycli", C_WN_STDSCR, 0, gobj);
    if(!priv->gwin_stdscr) {
        return -1;
    }

    /*---------------------------------*
     *  Layout stdscr
     *---------------------------------*/
    json_t *kw_layout  = json_pack(
        "{s:s, s:s, s:s}",
        "layout_type", "vertical",
        "bg_color", "black",
        "fg_color", "white"
    );
    hgobj gobj_layout = gobj_create(
        "layout",
        C_WN_LAYOUT,
        kw_layout,
        priv->gwin_stdscr
    );

    /*---------------------------------*
     *  Top toolbar
     *---------------------------------*/
    json_t *kw_toptoolbarbox  = json_pack(
        "{s:s, s:s, s:i, s:i}",
        "bg_color", "cyan",
        "fg_color", "white",
        "w", 0,
        "h", 1
    );
    hgobj gobj_toptoolbarbox = gobj_create(
        "toptoolbarbox",
        C_WN_BOX,
        kw_toptoolbarbox,
        gobj_layout
    );
    json_t *kw_toptoolbar  = json_pack(
        "{s:s, s:s, s:s}",
        "layout_type", "horizontal",
        "bg_color", "cyan",
        "fg_color", "black"
    );
    priv->gobj_toptoolbar = gobj_create(
        "toptoolbar",
        C_WN_TOOLBAR,
        kw_toptoolbar,
        gobj_toptoolbarbox
    );

    /*---------------------------------*
     *  Work area
     *---------------------------------*/
    json_t *kw_workareabox = json_pack(
        "{s:s, s:s, s:i, s:i}",
        "bg_color", "black",
        "fg_color", "white",
        "w", 0,
        "h", -1
    );
    priv->gobj_workareabox = gobj_create(
        "workareabox",
        C_WN_BOX,
        kw_workareabox,
        gobj_layout
    );

    /*---------------------------------*
     *  Edit line box
     *---------------------------------*/
    json_t *kw_editbox = json_pack(
        "{s:s, s:s, s:i, s:i}",
        "bg_color", "gray",
        "fg_color", "black",
        "w", 0,
        "h", 1
    );
    priv->gobj_editbox = gobj_create(
        "editbox",
        C_WN_BOX,
        kw_editbox,
        gobj_layout
    );

    /*---------------------------------*
     *  Bottom toolbar
     *---------------------------------*/
    json_t *kw_bottomtoolbarbox  = json_pack(
        "{s:s, s:s, s:i, s:i}",
        "bg_color", "yellow",
        "fg_color", "black",
        "w", 0,
        "h", 1
    );
    priv->gobj_bottomtoolbarbox = gobj_create(
        "bottomtoolbarbox",
        C_WN_BOX,
        kw_bottomtoolbarbox,
        gobj_layout
    );
    json_t *kw_stsline = json_pack(
        "{s:s, s:s}",
        "bg_color", "yellow",
        "fg_color", "black"
    );
    priv->gobj_stsline = gobj_create(
        "stsline",
        C_WN_STSLINE,
        kw_stsline,
        priv->gobj_bottomtoolbarbox
    );

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hgobj create_display_window(hgobj gobj, const char *name, json_t *kw_display_window)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_workareabox) {
        return NULL;
    }
    if(!kw_display_window) {
        kw_display_window = json_pack(
            "{s:s, s:s}",
            "bg_color", "black",
            "fg_color", "white"
        );
    }
    hgobj wn_display = gobj_create(
        name,
        C_WN_LIST,
        kw_display_window,
        priv->gobj_workareabox
    );
    gobj_start(wn_display);

    return wn_display;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hgobj get_display_window(hgobj gobj, const char* name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_workareabox) {
        return NULL;
    }
    hgobj gobj_display = gobj_child_by_name(priv->gobj_workareabox, name);
    return gobj_display;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int destroy_display_window(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_workareabox) {
        gobj_destroy_named_children(
            priv->gobj_workareabox,
            name
        );
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hgobj create_static(hgobj gobj, const char *name, json_t *kw_static)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_toptoolbar) {
        return NULL;
    }

    char sname[32];
    snprintf(sname, sizeof(sname), " %s ", name);

    if(!kw_static) {
        kw_static = json_pack(
            "{s:s, s:s, s:s, s:i, s:i}",
            "bg_color", "cyan",
            "fg_color", "black",
            "text", sname,
            "w", strlen(sname),
            "h", 1
        );
    }
    hgobj wn_static = gobj_create(
        name,
        C_WN_STATIC,
        kw_static,
        priv->gobj_toptoolbar
    );
    gobj_start(wn_static);

    return wn_static;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int destroy_static(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_toptoolbar) {
        gobj_destroy_named_children(
            priv->gobj_toptoolbar,
            name
        );
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_top_window(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char prompt[32];

    if(!priv->gobj_workareabox) {
        snprintf(prompt, sizeof(prompt), "%s> ", name);
        gobj_write_str_attr(priv->gobj_editline, "prompt", prompt);
        SetFocus(priv->gobj_editline);
        return 0;
    }

    hgobj gobj_display = gobj_child_by_name(priv->gobj_workareabox, name);
    if(gobj_display) {
        gobj_send_event(gobj_display, EV_SET_TOP_WINDOW, 0, gobj);
        __top_display_window__ = gobj_display;

        json_t *kw_sel = json_pack("{s:s}",
            "selected", name
        );
        gobj_send_event(priv->gobj_toptoolbar, EV_SET_SELECTED_BUTTON, kw_sel, gobj);
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gobj_child_by_name() FAILED",
            "name",         "%s", name,
            NULL
        );
    }

    snprintf(prompt, sizeof(prompt), "%s> ", name);
    gobj_write_str_attr(priv->gobj_editline, "prompt", prompt);
    SetFocus(priv->gobj_editline);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hgobj get_top_display_window(hgobj gobj)
{
    return __top_display_window__;
}

/***************************************************************************
 *  One cell `width` COLUMNS wide, and its separator: padded and cut by
 *  UTF-8 characters and not by bytes, so a "·" or an "ñ" does not pull the
 *  columns after it to the left (utf8_prefix_columns()).
 ***************************************************************************/
PRIVATE void append_cell(gbuffer_t *gbuf, const char *text, int width)
{
    int cols;
    int bytes = utf8_prefix_columns(text, width, &cols);
    gbuffer_printf(gbuf, "%.*s%*s ", bytes, text, width - cols, "");
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE gbuffer_t *jsontable2str(json_t *jn_schema, json_t *jn_data)
{
    gbuffer_t *gbuf = gbuffer_create(4*1024, gbmem_get_maximum_block());
    hgobj gobj = 0;
    size_t col;
    json_t *jn_col;
    /*
     *  Paint Headers
     */
    json_array_foreach(jn_schema, col, jn_col) {
        const char *header = kw_get_str(gobj, jn_col, "header", "", 0);
        int fillspace = (int)kw_get_int(gobj, jn_col, "fillspace", 10, KW_WILD_NUMBER);
        if(fillspace && fillspace < utf8_columns(header)) {
            fillspace = utf8_columns(header);
        }
        if(fillspace > 0) {
            append_cell(gbuf, header, fillspace);
        }
    }
    gbuffer_printf(gbuf, "\n");

    /*
     *  Paint ===
     */
    json_array_foreach(jn_schema, col, jn_col) {
        const char *header = kw_get_str(gobj, jn_col, "header", "", 0);
        int fillspace = (int)kw_get_int(gobj, jn_col, "fillspace", 10, KW_WILD_NUMBER);
        if(fillspace && fillspace < utf8_columns(header)) {
            fillspace = utf8_columns(header);
        }
        if(fillspace > 0) {
            gbuffer_printf(gbuf,
                "%*.*s ",
                fillspace,
                fillspace,
                "==========================================================================="
            );
        }
    }
    gbuffer_printf(gbuf, "\n");

    /*
     *  Paint data
     */
    size_t row;
    json_t *jn_row;
    json_array_foreach(jn_data, row, jn_row) {
        json_array_foreach(jn_schema, col, jn_col) {
            const char *id = kw_get_str(gobj, jn_col, "id", 0, 0);
            int fillspace = (int)kw_get_int(gobj, jn_col, "fillspace", 20, KW_WILD_NUMBER);
            const char *header = kw_get_str(gobj, jn_col, "header", "", 0);
            const char *type = kw_get_str(gobj, jn_col, "type", "", 0);
            if(fillspace && fillspace < utf8_columns(header)) {
                fillspace = utf8_columns(header);
            }
            if(fillspace > 0) {
                json_t *jn_cell = kw_get_dict_value(gobj, jn_row, id, 0, 0);
                char *text = json2uglystr(jn_cell);
                if(strcmp(type, "time")==0) {
                    GBMEM_FREE(text);
                    char stime[90];
                    t2timestamp(stime, sizeof(stime), json_integer_value(jn_cell), TRUE);
                    text = stime;
                    append_cell(gbuf, text, fillspace);
                    continue;
                }

                if(json_is_number(jn_cell) || json_is_boolean(jn_cell)) {
                    //gbuffer_printf(gbuf, "%*s ", fillspace, text);
                    append_cell(gbuf, text, fillspace);
                } else {
                    append_cell(gbuf, text, fillspace);
                }
                GBMEM_FREE(text);
            }
        }
        gbuffer_printf(gbuf, "\n");
    }
    gbuffer_printf(gbuf, "\nTotal: %d\n", (int)row);

    return gbuf;
}

/***************************************************************************
 *  Print json response in display list window
 ***************************************************************************/
PRIVATE int display_webix_result(
    hgobj gobj,
    hgobj display_window,
    json_t *webix)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int result = (int)kw_get_int(gobj, webix, "result", -1, 0);
    const char *comment = kw_get_str(gobj, webix, "comment", "", 0);
    json_t *jn_schema = kw_get_dict_value(gobj, webix, "schema", 0, 0);
    json_t *jn_data = kw_get_dict_value(gobj, webix, "data", 0, 0);
    if(!jn_data) {
        jn_data = webix;
        if(empty_string(comment)) {
            comment = "Not a webix response";
        }
    }

    const char *display_mode = gobj_read_str_attr(gobj, "display_mode");
    json_t *jn_display_mode = kw_get_subdict_value(gobj, webix, "__md_iev__", "display_mode", 0, 0);
    if(jn_display_mode) {
        display_mode = json_string_value(jn_display_mode);
    }
    BOOL mode_form = FALSE;
    if(!empty_string(display_mode)) {
        if(strcasecmp(display_mode, "form")==0)  {
            mode_form = TRUE;
        }
    }

    if(result < 0) {
        if(display_window) {
            json_t *jn_error = json_sprintf("ERROR %d: %s", result, comment);
            json_t *jn_text = json_pack("{s:o, s:s}",
                "text", jn_error,
                "bg_color", "red"
            );
            gobj_send_event(display_window, EV_SETTEXT, jn_text, gobj);
        } else {
            printf("ERROR %d: %s\n", result, comment);
        }
        // Pinta error en statusline, ya que no puedo pintar colores en la ventana-lista.
        msg2statusline(gobj, result, "Be careful! Response with ERROR.");
        if(priv->file_saving_output) {
            fprintf(priv->file_saving_output, "ERROR %d: %s\n", result, comment);
        }
        comment = 0; // Avoid re-display below
    } else {
        msg2statusline(gobj, 0, "%s", "");
    }

    if(json_is_array(jn_data)) {
        if (mode_form) {
            { // XXX if(json_array_size(jn_data)>0) {
                char *data = json2str(jn_data);
                if(display_window) {
                    json_t *jn_text = json_pack("{s:s}",
                        "text", data
                    );
                    gobj_send_event(display_window, EV_SETTEXT, jn_text, gobj);
                } else {
                    printf("%s\n", data);
                }
                if(priv->file_saving_output) {
                    fprintf(priv->file_saving_output, "%s\n", data);
                }
                gbmem_free(data);
            }
        } else {
            /*
             *  display as table
             */
            if(jn_schema && json_array_size(jn_schema)) {
                gbuffer_t *gbuf = jsontable2str(jn_schema, jn_data);
                if(gbuf) {
                    char *p = gbuffer_cur_rd_pointer(gbuf);
                    if(display_window) {
                        json_t *jn_text = json_pack("{s:s}",
                            "text", p
                        );
                        gobj_send_event(display_window, EV_SETTEXT, jn_text, gobj);
                    } else {
                        printf("%s\n", p);
                    }
                    if(priv->file_saving_output) {
                        fprintf(priv->file_saving_output, "%s\n", p);
                    }
                    gbuffer_decref(gbuf);
                }
            } else {
                { // XXX Display [] if empty array if(json_array_size(jn_data)>0) {
                    char *text = json2str(jn_data);
                    if(text) {
                        if(display_window) {
                            json_t *jn_text = json_pack("{s:s}",
                                "text", text
                            );
                            gobj_send_event(display_window, EV_SETTEXT, jn_text, gobj);
                        } else {
                            printf("%s\n", text);
                        }
                        if(priv->file_saving_output) {
                            fprintf(priv->file_saving_output, "%s\n", text);
                        }
                        gbmem_free(text);
                    }
                }
            }
        }
    } else if(json_is_object(jn_data)) {
        char *data = json2str(jn_data);
        if(display_window) {
            json_t *jn_text = json_pack("{s:s}",
                "text", data
            );
            gobj_send_event(display_window, EV_SETTEXT, jn_text, gobj);
        } else {
            printf("%s\n", data);
        }
        if(priv->file_saving_output) {
            fprintf(priv->file_saving_output, "%s\n", data);
        }
        gbmem_free(data);
    } else if(json_is_string(jn_data)) {
        const char *data = json_string_value(jn_data);
        if(display_window) {
            json_t *jn_text = json_pack("{s:s}",
                "text", data
            );
            gobj_send_event(display_window, EV_SETTEXT, jn_text, gobj);
        } else {
            printf("%s\n", data);
        }
        if(priv->file_saving_output) {
            fprintf(priv->file_saving_output, "%s\n", data);
        }
    }

    if(!empty_string(comment)) {
        if(display_window) {
            json_t *jn_text = json_pack("{s:s}",
                "text", comment
            );
            gobj_send_event(display_window, EV_SETTEXT, jn_text, gobj);
        } else {
            printf("%s\n", comment);
        }
        if(priv->file_saving_output) {
            fprintf(priv->file_saving_output, "%s\n", comment);
        }
    }

    if(priv->file_saving_output) {
        fflush(priv->file_saving_output);
    }

    new_line(gobj, display_window);
    SetFocus(priv->gobj_editline);
    JSON_DECREF(webix);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int msg2display(hgobj gobj, const char *fmt, ...)
{
    va_list ap;
    char temp[4*1024];


    va_start(ap, fmt);
    vsnprintf(temp, sizeof(temp), fmt, ap);

    hgobj wn_display = get_top_display_window(gobj);
    if(wn_display) {
        json_t *jn_text = json_pack("{s:s}",
            "text", temp
        );
        gobj_send_event(wn_display, EV_SETTEXT, jn_text, gobj);
    } else {
        printf("%s\n", temp);
    }

    va_end(ap);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int msg2statusline(hgobj gobj, BOOL error, const char *fmt, ...)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    va_list ap;
    char temp[120];

    va_start(ap, fmt);
    vsnprintf(temp, sizeof(temp), fmt, ap);
    if(priv->gobj_stsline) {
        if(error) {
            SetTextColor(priv->gobj_stsline, "red");
        } else {
            SetTextColor(priv->gobj_stsline, "black");
        }
        DrawText(priv->gobj_stsline, 0, 0, temp);
    } else {
        if(error) {
            printf("%s%s%s\n", On_Red BWhite, temp, Color_Off);
        } else {
            printf("%s\n", temp);
        }
    }
    va_end(ap);

    return 0;
}

/***************************************************************************
 *  // new line
 ***************************************************************************/
PRIVATE void new_line(hgobj gobj, hgobj wn_display)
{
    if(wn_display) {
        json_t *jn_text = json_pack("{s:s}",
            "text", ""
        );
        gobj_send_event(wn_display, EV_SETTEXT, jn_text, gobj);
    } else {
        printf("\n");
    }
}

/***************************************************************************
 *  Sanitize a peer-supplied record name/id before it becomes a local
 *  config filename.  The name/id arrives in the kw of an inbound command
 *  answer from the remote peer (EV_VIEW_CONFIG/EV_READ_JSON/EV_READ_FILE/
 *  EV_EDIT_CONFIG) and is otherwise untrusted: a value like
 *  "x; rm -rf ~ #" would survive into the "%s %s" edit command and be
 *  parsed by /bin/sh -c (see pty_sync_spawn).  Fold everything outside a
 *  safe filename whitelist ([A-Za-z0-9._-]) to '_', strip leading dots and
 *  path separators, and collapse ".." so the result is a single, inert
 *  basename.  Returns 'dst'.
 ***************************************************************************/
PRIVATE char *sanitize_config_name(char *dst, int dstsize, const char *name)
{
    int j = 0;
    if(!name || !*name) {
        name = "__temporal__";
    }
    for(int i = 0; name[i] != 0 && j < dstsize - 1; i++) {
        unsigned char c = (unsigned char)name[i];
        if(isalnum(c) || c == '.' || c == '_' || c == '-') {
            dst[j++] = (char)c;
        } else {
            dst[j++] = '_';
        }
    }
    dst[j] = 0;
    /* No leading dot (hidden file / "." / "..") and never empty.
     * Shift right by one and prepend '_', clamping the copy length so the
     * result is always NUL-terminated within dst[dstsize]. */
    if(dst[0] == 0 || dst[0] == '.') {
        size_t len = strlen(dst);
        if((int)len > dstsize - 2) {
            len = (size_t)(dstsize - 2);
        }
        memmove(dst + 1, dst, len);
        dst[0] = '_';
        dst[len + 1] = 0;
    }
    return dst;
}

/***************************************************************************
 *  Is `command` (a line as sent) one of the agent's own requests, whose
 *  answer is an event of its own (EV_READ_FILE, EV_EDIT_CONFIG...) and not
 *  the command's answer? Only when the request IS the command: its first
 *  word, or, of a command-agent, the first word of its cmd2agent -- each
 *  read as the command parser reads it. Up to 7.30.26 a name anywhere in
 *  the line counted (`help cmd=read-file`): its answer, an
 *  EV_MT_COMMAND_ANSWER, never spent the request, and the next answer of
 *  a request that nobody made was taken.
 ***************************************************************************/
PRIVATE BOOL names_a_request(const char *command)
{
    static const char *requests[] = {
        "read-file", "read-json", "read-binary-file", "running-keys", "running-bin",
        "edit-config", "view-config", "edit-yuno-config", "view-yuno-config",
        "EV_READ_FILE", "EV_READ_JSON", "EV_READ_BINARY_FILE", "EV_READ_RUNNING_KEYS",
        "EV_READ_RUNNING_BIN", "EV_EDIT_CONFIG", "EV_VIEW_CONFIG", "EV_EDIT_YUNO_CONFIG",
        "EV_VIEW_YUNO_CONFIG",
        0
    };
    if(!command) {
        return FALSE;
    }
    char *line = gbmem_strdup(command);
    if(!line) {
        return FALSE;   // Error already logged
    }
    char *rest = line;
    char *word = get_parameter(line, &rest);
    if(word && strcasecmp(word, "command-agent")==0) {
        char *cmd2agent = NULL;
        char *key;
        char *value;
        while((value = get_key_value_parameter(rest, &key, &rest))) {
            if(key && strcasecmp(key, "cmd2agent")==0) {
                cmd2agent = value;
            }
        }
        word = cmd2agent? get_parameter(cmd2agent, &rest) : NULL;
    }
    BOOL is_request = FALSE;
    for(int i=0; word && requests[i]; i++) {
        if(strcasecmp(word, requests[i])==0) {
            is_request = TRUE;
            break;
        }
    }
    GBMEM_FREE(line)
    return is_request;
}

/***************************************************************************
 *  The answers still to come of the agent's own requests by `conn`: one
 *  more when one is sent, one less when its answer comes or it is refused
 ***************************************************************************/
PRIVATE void count_pending_request(hgobj gobj, hgobj conn, int delta)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char key[32];
    conn_key(conn, key, sizeof(key));
    json_int_t n = json_integer_value(json_object_get(priv->requests_pending, key)) + delta;
    if(n > 0) {
        json_object_set_new(priv->requests_pending, key, json_integer(n));
    } else {
        json_object_del(priv->requests_pending, key);
    }
}

/***************************************************************************
 *  An answer of the agent's own requests (EV_READ_FILE, EV_EDIT_CONFIG...)
 *  is taken only while this ycli has one of them pending on that
 *  connection: what it does with one is write its content in
 *  ~/.yuneta/configs/, open the editor on it, and leave a create-config on
 *  the command line. Up to 7.30.26 it took any that came, from whatever
 *  the peer (an agent, or a control center relaying an agent) chose to
 *  send.
 ***************************************************************************/
PRIVATE BOOL take_pending_request(hgobj gobj, gobj_event_t event, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char key[32];
    conn_key(src, key, sizeof(key));
    if(json_integer_value(json_object_get(priv->requests_pending, key)) > 0) {
        count_pending_request(gobj, src, -1);
        return TRUE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "answer of a request this ycli did not make, ignored",
        "event",        "%s", event,
        "connection",   "%s", gobj_short_name(src),
        NULL
    );
    return FALSE;
}

/***************************************************************************
 *  Write `len` bytes of `data` in `path` (a file of ~/.yuneta/configs/,
 *  named by the peer): a copy of data (0600), never through a link left in
 *  the directory. An ERROR naming the path, and -1, when it cannot be
 *  written whole. Up to 7.30.26 the text and json files followed a link,
 *  took their mode from the umask, and a failure was taken for a success.
 ***************************************************************************/
PRIVATE int write_local_file(hgobj gobj, const char *path, const char *data, size_t len, BOOL binary)
{
    int fd = open(path, O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW|O_CLOEXEC, 0600);
    if(fd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", binary? "Cannot write the binary file" : "Cannot write the file",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    int ret = 0;
    ssize_t x = write(fd, data, len);
    if(x < 0 || (size_t)x != len) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", binary? "Cannot write the whole binary file" : "Cannot write the whole file",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        ret = -1;
    }
    close(fd);
    return ret;
}

/***************************************************************************
 *  Save the json `jn_content` (owned) of the peer in ~/.yuneta/configs/:
 *  -1 when it is not written (said)
 ***************************************************************************/
PRIVATE int save_local_json(hgobj gobj, char *path, int pathsize, const char *name, json_t *jn_content)
{
    const char *homedir;

    if ((homedir = getenv("HOME")) == NULL) {
        struct passwd *_pw = yuneta_getpwuid(getuid());
        homedir = _pw ? _pw->pw_dir : "/root";
    }
    char safe[NAME_MAX];
    sanitize_config_name(safe, sizeof(safe), name);
    build_path(path, pathsize, homedir, ".yuneta", "configs", NULL);
    if(access(path, 0)!=0) {
        mkrdir(path, 0700);
    }
    const char *built;
    if(strlen(safe) > 5 && strstr(safe + strlen(safe) - strlen(".json"), ".json")) {
        built = build_path(path, pathsize, homedir, ".yuneta", "configs", safe, NULL);
    } else {
        char fname[NAME_MAX + 8];
        snprintf(fname, sizeof(fname), "%s.json", safe);
        built = build_path(path, pathsize, homedir, ".yuneta", "configs", fname, NULL);
    }
    char *s = built? json_dumps(jn_content, JSON_ENCODE_ANY | JSON_INDENT(4)) : NULL;
    JSON_DECREF(jn_content);
    if(!built) {
        return -1;  // Error already logged
    }
    if(!s) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot encode the json to write",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    int ret = write_local_file(gobj, path, s, strlen(s), FALSE);
    GBMEM_FREE(s)
    return ret;
}

/***************************************************************************
 *  Save the text `jn_content` (owned) of the peer in ~/.yuneta/configs/:
 *  -1 when it is not written (said)
 ***************************************************************************/
PRIVATE int save_local_string(
    hgobj gobj, char *path, int pathsize, const char *name, json_t *jn_content
) {
    const char *homedir;

    if ((homedir = getenv("HOME")) == NULL) {
        struct passwd *_pw = yuneta_getpwuid(getuid());
        homedir = _pw ? _pw->pw_dir : "/root";
    }
    char safe[NAME_MAX];
    sanitize_config_name(safe, sizeof(safe), name);
    build_path(path, pathsize, homedir, ".yuneta", "configs", NULL);
    if(access(path, 0)!=0) {
        mkrdir(path, 0700);
    }
    if(!build_path(path, pathsize, homedir, ".yuneta", "configs", safe, NULL)) {
        JSON_DECREF(jn_content);
        return -1;  // Error already logged
    }
    int ret = -1;
    const char *s = json_string_value(jn_content);
    if(!s) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "content of a file that is not a string, not written",
            "path",         "%s", path,
            NULL
        );
    } else {
        ret = write_local_file(gobj, path, s, strlen(s), FALSE);
    }
    JSON_DECREF(jn_content);
    return ret;
}

/***************************************************************************
 *  Save the base64 `jn_content` (owned) of the peer, decoded, in
 *  ~/.yuneta/configs/: -1 when it is not written (said)
 ***************************************************************************/
PRIVATE int save_local_base64(
    hgobj gobj,
    char *path,
    int pathsize,
    const char *name,
    json_t *jn_content
) {
    const char *homedir;

    if ((homedir = getenv("HOME")) == NULL) {
        struct passwd *_pw = yuneta_getpwuid(getuid());
        homedir = _pw ? _pw->pw_dir : "/root";
    }
    char safe[NAME_MAX];
    sanitize_config_name(safe, sizeof(safe), name);
    build_path(path, pathsize, homedir, ".yuneta", "configs", NULL);
    if(access(path, 0)!=0) {
        mkrdir(path, 0700);
    }
    if(!build_path(path, pathsize, homedir, ".yuneta", "configs", safe, NULL)) {
        JSON_DECREF(jn_content);
        return -1;  // Error already logged
    }

    /*
     *  The base64 is the peer's: a bad one is a WARNING, as is a content
     *  that is not a string. Up to 7.30.26 the first was an ERROR with a
     *  stack, the second left no trace, and both were taken for a success
     */
    int ret = -1;
    const char *s = json_string_value(jn_content);
    if(!s) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "content64 of a binary file that is not a string, not written",
            "path",         "%s", path,
            NULL
        );
    } else {
        gbuffer_t *gbuf_bin = gbuffer_base64_to_binary_from_peer(gobj, s, strlen(s));
        if(gbuf_bin) {
            ret = write_local_file(gobj, path,
                gbuffer_cur_rd_pointer(gbuf_bin), gbuffer_leftbytes(gbuf_bin), TRUE);
            GBUFFER_DECREF(gbuf_bin)
        }
        // else Warning already logged
    }
    JSON_DECREF(jn_content);
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int edit_json(hgobj gobj, const char *path)
{
    const char *editor = gobj_read_str_attr(gobj, "editor");
    char command[PATH_MAX];
    snprintf(command, sizeof(command), "%s %s", editor, path);

    savetty();
    def_prog_mode();
    int ret = pty_sync_spawn(command);
    resetty();
    reset_prog_mode();
    doupdate();
    refresh();
    flushinp();
    return ret;
}

/***************************************************************************
 *  Busca el shortkey 'key, y si existe ponlo en bf.
 *  Retorna bf si hay shortkey, o null sino.
 ***************************************************************************/
PRIVATE BOOL filter_by_shortkeys(hgobj gobj, char *bf, int bfsize, const char *key)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_command = json_object_get(priv->jn_shortkeys, key);
    if(jn_command) {
        const char *command = json_string_value(jn_command);
        snprintf(bf, bfsize, "%s", command);
        return TRUE;
    }

    return FALSE;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  HACK Event from C_EDITLINE
 ***************************************************************************/
PRIVATE int ac_command(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw_input_command = json_object();
    gobj_send_event(src, EV_GETTEXT, kw_incref(kw_input_command), gobj); // EV_GETTEXT is EVF_KW_WRITING
    const char *command = kw_get_str(gobj, kw_input_command, "text", 0, 0);
    if(empty_string(command)) {
        KW_DECREF(kw_input_command);
        KW_DECREF(kw);
        return 0;
    }

    /* Bash-style history expansion: `!N` runs history entry N, `!!` runs
     * the previous line. Other `!xxx` forms (e.g. `!help`) fall through
     * and are handled later as local c_cli commands. */
    char expanded_cmd[4*1024] = {0};
    if(command && command[0] == '!' && command[1] && priv->gobj_editline) {
        const char *spec = command + 1;
        const char *found = NULL;
        BOOL is_hist = FALSE;
        int n = editline_history_count(priv->gobj_editline);
        if(spec[0] == '!' && spec[1] == 0) {
            is_hist = TRUE;
            if(n > 0) {
                found = editline_history_get(priv->gobj_editline, n);
            }
        } else if(isdigit((unsigned char)spec[0])) {
            is_hist = TRUE;
            int idx = atoi(spec);
            if(idx > 0) {
                found = editline_history_get(priv->gobj_editline, idx);
            }
        }
        if(is_hist) {
            hgobj wn_err = get_top_display_window(gobj);
            if(!found) {
                display_webix_result(
                    gobj,
                    wn_err,
                    msg_iev_build_response(
                        gobj,
                        -1,
                        json_sprintf("%s: event not found", command),
                        0,
                        0,
                        kw_incref(kw)
                    )
                );
                KW_DECREF(kw_input_command);
                KW_DECREF(kw);
                return 0;
            }
            snprintf(expanded_cmd, sizeof(expanded_cmd), "%s", found);
            command = expanded_cmd;
        }
    }

    char params_[4*1024];
    snprintf(params_, sizeof(params_), "%s", command);
    char *save_ptr = 0;
    char *key = get_parameter(params_, &save_ptr);

    /*
     *  Using variables $1 $2 ... like bash, only for shortkeys
     */
    char command_[4*1024];
    if(filter_by_shortkeys(gobj, command_, sizeof(command_), key)) {
        char *dolar_content = save_ptr;
        int i = 1;
        while((dolar_content = get_parameter(dolar_content, &save_ptr))) {
            char dolar_n[32];
            snprintf(dolar_n, sizeof(dolar_n), "$%d", i);
            char *rs = replace_string(command_, dolar_n, dolar_content);
            if(rs) {
                snprintf(command_, sizeof(command_), "%s", rs);
                gbmem_free(rs);
            }   // else: error already logged, command_ is left as it was

            dolar_content = save_ptr;
            i++;
        }

        command = command_;
    }

    /*
     *  Select the destination of command: what output window is active?
     */
    hgobj wn_display = get_top_display_window(gobj);
    if(empty_string(command)) {
        display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                0,
                json_sprintf("\n"),
                0,
                0,
                kw_incref(kw)
            )
        );
        KW_DECREF(kw_input_command);
        KW_DECREF(kw);
        return 0;

    }
    display_webix_result(
        gobj,
        wn_display,
        msg_iev_build_response(
            gobj,
            0,
            json_sprintf("> %s", command),
            0,
            0,
            kw_incref(kw)
        )
    );

    char comment[512]={0};
    gbuffer_t *gbuf_parsed_command = 0;
    gbuf_parsed_command = replace_cli_vars(command, comment, sizeof(comment));

    if(!gbuf_parsed_command) {
        display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s", comment),
                0,
                0,
                kw_incref(kw)
            )
        );
        KW_DECREF(kw_input_command);
        KW_DECREF(kw);
        return 0;
    }
    hgobj gobj_cmd = NULL;
    char *xcmd = gbuffer_cur_rd_pointer(gbuf_parsed_command);
    BOOL local_cmd = (*xcmd == '!')? TRUE : FALSE;
    json_t *kw_command = json_object();
    if(*xcmd == '!') {
        xcmd++;
        gobj_cmd = gobj;
    } else if(*xcmd == '*') {
        xcmd++;
        kw_set_subdict_value(gobj, kw_command, "__md_iev__", "display_mode", json_string("form"));
        if(wn_display) {
            gobj_cmd = gobj_read_pointer_attr(wn_display, "user_data");
        }
    } else {
        if(wn_display) {
            gobj_cmd = gobj_read_pointer_attr(wn_display, "user_data");
        }
    }
    hgobj gobj_conn = local_cmd? NULL : (gobj_cmd? gobj_cmd : priv->last_connection);
    BOOL is_request = gobj_conn && names_a_request(xcmd);
    json_t *webix;
    if(gobj_cmd) {
        webix = gobj_command(gobj_cmd, xcmd, kw_command, gobj);
    } else if(priv->last_connection) {
        webix = gobj_command(priv->last_connection, xcmd, kw_command, gobj);
    } else {
        json_decref(kw_command);
        webix = msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("Window without connection"),
            0,
            0,
            kw_incref(kw)
        );
    }
    gbuffer_decref(gbuf_parsed_command);

    /*
     *  Print json response in display window
     */
    if(webix) {
        display_webix_result(
            gobj,
            wn_display,
            webix
        );
    } else {
        /* asynchronous responses return 0 */
        if(is_request) {
            count_pending_request(gobj, gobj_conn, 1);  // its own answer: take_pending_request()
        }
        msg2statusline(gobj, 0, "Waiting response...");
    }

    /*
     *  Clear input line
     */
    json_object_set_new(kw_input_command, "text", json_string(""));
    gobj_send_event(src, EV_SETTEXT, kw_input_command, gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Quit
 ***************************************************************************/
PRIVATE int ac_quit(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int timeout = (int)kw_get_int(gobj, kw, "timeout", 0, 0);
    if(timeout) {
        set_timeout(priv->timer, timeout * 1000);
        KW_DECREF(kw);
        return 0;
    }
    set_yuno_must_die();
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  From GCLASS_WN_STDSCR
 *  On screen size change, set new edit line position
 ***************************************************************************/
PRIVATE int ac_screen_size_change(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    // PRIVATE_DATA *priv = gobj_priv_data(gobj);

    //int y = gobj_read_integer_attr(priv->gobj_editbox, "y");
    // TODO set pos editline
    // gobj_send_event(priv->gobj_editline, EV_PAINT, json_object(), gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_previous_window(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *kw_sel = json_pack("{s:s}",
        "selected", ""
    );
    gobj_send_event(priv->gobj_toptoolbar, EV_GET_PREV_SELECTED_BUTTON, kw_incref(kw_sel), gobj);
    set_top_window(gobj, kw_get_str(gobj, kw_sel, "selected", "", 0));
    KW_DECREF(kw_sel);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_next_window(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw_sel = json_pack("{s:s}",
        "selected", ""
    );
    gobj_send_event(priv->gobj_toptoolbar, EV_GET_NEXT_SELECTED_BUTTON, kw_incref(kw_sel), gobj);
    set_top_window(gobj, kw_get_str(gobj, kw_sel, "selected", "", 0));
    KW_DECREF(kw_sel);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Create display window of external agent. Its name is the one of the
     *  remote yuno, or the first `<name>-<n>` that no window has: what is
     *  written, and the close, go to the window by its name. Up to 7.44.5 a
     *  counter gave the number, and two windows could end with one name
     */
    const char *remote_name = kw_get_str(gobj, kw, "remote_yuno_name", "", 0);
    if(empty_string(remote_name)) {
        remote_name = "yuno";
    }
    char agent_name[NAME_MAX];
    snprintf(agent_name, sizeof(agent_name), "%s", remote_name);
    for(int n=1; get_display_window(gobj, agent_name); n++) {
        snprintf(agent_name, sizeof(agent_name), "%.*s-%d", NAME_MAX - 16, remote_name, n);
    }

    hgobj wn_disp = create_display_window(gobj, agent_name, 0);
    if(wn_disp) {
        gobj_write_pointer_attr(wn_disp, "user_data", src);
        gobj_write_pointer_attr(src, "user_data", wn_disp);
    } else {
        priv->last_connection = src;
        gobj_write_pointer_attr(src, "user_data", 0);
    }

    /* Warm the TAB completion cache for this connection. The response is
     * intercepted in ac_mt_command_answer so it never reaches the display. */
    request_remote_commands(gobj, src);

    hgobj wn_display_console = get_display_window(gobj, "console");
    display_webix_result(
        gobj,
        wn_display_console,
        msg_iev_build_response(
            gobj,
            0,
            json_sprintf("Connected to '%s'.\n\n", agent_name),
            0,
            0,
            kw_incref(kw)
        )
    );

    /*
     *  Create button window of console (right now implemented as static window)
     */
    create_static(gobj, agent_name, 0);
    set_top_window(gobj, agent_name);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_is_running(gobj)) {
        KW_DECREF(kw);
        return 0;
    }

    /*
     *  A copy: the name is the window's, and it is said after the window goes
     */
    hgobj wn_disp = gobj_read_pointer_attr(src, "user_data");
    char agent_name[NAME_MAX];
    snprintf(agent_name, sizeof(agent_name), "%s", wn_disp? gobj_name(wn_disp) : "");
    gobj_write_pointer_attr(src, "user_data", 0);

    /* Drop this connection's completion cache; next connect warms it again. */
    char ckey[32];
    conn_key(src, ckey, sizeof(ckey));
    json_object_del(priv->remote_caches, ckey);
    json_object_del(priv->pending_cache_fetches, ckey);
    json_object_del(priv->requests_pending, ckey);   // nothing comes of a peer that is gone

    destroy_static(gobj, agent_name);
    destroy_display_window(gobj, agent_name);

    hgobj wn_display_console = get_display_window(gobj, "console");
    display_webix_result(
        gobj,
        wn_display_console,
        msg_iev_build_response(
            gobj,
            0,
            json_sprintf("Disconnected from '%s'.\n\n", agent_name),
            0,
            0,
            kw_incref(kw)
        )
    );

    set_top_window(gobj, "console");

    // No puedo parar y destruir con libuv.
    // De momento conexiones indestructibles, destruibles solo con la salida del yuno.
    // Hasta que quite la dependencia de libuv. FUTURE
    //gobj_stop_tree(src);
    //gobj_destroy(tree);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_id_nak(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!gobj_is_running(gobj)) {
        KW_DECREF(kw);
        return 0;
    }

    hgobj wn_display_console = get_display_window(gobj, "console");
    display_webix_result(
        gobj,
        wn_display_console,
        kw_incref(kw)
    );

    // set_top_window(gobj, "console");

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Response from agent mt_stats
 *  Response from agent mt_command
 *  Response to asynchronous queries
 ***************************************************************************/
PRIVATE int ac_mt_command_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /* Intercept the silent list-gobj-commands responses used to warm the
     * per-connection completion cache. Unrelated answers fall through.
     * An answer says its command in its command stack: only the warm-up's
     * is taken for it. Without a stack, the shape decides, as up to
     * 7.30.26 -- and that took a refused request with no "data" for the
     * warm-up's answer, leaving the request pending */
    json_t *jn_command = msg_iev_get_stack(gobj, kw, COMMAND_STACK_ID, FALSE);
    const char *command = kw_get_str(gobj, jn_command, "command", 0, 0);
    char ckey[32];
    conn_key(src, ckey, sizeof(ckey));
    int pending = (int)kw_get_int(gobj, priv->pending_cache_fetches, ckey, 0, 0);
    if(pending > 0) {
        json_t *jn_data = kw_get_dict_value(gobj, kw, "data", 0, 0);
        BOOL is_cache = is_commands_list_response(jn_data);
        int result = (int)kw_get_int(gobj, kw, "result", 0, 0);
        BOOL is_warmup = command?
            (strcmp(command, "list-gobj-commands")==0) :
            (is_cache || (result != 0 && jn_data == NULL));
        if(is_warmup) {
            if(is_cache) {
                merge_commands_into_remote_cache(gobj, src, jn_data);
            }
            json_object_set_new(priv->pending_cache_fetches, ckey,
                json_integer(pending - 1));
            KW_DECREF(kw);
            return 0;
        }
    }

    /*
     *  A request refused before its own answer (the control center sent it
     *  to no node, the agent's parser refused it): none will come, and the
     *  count must not take the next answer nobody asked. The answer carries
     *  the line of its request in its command stack.
     */
    if(kw_get_int(gobj, kw, "result", 0, 0) < 0) {
        if(names_a_request(command) &&
                json_integer_value(json_object_get(priv->requests_pending, ckey)) > 0) {
            count_pending_request(gobj, src, -1);
        }
    }

    hgobj wn_display = gobj_read_pointer_attr(src, "user_data");
    display_webix_result(
        gobj,
        wn_display,
        kw  // owned
    );

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_edit_config(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!take_pending_request(gobj, event, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    hgobj wn_display = gobj_read_pointer_attr(src, "user_data");

    int result = (int)kw_get_int(gobj, kw, "result", -1, 0);
    if(result < 0) {
        return display_webix_result(
            gobj,
            wn_display,
            kw  // owned
        );
    }
    json_t *record = json_array_get(kw_get_dict_value(gobj, kw, "data", 0, 0), 0);
    if(!record) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no data"),
                0,
                0,
                kw  // owned
            )
        );
    }

    const char *id = kw_get_str(gobj, record, "id", 0, 0);
    if(!id) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no id"),
                0,
                0,
                kw  // owned
            )
        );
    }
    if(!is_peer_token(id, PEER_ID_EXTRA_CHARS, NAME_MAX)) {
        /*
         *  Refused: nothing written, no create-config left on the line.
         *  Up to 7.33.0 the id went as the peer wrote it into the line
         *  left for the operator, `create-config id='<id>'
         *  content64=$$(<file>)`: an id of a compromised node such as
         *  `x' k=$$(/home/op/.ssh/id_ed25519) pad='` made the operator's
         *  Enter send that file of the operator.
         */
        char shown[80];
        char node[NAME_MAX*2 + 32];
        peer_text_to_show(shown, sizeof(shown), id);
        answer_node_to_show(node, sizeof(node), kw, gobj_short_name(src));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "config id of a peer's answer that is not an id, refused",
            "event",        "%s", event,
            "id",           "%s", shown,
            "from",         "%s", node,
            NULL
        );
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("The config id answered by %s is not an id, refused: '%s'",
                    node, shown
                ),
                0,
                0,
                kw  // owned
            )
        );
    }

    json_t *jn_content = kw_get_dict_value(gobj, record, "zcontent", 0, 0);
    if(!jn_content) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no content"),
                0,
                0,
                kw  // owned
            )
        );
    }
    JSON_INCREF(jn_content);
    char path[PATH_MAX];

    if(save_local_json(gobj, path, sizeof(path), id, jn_content) < 0) {
        return display_webix_result(   // no editor on what the file held before
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("File NOT saved in '%s'", path),     // Error already logged
                0,
                0,
                kw  // owned
            )
        );
    }
    //log_debug_printf("save_local_json %s", path);
    edit_json(gobj, path);

    size_t flags = 0;
    json_error_t error;
    json_t *jn_new_content = json_load_file(path, flags, &error);
    if(!jn_new_content) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Bad json format in '%s' source. Line %d, Column %d, Error '%s'",
                    path,
                    error.line,
                    error.column,
                    error.text
                ),
                0,
                0,
                kw  // owned
            )
        );
    }
    JSON_DECREF(jn_new_content);

    char upgrade_command[PATH_MAX + NAME_MAX + 64];
    int written = snprintf(upgrade_command, sizeof(upgrade_command),
        "create-config id='%s' content64=$$(%s) ",
        id,
        path
    );
    if(written < 0 || (size_t)written >= sizeof(upgrade_command)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "create-config line truncated, edit it by hand",
            "id",           "%s", id,
            "path",         "%s", path,
            NULL
        );
    }

    json_t *jn_text = json_pack("{s:s}",
        "text", upgrade_command
    );
    gobj_send_event(priv->gobj_editline, EV_SETTEXT, jn_text, gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_view_config(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!take_pending_request(gobj, event, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    hgobj wn_display = gobj_read_pointer_attr(src, "user_data");

    int result = kw_get_int(gobj, kw, "result", -1, 0);
    if(result < 0) {
        return display_webix_result(
            gobj,
            wn_display,
            kw  // owned
        );
    }
    json_t *record = json_array_get(kw_get_dict_value(gobj, kw, "data", 0, 0), 0);
    if(!record) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no data"),
                0,
                0,
                kw  // owned
            )
        );
    }

    json_t *jn_content = kw_get_dict_value(gobj, record, "zcontent", 0, 0);
    if(!jn_content) {
        JSON_INCREF(record);
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no zcontent"),
                0,
                record,
                kw  // owned
            )
        );
    }
    const char *name = kw_get_str(gobj, record, "name", "__temporal__", 0);
    JSON_INCREF(jn_content);
    char path[PATH_MAX];

    if(save_local_json(gobj, path, sizeof(path), name, jn_content) < 0) {
        return display_webix_result(   // no editor on what the file held before
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("File NOT saved in '%s'", path),     // Error already logged
                0,
                0,
                kw  // owned
            )
        );
    }
    //log_debug_printf("save_local_json %s", path);
    edit_json(gobj, path);

    new_line(gobj, wn_display);
    msg2statusline(gobj, 0, "%s", "");

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_read_json(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!take_pending_request(gobj, event, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    hgobj wn_display = gobj_read_pointer_attr(src, "user_data");

    int result = kw_get_int(gobj, kw, "result", -1, 0);
    if(result < 0) {
        return display_webix_result(
            gobj,
            wn_display,
            kw  // owned
        );
    }
    json_t *record = kw_get_dict_value(gobj, kw, "data", 0, 0);
    if(!record) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no data"),
                0,
                0,
                kw  // owned
            )
        );
    }

    json_t *jn_content = kw_get_dict_value(gobj, record, "zcontent", 0, 0);
    if(!jn_content) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no content"),
                0,
                0,
                kw  // owned
            )
        );
    }
    const char *name = kw_get_str(gobj, record, "name", "__temporal__", 0);
    JSON_INCREF(jn_content);
    char path[PATH_MAX];

    if(save_local_json(gobj, path, sizeof(path), name, jn_content) < 0) {
        return display_webix_result(   // no editor on what the file held before
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("File NOT saved in '%s'", path),     // Error already logged
                0,
                0,
                kw  // owned
            )
        );
    }
    //log_debug_printf("save_local_json %s", path);
    edit_json(gobj, path);

    new_line(gobj, wn_display);
    msg2statusline(gobj, 0, "%s", "");

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_read_file(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!take_pending_request(gobj, event, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    hgobj wn_display = gobj_read_pointer_attr(src, "user_data");

    int result = kw_get_int(gobj, kw, "result", -1, 0);
    if(result < 0) {
        return display_webix_result(
            gobj,
            wn_display,
            kw  // owned
        );
    }
    json_t *record = kw_get_dict_value(gobj, kw, "data", 0, 0);
    if(!record) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no data"),
                0,
                0,
                kw  // owned
            )
        );
    }

    json_t *jn_content = kw_get_dict_value(gobj, record, "zcontent", 0, 0);
    if(!jn_content) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no content"),
                0,
                0,
                kw  // owned
            )
        );
    }
    const char *name = kw_get_str(gobj, record, "name", "__temporal__", 0);
    JSON_INCREF(jn_content);
    char path[PATH_MAX];

    if(save_local_string(gobj, path, sizeof(path), name, jn_content) < 0) {
        return display_webix_result(   // no editor on what the file held before
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("File NOT saved in '%s'", path),     // Error already logged
                0,
                0,
                kw  // owned
            )
        );
    }
    //log_debug_printf("save_local_json %s", path);
    edit_json(gobj, path);

    new_line(gobj, wn_display);
    msg2statusline(gobj, 0, "%s", "");

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_read_binary_file(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!take_pending_request(gobj, event, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    hgobj wn_display = gobj_read_pointer_attr(src, "user_data");

    int result = kw_get_int(gobj, kw, "result", -1, 0);
    if(result < 0) {
        return display_webix_result(
            gobj,
            wn_display,
            kw  // owned
        );
    }
    json_t *record = kw_get_dict_value(gobj, kw, "data", 0, 0);
    if(!record) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no data"),
                0,
                0,
                kw  // owned
            )
        );
    }

    json_t *jn_content = kw_get_dict_value(gobj, record, "content64", 0, 0);
    if(!jn_content) {
        return display_webix_result(
            gobj,
            wn_display,
            msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("Internal error, no content64"),
                0,
                0,
                kw  // owned
            )
        );
    }
    const char *name = kw_get_str(gobj, record, "name", "__temporal__", 0);
    JSON_INCREF(jn_content);
    char path[PATH_MAX];
    if(save_local_base64(gobj, path, sizeof(path), name, jn_content) < 0) {
        msg2statusline(gobj, 1, "Binary file NOT saved in '%s'", path);   // Error already logged
    } else {
        msg2statusline(gobj, 0, "Binary file save in '%s'", path);
    }
    new_line(gobj, wn_display);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Response from agent
 ***************************************************************************/
PRIVATE int ac_agent_response(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    hgobj wn_display = gobj_read_pointer_attr(src, "user_data");
    display_webix_result(
        gobj,
        wn_display,
        kw  // owned
    );

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_token(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *comment = kw_get_str(gobj, kw, "comment", "", 0);
    int result = kw_get_int(gobj, kw, "result", -1, KW_REQUIRED);
    if(result < 0) {
        msg2statusline(gobj, TRUE, "%s", comment);

    } else {
        const char *jwt = kw_get_str(gobj, kw, "jwt", "", KW_REQUIRED);
        gobj_write_str_attr(gobj, "jwt", jwt);
        msg2statusline(gobj, FALSE, "%s", comment);
    }

    gobj_stop(src);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_tty_mirror_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
//     const char *agent_name = gobj_name(gobj_read_pointer_attr(src, "user_data"));
//
//     json_t *jn_data = kw_get_dict(gobj, kw, "data", 0, KW_EXTRACT|KW_REQUIRED);
//     const char *tty_name = kw_get_str(gobj, jn_data, "name", "", KW_REQUIRED);
//
//     char window_tty_mirror_name[NAME_MAX];
//     snprintf(window_tty_mirror_name, sizeof(window_tty_mirror_name), "%s(%s)", agent_name, tty_name);
//
//     /*
//      *  Create display window of external agent
//      */
//     hgobj wn_tty_mirror_disp = create_tty_mirror_window(gobj, window_tty_mirror_name, jn_data);
//     if(wn_tty_mirror_disp) {
//         char name_[NAME_MAX+20];
//         snprintf(name_, sizeof(name_), "consoles`%s", window_tty_mirror_name);
//         gobj_kw_get_user_data( // save in input gate
//             src,
//             name_,
//             json_true(), // owned
//             KW_CREATE
//         );
//             gobj_write_pointer_attr(wn_tty_mirror_disp, "user_data", src);
//
//         /*
//          *  Create button window of console (right now implemented as static window)
//          */
//         create_static(gobj, window_tty_mirror_name, 0);
//         set_top_window(gobj, window_tty_mirror_name);
//     }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_tty_mirror_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!gobj_is_running(gobj)) {
        KW_DECREF(kw);
        return 0;
    }

//     const char *agent_name = gobj_name(gobj_read_pointer_attr(src, "user_data"));
//     const char *tty_name = kw_get_str(gobj, kw, "data`name", 0, 0);
//     char window_tty_mirror_name[NAME_MAX];
//     snprintf(window_tty_mirror_name, sizeof(window_tty_mirror_name), "%s(%s)", agent_name, tty_name);
//
//     hgobj wn_tty_mirror_disp = get_tty_mirror_window(gobj, window_tty_mirror_name);
//     if(wn_tty_mirror_disp) {
//         char name_[NAME_MAX];
//         snprintf(name_, sizeof(name_), "consoles`%s", tty_name);
//         json_decref(gobj_kw_get_user_data( // delete in input gate
//             src,
//             name_,
//             json_true(), // owned
//             KW_EXTRACT
//         ));
//
//         destroy_static(gobj, window_tty_mirror_name);
//         destroy_tty_mirror_window(gobj, window_tty_mirror_name);
//     }
//
//     set_top_window(gobj, agent_name);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_tty_mirror_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
//     const char *agent_name = gobj_name(gobj_read_pointer_attr(src, "user_data"));
//
//     json_t *jn_data = kw_get_dict(gobj, kw, "data", 0, KW_EXTRACT|KW_REQUIRED);
//     if(jn_data) {
//         const char *tty_name = kw_get_str(gobj, jn_data, "name", 0, 0);
//         char window_tty_mirror_name[NAME_MAX];
//         snprintf(window_tty_mirror_name, sizeof(window_tty_mirror_name), "%s(%s)", agent_name, tty_name);
//
//         hgobj wn_tty_mirror_disp = get_tty_mirror_window(gobj, window_tty_mirror_name);
//         if(wn_tty_mirror_disp) {
//             gobj_send_event(wn_tty_mirror_disp, EV_WRITE_TTY, jn_data, src);
//         } else {
//             json_decref(jn_data);
//         }
//     }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create          = mt_create,
    .mt_destroy         = mt_destroy,
    .mt_start           = mt_start,
    .mt_stop            = mt_stop,
    .mt_writing         = mt_writing,
    .mt_inject_event    = mt_inject_event,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_CLI);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_stopped[] = {
        {EV_ON_CLOSE,               ac_on_close,            0},
        {0,0,0}
    };

    ev_action_t st_wait_stopped[] = {
        {EV_ON_CLOSE,               ac_on_close,            0},
        {0,0,0}
    };

    ev_action_t st_idle[] = {
        {EV_COMMAND,                ac_command,             0},
        {EV_QUIT,                   ac_quit,                0},
        {EV_SCREEN_SIZE_CHANGE,     ac_screen_size_change,  0},
        {EV_PREVIOUS_WINDOW,        ac_previous_window,     0},
        {EV_NEXT_WINDOW,            ac_next_window,         0},
        {EV_ON_OPEN,                ac_on_open,             0},
        {EV_ON_CLOSE,               ac_on_close,            0},
        {EV_ON_ID_NAK,              ac_on_id_nak,           0},
        {EV_MT_STATS_ANSWER,        ac_mt_command_answer,   0},
        {EV_MT_COMMAND_ANSWER,      ac_mt_command_answer,   0},
        {EV_EDIT_CONFIG,            ac_edit_config,         0},
        {EV_VIEW_CONFIG,            ac_view_config,         0},
        {EV_EDIT_YUNO_CONFIG,       ac_edit_config,         0},
        {EV_VIEW_YUNO_CONFIG,       ac_view_config,         0},
        {EV_READ_JSON,              ac_read_json,           0},
        {EV_READ_FILE,              ac_read_file,           0},
        {EV_READ_BINARY_FILE,       ac_read_binary_file,    0},
        {EV_TTY_OPEN,               ac_tty_mirror_open,     0},
        {EV_TTY_CLOSE,              ac_tty_mirror_close,    0},
        {EV_TTY_DATA,               ac_tty_mirror_data,     0},
        {EV_ON_TOKEN,               ac_on_token,            0},
        {EV_STOPPED,                0,                      0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {ST_WAIT_STOPPED,       st_wait_stopped},
        {ST_STOPPED,            st_stopped},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_EDIT_CONFIG,          EVF_PUBLIC_EVENT},
        {EV_VIEW_CONFIG,          EVF_PUBLIC_EVENT},
        {EV_EDIT_YUNO_CONFIG,     EVF_PUBLIC_EVENT},
        {EV_VIEW_YUNO_CONFIG,     EVF_PUBLIC_EVENT},
        {EV_READ_JSON,            EVF_PUBLIC_EVENT},
        {EV_READ_FILE,            EVF_PUBLIC_EVENT},
        {EV_READ_BINARY_FILE,     EVF_PUBLIC_EVENT},
        {EV_MT_STATS_ANSWER,      EVF_PUBLIC_EVENT},
        {EV_MT_COMMAND_ANSWER,    EVF_PUBLIC_EVENT},
        {EV_TTY_OPEN,             EVF_PUBLIC_EVENT},
        {EV_TTY_CLOSE,            EVF_PUBLIC_EVENT},
        {EV_TTY_DATA,             EVF_PUBLIC_EVENT},

        {EV_COMMAND,              0},
        {EV_QUIT,                 0},
        {EV_SCREEN_SIZE_CHANGE,   0},
        {EV_PREVIOUS_WINDOW,      0},
        {EV_NEXT_WINDOW,          0},
        {EV_ON_OPEN,              0},
        {EV_ON_CLOSE,             0},
        {EV_ON_TOKEN,             0},
        {EV_ON_ID_NAK,            0},
        {EV_STOPPED,              0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,                  // Local method table
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                  // Authorization table
        command_table,
        s_user_trace_level,
        0                   // GClass flags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_cli(void)
{
    return create_gclass(C_CLI);
}
