---
title: 'gobj-ui: Development panel'
description: >-
  The panel of traces and traffic, the window of the tree of gobjs, and
  the traces that stay between two visits.
---

# Development panel

The panel shows the traffic between events, the traces of the framework and the
statistics. It is the window that a developer keeps open next to the
application.

**Source code:** [`src/yui_dev.js`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js),
[`src/yui_frontend_view.js`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_frontend_view.js)

---

(js_build_dev_panel)=
## [`build_dev_panel()`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js#L2106)

Builds the panel: a bar of controls, a log and the statistics. It follows the
theme that is active.

**Returns** an object with two keys.

| Key | Description |
|---|---|
| `$el` | The element of the panel. |
| `dispose` | Stops the trace of the traffic. Call it from the close of the modal that holds the panel. |

(js_setup_dev)=
## [`setup_dev(self, show)`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js#L2000)

Opens or closes the window of the developer, which holds the same panel inside a
`C_YUI_WINDOW` with a title bar, a button of maximize and a button of close.

It keeps the state of the window in the local storage, so a reload of the page
finds it again.

(js_dev_window_was_open)=
## [`dev_window_was_open()`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js#L1956)

Tells if the window of the developer was open in the last visit. The host reads
it at start up, and opens the window again, so the traffic and the traces that
the developer turned on keep their collection.

(js_apply_dev_traces)=
## [`apply_dev_traces()`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js#L1970)

Writes every trace of the developer that the local storage holds to the running
yuno: the traffic, the state machine, the creation, the start and the stop, the
subscriptions and the i18n.

It does not depend on the window. Call it one time at the start of the
application, so a reload keeps what the developer turned on.

(js_close_dev_window)=
## [`close_dev_window()`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js#L2061)

Closes the window of the developer. A reload of the page does not open it again, and
its traces continue. Since gobj-ui 7.48.0.

**Returns** `true` when the window was open, so one entry of a menu opens and closes it:

```js
function ac_open_devtools(gobj, event, kw, src)
{
    if(!close_dev_window()) {
        setup_dev(gobj, true);
    }
    return 0;
}
```

(js_stop_dev)=
## [`stop_dev()`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js#L2086)

Ends everything of the window of the developer. It closes the window, stops every
trace that the window can start, gives the console back to the log, and clears the
log of the window. Since gobj-ui 7.48.0.

Use it in an application where the window is a choice of the reader. The yuno keeps its
traces in the local storage. If the choice is "off", call `stop_dev()` at start up, or a
trace of a visit before continues with no window to stop it:

```js
if(developer_tools_are_on()) {      // what your application keeps
    apply_dev_traces();
} else {
    stop_dev();
}
```

[`yui_shell_set_dropdown_entry_shown()`](#js_yui_shell_set_dropdown_entry_shown) hides
the entry of the menu.

(js_clear_developer_log)=
## [`clear_developer_log()`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js#L1010)

Forgets every message and every line of the log, with the window open or closed.
With a trace on, they have the data of the user, and they stay after a logout.
It clears the console of the browser too, if a trace wrote data there.

If the data of your application is private, call it where the session ends:

```js
function close_session(gobj)
{
    gobj_stop(gobj.priv.link);
    clear_developer_log();      // after the last message of the session
    show_login_screen(gobj);
}
```

(js_info_traffic)=
## [`info_traffic(title, msg, direction, size)`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_dev.js#L1176)

Adds one message between events to the log of the traffic. The buffer has a
limit, so a change of the view or of the filter draws again from the memory.

| `direction` | Meaning |
|---|---|
| `1` | It goes out. |
| `2` | It comes in. |
| `3` | An error. |

With no logger in place the function writes to the console.

---

(js_setup_frontend_view)=
## [`setup_frontend_view(self)`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_frontend_view.js#L43)

Opens the tree of the gobjs of the application, in a window that is not modal.
It gives the window back, or `null` when the window exists already.

The tree is a pure child of the window, so every path that takes the window down
takes the tree with it.

(js_setup_json_pad)=
## [`setup_json_pad(self)`](https://github.com/artgins/gobj-ui.js/blob/7.48.0/src/yui_json_pad.js#L45)

Opens a JSON pad in a window that is not modal. Paste JSON from outside the
application, and the viewer of the library shows it. A second pane opens on
demand, and the pad can show the differences of the two documents. The pad
keeps the pasted texts in `localStorage`, so it opens as it was left. It gives
the window back, or `null` when the window exists already.

The pad is a pure child of the window, so every path that takes the window down
takes the pad with it.
