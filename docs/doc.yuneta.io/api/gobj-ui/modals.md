---
title: 'gobj-ui: Dialogs and notifications'
description: >-
  The notifications that go away on their own, the modal, and the four
  dialogs of confirmation.
---

# Dialogs and notifications

**Source code:** [`src/shell_modals.js`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js)

Every function takes the shell as its first parameter.

---

## Notifications

A notification goes into the layer of the shell and goes away on its own after
`opts.timeout` milliseconds. The default is 5000, and a value of `0` keeps it
until somebody closes it. Each one gives `{close}` back.

Only one notification shows a given text at a time (since 7.25.7). When a
string message of the same kind is already on screen, the call does not add a
second one. But each call keeps its own `{close}` and its own time (since
7.25.8): the notification stays until every call has closed its `{close}` or
timed out. The close button of the notification removes it for every call. A
message made of elements is always added.

```js
let first = yui_shell_show_error(shell, "the connection dropped");       // 5 s
let again = yui_shell_show_error(shell, "the connection dropped",
                                 {timeout: 0});                          // no time limit
// one notification on screen
first.close();      // it stays: `again` holds it
again.close();      // it goes
```

(js_yui_shell_show_info)=
### [`yui_shell_show_info(shell, message, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js#L248)

Shows a message of information.

(js_yui_shell_show_warning)=
### [`yui_shell_show_warning(shell, message, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js#L252)

Shows a warning.

(js_yui_shell_show_error)=
### [`yui_shell_show_error(shell, message, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js#L256)

Shows an error.

---

## Modal

(js_yui_shell_show_modal)=
## [`yui_shell_show_modal(shell, content, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js#L293)

Puts an overlay in the layer of the modals. `content` accepts a string, which
the function draws inside a box, or an element, which it draws as it is.

**Returns** `{close}`. The caller decides when to close it. A click on the
background, the button of close and the Escape key close it too.

:::{note}
Give `opts.dialog: true` for a dialog that adapts itself to the size of the
screen. It is the standard form for a dialog in the v2 line.
:::

### The width of a dialog

On a desktop, a dialog is 640px wide at most. That is a width for a question
with two buttons. `opts.wide: true` raises the limit to 1000px, for a document:
a json viewer, a record or a log. `opts.max_width` sets the limit to a CSS
length, for a document that 1000px does not hold (since gobj-ui 7.32.17). It
wins over `opts.wide`. On a phone, a dialog is a full-screen sheet, and neither
option changes it.

```js
yui_shell_show_modal(shell, $table_box, {
    dialog:        true,
    title:         "deploy history",
    logical_class: "DEPLOY_HISTORY_SHEET",
    max_width:     "1200px",        // the columns of the table need 1130px
    t:             t,
});
```

The log gets a warning, and the option has no effect, when the value is not a
CSS length or when the modal has no `opts.dialog`. A bad value leaves the dialog
with no limit. The option is the custom property
`--yui-dialog-max-width` of the modal, so an app does not need a CSS rule of its
own to widen a dialog.

`opts.before_close` is a guard. The modal asks it before each close that the
user starts: the Escape key, the background, the arrow or the X, and the Back
of the browser. Return `false` to stop the close. `close()` does not ask the
guard: it always closes. `opts.on_close` runs one time, after the modal goes.

When the guard asks a question first (for example, "all changes will be
lost"), return the promise of the question (since gobj-ui 7.26.38). The modal
stays open. When the Back of the browser started the close, the modal gets its
history entry back after the question. If the guard returns `false` after it
opens the question, the modal puts its entry back at once, above the entry of
the question: the next Back goes to the modal and not to the question, and the
modal asks again.

What the promise settles with is the answer (since gobj-ui 7.26.42): `true`
closes the modal, as a `true` returned at once does. Anything else is a veto:
`undefined`, `false`, or a rejection, which is logged. Before 7.26.42 any
promise was a veto, so an `async` guard that answered `true` left a modal that
nobody was able to close.

```js
before_close: async () => {
    return await draft_is_saved();      // true closes; false keeps the modal open
}
```

An `async` guard closes the modal with `return true`, not with `return;`. An
`async` guard that ends with `return;` settles with `undefined`, and
`undefined` is a veto. When such a guard opened nothing through the shell, no
question is on the screen and the modal does not close. The modal then writes
a warning in the log (since gobj-ui 7.26.43): *"before_close settled with
undefined and asked nothing"*. When the guard asked a question, `undefined` is
its "no", and the log gets nothing.

```js
before_close: async () => {
    if(!gobj_read_bool_attr(form, "edited")) {
        return true;                    // not `return;`: that keeps the modal open
    }
    return yui_shell_confirm_yesno(shell, "all changes will be lost", {t: t});
}
```

```js
const sheet = yui_shell_show_modal(shell, $body, {
    dialog:       true,
    title:        "device settings",
    t:            t,
    before_close: () => {
        if(!gobj_read_bool_attr(form, "edited")) {
            return true;
        }
        return yui_shell_confirm_yesnocancel(shell, "all changes will be lost", {t: t})
            .then((answer) => {
                if(answer === "yes") {
                    gobj_send_event(gobj, "EV_CLOSE_SHEET", {}, gobj);   // its action calls sheet.close()
                }
            });
    },
    on_close:     () => {
        gobj_send_event(gobj, "EV_SHEET_CLOSED", {}, gobj);   // its action destroys the form
    }
});
```

---

## Confirmation

Each one gives a promise back. The buttons carry a label that the caller can
change.

The buttons have the order of Android, iOS, macOS and GNOME (since gobj-ui
7.32.14). The answer that changes nothing is on the left, and the action is on
the right. The DOM has the same order, so the Tab key follows what the eye
sees.

| Question | Buttons, left to right | Escape, the X, the background, Back | Focus (Enter) |
|---|---|---|---|
| `yui_shell_confirm_ok` | `ok` | `ok` | `ok` |
| `yui_shell_confirm_yesno` | `no`, `yes` | `no` (`false`) | `yes` |
| `yui_shell_confirm_danger` | `cancel`, red `delete` | `cancel` (`false`) | `cancel` |
| `yui_shell_confirm_yesnocancel` | `no`, `cancel`, `yes` | `cancel` | `yes` |

Until gobj-ui 7.32.13 the action was the first button, on the left. The focus
was on it, so the Enter key pressed the red button of a destructive question.
To pick an answer in a test or a QA script, use its `data-modal-button-value`,
never its position:

```js
await page.click('.modal.is-active .CONFIRM_BTN[data-modal-button-value="cancel"]');
```

A label is an **i18n key**. The button translates it with `opts.t` (the
translator of the app) and uses it three times: as its text, its `title` and
its `aria-label`. So give lower-case keys that the locales of the app define,
and give `opts.t`. The default labels are keys too (since gobj-ui 7.25.16):
`"ok"`, `"yes"`, `"no"`, `"delete"` and `"cancel"`. Before that release they
were `"OK"`, `"Yes"`, `"No"`, `"Delete"` and `"Cancel"`, which no locale can
hold, so the buttons stayed in English in every language. An app that shows
these dialogs defines the five keys. Its `validate-locales` script asks for
them.

```js
import {t} from "i18next";

// The defaults: the app's locales define "yes" and "no"
yui_shell_confirm_yesno(shell, "remove this connection?", {t: t})
    .then((yes) => {
        if(yes) {
            gobj_send_event(gobj, "EV_REMOVE_CONNECTION", {id: conn_id}, gobj);
        }
    });

// Own labels: keys again
yui_shell_confirm_danger(shell, "delete account", {
    t:             t,
    confirm_label: "delete",
    cancel_label:  "cancel"
});
```

```js
// en.js of the app
"yes": "Yes", "no": "No", "ok": "OK", "delete": "Delete", "cancel": "Cancel",
"remove this connection?": "Remove this connection?",
```

**A key can carry parameters** (since gobj-ui 7.42.3), for example a number in
the title and in a button. Each key takes them in an option with its name and
`_params`:

| Key | Its parameters |
|---|---|
| `message` | `opts.message_params` |
| `opts.title` | `opts.title_params` |
| `opts.ok_label` | `opts.ok_label_params` |
| `opts.yes_label`, `opts.no_label` | `opts.yes_label_params`, `opts.no_label_params` |
| `opts.confirm_label`, `opts.cancel_label` | `opts.confirm_label_params`, `opts.cancel_label_params` |

```js
yui_shell_confirm_yesno(shell, "the nodes restart", {
    t:         t,
    title:     "update nodes",  title_params: {count: 273},      // Update 273 nodes
    yes_label: "update n",      yes_label_params: {count: 273},  // Update 273
    no_label:  "cancel"
});
```

```js
// en.js of the app: i18next takes the plural from `count`
"update nodes": "Update {{count}} nodes",
"update nodes_one": "Update {{count}} node",
"update n": "Update {{count}}",
```

A value is text and never markup. `R&D` is shown as it is. A text with
parameters does not follow a change of language while the dialog is open. The
background of the dialog covers the page, so a user cannot change the language
at that time.

`yui_install_ask_once()` (the offer to install the app) asks
`"install this app"` when the app gives no `opts.message`, and answers with
`"install"` and `"not now"`. Before 7.25.16 its default question was
`"Install this app?"`.

(js_yui_shell_confirm_ok)=
### [`yui_shell_confirm_ok(shell, message, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js#L851)

Shows a message with one button. The promise gives `undefined` back.
`opts.ok_label` changes the label. The default is `"ok"`.

(js_yui_shell_confirm_yesno)=
### [`yui_shell_confirm_yesno(shell, message, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js#L862)

Asks a question with two answers. The promise gives `true` for yes.
`opts.yes_label` and `opts.no_label` change the labels. The defaults are
`"yes"` and `"no"`.

(js_yui_shell_confirm_yesnocancel)=
### [`yui_shell_confirm_yesnocancel(shell, message, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js#L905)

Asks a question with three answers. The promise gives `"yes"`, `"no"` or
`"cancel"`. The labels are `opts.yes_label`, `opts.no_label` and
`opts.cancel_label`. The defaults are `"yes"`, `"no"` and `"cancel"`.

Use it when the third answer is a real one. A question such as *"play all"* has
three answers and not two: add, replace, or cancel.

(js_yui_shell_confirm_danger)=
### [`yui_shell_confirm_danger(shell, message, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.44.0/src/shell_modals.js#L887)

Asks a **destructive** question. The promise gives `true` only when the user
presses the red button. `opts.confirm_label` and `opts.cancel_label` change the
labels, and the defaults are `"delete"` and `"cancel"`.

---

:::{important}
A destructive question takes
[`yui_shell_confirm_danger()`](#js_yui_shell_confirm_danger), and not
[`yui_shell_confirm_yesno()`](#js_yui_shell_confirm_yesno). The yes of the
second one is blue, which is the right color for *"do you want to continue"*
and the wrong one for *"this deletes an account"*: the two read the same at one
look, and the destructive one is the one that nobody must press by reflex. In
the destructive dialog the button that does the damage is red, and it never
takes the focus. The dialog opens with the focus on the safe answer, so the
Enter key gives the safe answer, as the Escape key, the background and the
button of close do.
:::

:::{note}
This function reached the barrel of the package in **5.11.1**. Before that
release, an import of it from `@yuneta/gobj-ui` gave `undefined`, and the only
way in was its module. A consumer that still writes the deep import keeps
working, because the `./src/*` map does not change.
:::
