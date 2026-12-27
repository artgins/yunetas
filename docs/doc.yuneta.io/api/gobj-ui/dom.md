---
title: 'gobj-ui: DOM helpers'
description: >-
  The helpers that change the classes of a set of elements, the icons,
  the clear button of an input, the toolbar that scrolls and the help of a
  view.
---

# DOM helpers

**Source code:** [`src/lib_graph.js`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js),
[`src/lib_icons.js`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js),
[`src/yui_inputs.js`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_inputs.js),
[`src/yui_toolbar.js`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_toolbar.js),
[`src/yui_help.js`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_help.js)

---

## Classes of a set of elements

Each function takes a container and a selector, and it works on every element
that matches inside the container.

(js_addClasses)=
### [`addClasses($container, selector, ...classNames)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L21)

Adds the classes.

(js_removeClasses)=
### [`removeClasses($container, selector, ...classNames)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L31)

Removes the classes.

(js_toggleClasses)=
### [`toggleClasses($container, selector, ...classNames)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L41)

Adds the classes that are absent, and removes the classes that are present.

(js_removeChildElements)=
### [`removeChildElements($element)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L51)

Removes every child of an element.

(js_disableElements)=
### [`disableElements($container, selector)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L81)

Disables the elements that match. Since 7.26.28, a disabled control tells this
to the keyboard and to a screen reader too, not only to the pointer. On each
element, the function writes three attributes:

- `disabled`: the stylesheets and the click guards read it. On a `div` that is
  drawn as a button, the browser itself does not read it.
- `aria-disabled="true"`: a screen reader announces it. Without it, a reader
  announced a disabled toolbar item as a button that works.
- `tabindex="-1"`: the Tab key does not stop on the control.

The function keeps the tabindex that the element had in
`data-enabled-tabindex`. The value is empty when the element had no tabindex. A
second call does not change the kept value, so the first tabindex is not lost.
An element that has the focus keeps it: `tabindex="-1"` only removes the
element from the Tab order.

(js_enableElements)=
### [`enableElements($container, selector)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L93)

Enables the elements that match. It removes `disabled` and `aria-disabled`, and
it gives back the tabindex that `data-enabled-tabindex` keeps. When the kept
value is empty, it removes `tabindex`. Then it removes `data-enabled-tabindex`.
An element without `data-enabled-tabindex` keeps its tabindex.

```js
// <button class="SAVE">                         (no tabindex)
disableElements($toolbar, ".SAVE");
// <button class="SAVE" disabled aria-disabled="true"
//         data-enabled-tabindex="" tabindex="-1">
enableElements($toolbar, ".SAVE");
// <button class="SAVE">                         (no tabindex again)
```

:::{important}
If you BUILD a control that is disabled, write the four attributes yourself.
Put in `data-enabled-tabindex` the tabindex that the control takes when it is
enabled. If you do not, `enableElements()` has no tabindex to give back, and the
enabled control stays out of the Tab order (`tabindex="-1"`). The toolbar of
`C_G6_NODES_TREE` builds a disabled item like this:

```js
'<div class="g6-toolbar-item EV_SAVE_GRAPH" role="button"' +
' tabindex="-1" aria-disabled="true" data-enabled-tabindex="0" disabled>…</div>'
```

A `div` gets no protection from `disabled`. Block the pointer in the stylesheet,
and test the attribute before a key press clicks the item:

```css
.g6-toolbar-item[disabled] {
    pointer-events: none;
}
```

```js
if(item.hasAttribute("disabled")) {
    return;
}
item.click();
```
:::

---

## States of an action

The functions below write the state of a set of elements. The first three
write a color, and the fourth writes the look of a control that is pressed.

(js_set_submit_state)=
### [`set_submit_state($container, selector, set)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L116)

Writes the state of *"there are changes to save"*, in orange.

(js_set_cancel_state)=
### [`set_cancel_state($container, selector, set)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L129)

Writes the state of *"the cancel is possible"*, in red.

(js_set_active_state)=
### [`set_active_state($container, selector, set)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L142)

Writes the state of *"active"*, in violet. The library uses it for the buttons
of the history, undo and redo.

(js_set_pressed_state)=
### [`set_pressed_state($container, selector, set)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_toolbar.js#L161)

Writes the state of *"this toggle is on"*. It does not use a color: it gives
the control the look of a button that is pressed, an inverted neutral. A color
of the group above tells which KIND of action a control does, and a toggle that
is on is not an action — it is a state. Two controls of the same toolbar with
the same color, for two different reasons, are more difficult to read than one
control that looks pressed.

---

## Color

(js_getStrokeColor)=
### [`getStrokeColor(fillColor, theme, factor)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_graph.js#L169)

Gives a color of line for a color of fill, in the form `rgba()`. It makes the
color lighter or darker by `factor`, which is 0.2 by default, and the direction
depends on the theme. It accepts the hexadecimal form and the `rgb()` form.

---

## Icons

(js_inject_svg_icons)=
### [`inject_svg_icons()`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L178)

Puts the set of SVG symbols in the document. A second call does nothing, because
a guard on the identifier of the element stops it.

:::{warning}
`yui_icons.css` is a small set of CSS masks, and it is not FontAwesome. A class
`yi-*` that the set does not hold draws a black square. Read the set before you
use an icon:

```bash
grep -oE '^\.yi-[a-z0-9-]+::before' src/yui_icons.css
```

Add a missing icon as a rule of mask. Never name one on hope.
:::

(js_yui_icon_is_defined)=
### [`yui_icon_is_defined(name)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L209)

Tells if `name` is a class that draws an icon in the loaded stylesheets. It asks
the real stylesheet, so an icon that an app adds is seen too. The answer is kept
for each name. A change of the user icons clears the answers about `yi-u-` names.

```js
if(!yui_icon_is_defined("yi-bolt")) {
    show_the_name_instead();
}
```

### User icons

A user adds icons as data. Each treedb has the system topic `__icons__`: one
node for each icon, with the name in `id` and the drawing in `svg`. A column with
the flag `icon` names such an icon as `yi-u-<id>`. The prefix `yi-u-` is not used
by the icons of the library, so a user icon cannot replace one of them.
`C_YUI_TREEDB_TOPICS` loads `__icons__` and keeps the registry current. An app
that does not mount that view calls the functions below itself.

(js_ICONS_TOPIC)=
#### [`ICONS_TOPIC`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L252)

The name of the system topic: `"__icons__"`.

(js_USER_ICON_PREFIX)=
#### [`USER_ICON_PREFIX`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L260)

The prefix of the class of a user icon: `"yi-u-"`.

(js_yui_user_icon_class)=
#### [`yui_user_icon_class(id)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L309)

Gives the class of the user icon `id`.

```js
yui_user_icon_class("transformer");     // "yi-u-transformer"
```

(js_yui_svg_sanitize)=
#### [`yui_svg_sanitize(svg_text)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L325)

Parses an svg and writes a new one from its shapes only (`path`, `circle`,
`rect`, `ellipse`, `line`, `polyline`, `polygon`, `g`) and their geometric and
stroke attributes. It gives `{svg, dropped}`, where `dropped` names what it
removed, or `{error}`. The error is one of `"empty svg"`, `"svg too big"`,
`"not an svg document"`, `"svg without size"`, `"svg without shapes"`.

```js
yui_svg_sanitize("<svg viewBox='0 0 10 10' onload='x()'><circle cx='5' cy='5' r='5'/></svg>");
// {svg: '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><circle cx="5" cy="5" r="5"></circle></svg>',
//  dropped: ["@onload"]}
```

(js_yui_svg_icon_element)=
#### [`yui_svg_icon_element(svg_text)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L498)

Gives `{element}`, a `span` that shows the svg as an icon (the same box and the
same mask as a `yi-` icon), or `{error}`. Use it for a preview, before the icon
is registered.

```js
let r = yui_svg_icon_element(textarea.value);
if(r.error) {
    note.textContent = r.error;
} else {
    box.replaceChildren(r.element);
}
```

(js_yui_icons_set_user)=
#### [`yui_icons_set_user(nodes)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L571)

Replaces all the user icons with the nodes of `__icons__`, and gives the number
of icons registered. A node with a bad name or an svg that cannot be drawn is
not registered, and a warning is logged. Tell the views after it:

```js
yui_icons_set_user(nodes);          // the answer of `nodes` of __icons__
yui_shell_icons_changed(shell);     // publishes EV_ICONS_CHANGED
```

(js_yui_icons_put_user)=
#### [`yui_icons_put_user(node)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L592)

Registers one node that was created or updated, and gives `true` if the icon is
drawn. If the new svg cannot be drawn, the old icon is removed.

```js
yui_icons_put_user({id: "transformer", svg: "<svg viewBox='0 0 24 24'><path d='M4 4h16v16H4z'/></svg>"});
```

(js_yui_icons_remove_user)=
#### [`yui_icons_remove_user(id)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L610)

Removes the user icon `id`, after its node was deleted.

```js
yui_icons_remove_user("transformer");
```

(js_yui_icons_list)=
#### [`yui_icons_list()`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/lib_icons.js#L622)

Gives every icon that can be chosen, as `[{name, user}]`: the icons of the
library, read from the loaded stylesheets, then the user icons. Each part is
sorted by name. The form uses it for the picker of an `icon` column.

```js
yui_icons_list().filter(icon => icon.user).map(icon => icon.name);
// ["yi-u-transformer"]
```

---

## Inputs

(js_attach_clear)=
### [`attach_clear($control, $input, on_clear)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_inputs.js#L48)

Adds a button of clear to a control that holds an input, and gives the button
back. The button appears only when the input holds a value and accepts a write.

(js_refresh_clear)=
### [`refresh_clear($input)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_inputs.js#L98)

Looks at the button of clear again, after a change that the code made: a value
that a form loaded, or a change of the read-only state. Neither of those sends
an event of input, so nothing else looks. It does nothing on an input that has
no button of clear.

---

## Toolbar

(js_yui_toolbar)=
### [`yui_toolbar(attrs, items)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_toolbar.js#L24)

Builds a toolbar that scrolls, with an arrow at each end when the items do not
fit. The arrows take the icons of the set of the library, and they take their
color from `currentColor`, so the two themes work.

:::{note}
Every button of a row carries an icon. Keep the text of the label when the row
still fits at the narrowest width that the application supports, in the longest
language that it supports. Decide it one time, at the time of the design, and
never by a measurement at run time: the width depends on the language, so a
measurement shows text in one language and icons in another, in the same
toolbar. Always write `title` and `aria-label`.
:::

## Help of a view

(js_yui_help_spec)=
### [`yui_help_spec(cls, id, texts, title_key)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_help.js#L134)

Gives the `createElement2()` description of the help of a view: an (i) button,
and a popover of the browser with the text. Put it next to the title. It is
available from gobj-ui 7.35.0.

| Parameter | Content |
|---|---|
| `cls` | The logical name. The button gets `<cls>_BUTTON` and the popover gets `<cls>_TEXT`. |
| `id` | The id of the popover, unique in the page. |
| `texts` | The i18n key of the text, or a list with one item for each paragraph. An item is a key, or `{key, cls, tag, tag_key}`. |
| `title_key` | The i18n key of the name of the button. The default is `"how this view works"`. |

**Returns** the description. The listeners are in it, so there is nothing to
connect after `createElement2()`.

```javascript
["div", {class: "yui-title-line"}, [
    ["h2", {class: "title", i18n: "consumption"}, t("consumption")],
    yui_help_spec("CONSUMPTION_HELP", "consumption-help", "consumption lead")
]]
```

The browser closes the popover with Escape or with a press outside it. That
Escape does not close the window that contains the popover.

(js_yui_popover_events)=
### [`yui_popover_events()`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_help.js#L116)

Gives the listeners that place a popover next to the button that opens it, for
a popover that is not a help. Put them in the fourth slot of the description.
The popover needs an `id`, and the button names it in `popovertarget`. It is
available from gobj-ui 7.35.2.

```javascript
["div", {id: "node-realms", popover: "auto", class: "NODE_REALMS yui-help-popover"},
    chips, yui_popover_events()]
```

## Window of a view

(js_yui_window_open)=
### [`yui_window_open(gobj, $box, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_window_open.js#L83)

Opens the element `$box` in a `C_YUI_WINDOW` that the reader can move, resize
and maximize. There is one window of a name at a time: a second one closes the
first one. The browser keeps its position, its size and its maximized state. It
is available from gobj-ui 7.35.3.

| Option | Content |
|---|---|
| `logical_class` | The logical class of the window. |
| `name` | The name of its service. The default is the first class of `logical_class`. |
| `title`, `title_prefix`, `icon` | The title bar. `title` is an i18n key, and `title_prefix` is data. |
| `width` | In pixels. The default is 1000. |
| `height`, `rows` | The height in pixels, or the number of rows of the table inside. Without both, it is the height of the content. |
| `fills` | The element with the class `yui-window-fill` takes the height that the rest leaves. |
| `many` | `{x, y}`. Several windows of the kind can be open, each with its own `name`. |
| `modal`, `focus` | As in `C_YUI_WINDOW`. |
| `on_close` | The function to call when the window closes. |

**Returns** the window, a gobj. It returns `null` when the open window of that
name does not close. Send `EV_CLOSE_WINDOW` to close the window, and `EV_SHOW`
to put it in front of the others.

```javascript
yui_window_open(gobj, $box, {
    logical_class: "NODE_HISTORY_WINDOW",
    title_prefix:  node_name,
    title:         "history",
    rows:          rows.length,
    fills:         true
});
```

(js_yui_window_rows_height)=
### [`yui_window_rows_height(rows)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_window_open.js#L52)

**Returns** the height in pixels of a window with a table of `rows` rows. It
counts 3 rows at least and 12 rows at most. It is available from gobj-ui 7.35.3.

```javascript
gobj_create_service("runs", "C_YUI_WINDOW", {
    title: "runs", body: $table, height: yui_window_rows_height(rows.length)
}, gobj);
```

(js_yui_table_create)=
### [`yui_table_create($host, opts)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_table.js#L412)

Makes a whole table of a view in the element `$host`: a Tabulator with a filter
on each column and the paginator. The table takes the size of its box. A tag
filters its column, and a row can open its record in a window. It is available
from gobj-ui 7.35.4.

| Option | Content |
|---|---|
| `columns` | The columns of Tabulator, or a function that returns them. The function runs again when the language changes. A formatter returns an element. |
| `data` | The rows, if there are some already. |
| `persist_id` | The name that keeps the rows per page in the browser. |
| `size`, `sizes` | The rows per page, and the sizes to select from. |
| `max_height` | A CSS height. Without it, the table takes the height of its box. |
| `row_class` | A logical class for each row. |
| `$summary` | The element with the chips of [`yui_summary_chip()`](#js_yui_summary_chip). |
| `record` | `{gobj, logical_class, title_of, width}`. A press on a row opens a window with the value of each column. |
| `on_row` | `on_row(data)`. A press on a row calls this function and opens no record. |
| `row_action` | An i18n key that says what a press on a row does. |
| `settings` | More options of Tabulator. |

A cell shows one line, and a text that does not fit ends with an ellipsis (from
gobj-ui 7.42.2). Do not give `vertAlign` to a column of text, because it removes
the ellipsis. To show all the text of a column, use the class `yui-cell-wrap`:

```javascript
{field: "cause", title: t("cause"), cssClass: "yui-cell-wrap", variableHeight: true}
```

**Returns** the Tabulator table.

```javascript
priv.table = yui_table_create(priv.$table, {
    columns:    make_columns,
    persist_id: "nodes",
    record:     {gobj: gobj, logical_class: "NODE_RECORD", title_of: (row) => row.name}
});
```

(js_yui_table_set_data)=
### [`yui_table_set_data(table, rows)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_table.js#L530)

Replaces the rows of the table. The filters, the page and the scroll stay. It is
available from gobj-ui 7.35.4.

```javascript
yui_table_set_data(priv.table, kw.nodes);
```

(js_yui_table_language_changed)=
### [`yui_table_language_changed(table)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_table.js#L581)

Writes the table again in the new language: the titles, the paginator, the rows
and the chips. The filters stay. Call it in the action of
`EV_LANGUAGE_CHANGED`. It is available from gobj-ui 7.35.4.

```javascript
yui_table_language_changed(priv.table);
```

(js_yui_table_destroy)=
### [`yui_table_destroy(table)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_table.js#L615)

Destroys the table and removes its listeners. It accepts `null`. It is available
from gobj-ui 7.35.4.

**Returns** `null`.

```javascript
priv.table = yui_table_destroy(priv.table);
```

(js_yui_summary_chip)=
### [`yui_summary_chip(cls, filters, label, content)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_table.js#L642)

**Returns** the `createElement2()` description of a button that filters the table
below a summary. `filters` is an object with the text of the filter of each
column. A press sets all of them, and the next press removes them. It is
available from gobj-ui 7.35.4.

```javascript
createElement2(yui_summary_chip(
    "tag is-danger is-light", {state: t("stopped")}, "3 stopped", "3 stopped"));
```

(js_yui_summary_refresh)=
### [`yui_summary_refresh(table)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_table.js#L659)

Marks the chips of the summary that agree with the filters of the table. Call it
after you draw the chips again. It is available from gobj-ui 7.35.4.

```javascript
$summary.replaceChildren(...chips);
yui_summary_refresh(priv.table);
```

(js_yui_low_contrast)=
### [`yui_low_contrast(page, sel)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_page_checks.js#L217)

For the tests of an app in a real browser: `page` is a page of Playwright. Finds
the texts of `sel` under the contrast of WCAG 2, in the light and in the dark
theme. The limit is 4.5, or 3 for a large text. A disabled control is exempt.
Import it from `@yuneta/gobj-ui/src/yui_page_checks.js`. It is available from gobj-ui 7.35.5.

**Returns** a promise of a list with one line for each fault. A selector that
finds nothing is a fault. The four checks below return the same.

```javascript
expect(await yui_low_contrast(page, ".NODES_CARD")).toEqual([]);
```

(js_yui_low_border)=
### [`yui_low_border(page, sel, side)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_page_checks.js#L227)

Finds the elements of `sel` with a border under 3, in both themes. `side` is
`"Top"` by default. It is available from gobj-ui 7.35.5.

```javascript
expect(await yui_low_border(page, ".NODES_COMMENT", "Left")).toEqual([]);
```

(js_yui_loud_buttons)=
### [`yui_loud_buttons(page, sel, most)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_page_checks.js#L237)

Finds the buttons of `sel` that stand out from their background more than `most`
(1.5 by default), or with an icon under 3, in both themes. It is available from gobj-ui 7.35.5.

```javascript
expect(await yui_loud_buttons(page, ".NODES_TOOLBAR button")).toEqual([]);
```

(js_yui_loud_tints)=
### [`yui_loud_tints(page, sel, least)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_page_checks.js#L249)

Finds the soft colors of `sel` that stand out from their background more than 2,
in both themes. Fewer elements than `least` is a fault. It is available from gobj-ui 7.35.5.

```javascript
expect(await yui_loud_tints(page, ".NODES_CARD .tag.is-light", 3)).toEqual([]);
```

(js_yui_window_misfits)=
### [`yui_window_misfits(page, sel)`](https://github.com/artgins/gobj-ui.js/blob/7.42.2/src/yui_page_checks.js#L320)

Finds what does not fit in the `C_YUI_WINDOW` `sel`: a window out of the screen,
a control that is not there, or content that is wider or that ends under the
window. It measures the window as it is, and at 520 x 400 px. It is available from gobj-ui 7.35.5.

```javascript
expect(await yui_window_misfits(page, ".NODE_HISTORY_WINDOW")).toEqual([]);
```
