---
name: yuneta-js-gui
description: "Rules for the JavaScript layer of Yuneta: gobj-js gotchas, logical class names in the DOM, and the conventions of every GUI (FSM actions, i18n, names of controls, tables, toolbars, icons, Bulma). Load it BEFORE you write, change or review any code of gobj-js, gobj-ui, yunos/js or the gui of an application."
---

# JS framework and GUI rules

Moved from the root `CLAUDE.md`, which keeps the prohibitions. "The general rule
above" is *GObject design rules* there.

### gobj-js gotchas

- `createElement2(["tag", attrs, children])`: the 2nd slot MUST be an attrs
  object; text/children go in slot 3 (`["p", {}, "msg"]`,
  `["ul", {}, [li1, li2]]`).
- **A string in slot 3 of `createElement2` that starts with `<` is MARKUP**
  (it runs), unless the app called `set_strings_are_text(true)` (gobj-js
  7.26.3+). Data goes in as a Text node (`text_node()` in gobj-ui); markup
  you mean goes in `html_markup('<i class="yi-…"></i>')`. gobj-ui (7.26.10+),
  `yunos/js/*` and the applications run in that mode, and their `prebuild`
  runs the check gobj-ui publishes
  (`node_modules/@yuneta/gobj-ui/scripts/check-markup-strings.mjs`; its
  `acorn` is a dependency of gobj-ui since 7.26.29, so an app need not
  declare it). So does the
  project templates' `gui/` scaffold (which takes gobj-ui from npm since
  2026-10-11; it used to vendor lib-yui). **The default does not flip in 7.x, by decision
  (2026-10-11):** the reason was an application then frozen on gobj-ui v1,
  whose markup is plain strings, taking gobj-js through `^7.22.2` -- a
  flipped default would have reached it by its range and broken it. Since
  2026-10-15 it is on v2 too and opts in like every v2 app, so that reason
  is gone; flipping the default is the user's call. Every v2 app opts
  in at startup instead. **The static check is not enough to turn the mode
  on:** it cannot see markup a helper RETURNS (an application's
  `svg(path, size)` drew every icon as text under the mode and failed 11 of
  30 e2e tests); load the app with the mode on and read the console for the
  `html_markup()` warnings before deploying it.
- `gobj_create_default_service()` DOES register in `__jn_services__`, so
  `gobj_find_service("app")` finds it — this line used to say the opposite, and
  it was checked and found wrong on 2026-08-28. `gobj_create2()` adds
  `gobj_flag_service` to a default service before building the gobj, and the
  registration is keyed off that flag. It matters beyond a lookup: a default
  service is a legal `src` for an inter-yuno message, so it can subscribe to a
  backend event and get the answer delivered to it by name (an application's
  main gclass counting open alarms for the toolbar badge does exactly that).
- `pure_child` gobjs are not auto-started by `c_yuno.mt_play` — call
  `gobj_start(child)` explicitly.
- A pure-child `C_TIMER` or `C_IEVENT_CLI` **publishes** to its parent, which
  it subscribes in `mt_create` (gobj-js 7.26.22, as in C); up to 7.26.21 it
  SENT, so a `subscriber` other than the parent never heard it.
- `c_ievent_cli` contract (C and JS): a **deliberate** `gobj_stop` /
  `gobj_stop_tree` must still deliver the transport close to the FSM so
  `EV_ON_CLOSE` reaches subscribers when a session was open. Guard the handler
  with `gobj_is_destroying(gobj)`; never detach `onclose` to silence a late
  event.
- SPA teardown order: `set_remote_log_functions(null)` FIRST, before dropping
  the websocket or destroying the shell, in every teardown path (logout,
  open-error, restore-failed) — otherwise every teardown log recurses through
  the dead socket into *"too much recursion"*.

### JS GUI DOM: logical class names on important blocks

**Mandatory in every JS GUI (gobj-ui and the `yunos/js/*` yunos alike).** When
a gclass builds DOM, tag its elements so the tree is self-describing in the
browser Inspector:

- **Root of the view:** the `GCLASS_NAME` class **plus** a logical card name,
  e.g. `class="C_AGENT_CONSOLE CONSOLE_CARD view-card"`.
- **Every meaningful child** (status line, response panel, input row, input,
  button, list…) gets a logical class, **prefixed by the view/feature name**:
  `CONSOLE_STATUS`, `CONSOLE_COMMENT`, `CONSOLE_RESPONSE`, `CONSOLE_INPUT_ROW`,
  `CONSOLE_INPUT`, `CONSOLE_EXEC`, …

**Casing: `UPPER_SNAKE`, exactly like the gclass names** — `CONSOLE_COMMENT`,
never `console-comment`. CSS/styling classes stay lowercase (`view-card`,
`is-size-7`), so in a `class` attribute the case alone tells the two
namespaces apart: **uppercase = logical block name, lowercase = styling**.
Keep the existing Bulma/utility classes; **prepend** the logical name(s).

**Logical names are independent of whatever CSS class names each app uses.**
They form their own namespace: they identify blocks, they don't style them,
and they are tied to no CSS framework or app stylesheet (Bulma today, anything
else tomorrow). Each app keeps its own styling classes alongside them —
restyling or swapping the CSS layer never renames a logical class, and adding
a logical class never requires a CSS rule.

**Why:** a bare `<pre class="is-size-7 mb-2">` is unidentifiable in devtools —
you can't tell it's "the comment line". `CONSOLE_COMMENT` makes the DOM
self-describing. These are primarily debug aids, but they **may** double as
real CSS hooks — styling them is fine when useful (e.g. the `.CONSOLE_INPUT_ROW`
rules in `gui_agent/src/app.css`).

Canonical example: `yunos/js/gui_agent/src/c_agent_console.js` (the full
`CONSOLE_*` family).

### JS GUI conventions

- **Five principles decide every view** (the user, 2026-12-16), and the rules
  of GUI below are cases of them: (1) the screen has little space, so use it
  for what the reader needs; (2) easy, and clear at once, on any device;
  (3) the attention on what is important; (4) simple, with no filler on the
  first level; (5) the detail behind a link or a button. When no rule covers
  a case, they decide it. Apply them to a view when you make it or change it
  for another reason, never as a pass over every view. The text, with the
  rules that come from each one, is in gobj-ui's README ("Conventions" ->
  *The principles of a view*).
- **EVERY action goes through the FSM — a button click IS an action.** This is
  the GUI face of the general rule above (*the OS boundary is where events are
  born*): in a browser the DOM **is** the operating system, so its callbacks —
  click, `onmessage`, `setTimeout`, `resize`, a resolved promise — are OS
  notifications and must be turned into Yuneta events. A DOM handler's only job
  is to **send an event** (`gobj_send_event(gobj,
  "EV_OPEN_CARD", {...}, gobj)`); the work belongs in the FSM action. Same for
  anything the view decides to do on its own (re-arm on reconnect, refresh,
  close). A view whose whole life happens in `ST_IDLE`, with DOM callbacks
  calling functions directly, throws away Yuneta's main debugging asset: the
  `machine` trace shows nothing, so failures can only be chased through
  WebSocket traffic and screenshots. Model the lifecycle as **states** too
  (e.g. "no topic loaded yet" is a state, not an `if(!priv.x) return` that
  silently no-ops a button), so an action arriving in the wrong state fails
  LOUDLY and names its sender. Cards/items do **not** need to be child gobjs —
  keeping them in the same gclass is fine; what matters is that every action
  crosses the automaton. Canonical example: `C_TRANGER_VIEW`
  (`yunos/js/gui_treedb`) — `ST_DISCONNECTED` → `ST_LOADING_TOPICS` →
  `ST_TOPIC_SELECTED`, with every click/`on_close`/dialog-confirm sent as an
  event. Widget plumbing that is not an action stays a plain call (Tabulator's
  `ajaxRequestFunc` must RETURN a Promise — it is a data source, not an event).
- **A `kw` must be plain JSON — never put a gobj, a widget or a DOM node in
  it.** The machine trace dumps the kw (`trace_json(kw)`), and those objects
  are circular: serializing one throws, so the first thing to break is the
  trace the FSM exists to feed. Pass an IDENTITY instead (`{key, mode}`, an
  id) and resolve it to the object inside the action — it also makes the trace
  line readable.
- **EVERY control carries a `title` AND an `aria-label`, and both are
  translatable. No exceptions.** A control is any `input`, `select`,
  `textarea`, `button` or anything that behaves as one. Write all four
  attributes at the point the control is built:

  ```js
  ['button', {class: 'FOO_SAVE button',
              title: t('save'),      'data-i18n-title': 'save',
              'aria-label': t('save'), 'data-i18n-aria-label': 'save'}, …]
  ```

  This is a floor, not a preference, and it is the rule the whole ecosystem was
  swept against: **zero controls without a name**, on the deployed page, in all
  seven SPAs. The three things it exists to stop, each of which shipped:

  - **A label is not a name.** Bulma's `field` puts the `<label>` BESIDE the
    control — no `for`, no wrapping — so it names the box for the eye and for
    nothing else; and `<label for=x>` matched against a control carrying only
    `name=x` looks right in the source and associates nothing. A `<label>` that
    WRAPS its control does name it, and is the one shape that needs no
    `aria-label`.
  - **A placeholder is not a name** either: it disappears the moment something
    is typed, and a reader is not obliged to announce it.
  - **A visible label is not enough**, because it disappears: a button whose
    text is in an `is-hidden-mobile` span is a bare icon on a phone. And where
    the visible text is the STATE (`on`/`off`, `validated`/`pending`), the
    `aria-label` is what says what the control DOES — so it must be there, and
    it must be a `t()` with its key. A LITERAL `aria-label` beside a visible
    `i18n` label is worse than none: it OVERRIDES the translated text for a
    reader.

  Two corollaries. What a WIDGET draws for itself carries no attribute anyone
  can set — Tabulator's header filters and its row-selection checkbox, Tom
  Select's box in front of the `<select>` it hides — so it is named after the
  render, and again on every rebuild (`columnsLoaded`, `renderComplete`). And
  an `<option>` is text like any other: it carries `data-i18n`, with `value`
  kept explicit, or a translated option tells the FSM to enter a mode that does
  not exist.

  **The check is not a grep**: dump `title`/`aria-label` from the DEPLOYED DOM,
  resolve each control's name the way a reader does, then switch language and
  diff. A name written onto a widget's DOM is a race with the next render, and
  only the page shows it.

  **Every key must be visible to `validate-locales`** (published by gobj-ui,
  run by every SPA's `prebuild`): a key reaches `t()` -- or a key position of
  a function in gobj-ui's `I18N_KEY_FUNCTIONS` -- as a string literal or a
  `const` bound to one; a key handed by table or variable is published by its
  module (`export const <NAME>_I18N_KEYS = [...]`) and the call is marked
  `/* i18n: <NAME>_I18N_KEYS */` (`/* i18n: data */` for data no locale can
  list); a translated text is never handed where a key is read. **The rule in
  full lives in ONE place, gobj-ui's README ("Conventions": *A control without
  a name is a bug*, *i18n: a string must be able to CHANGE language*)** --
  what the validator follows, what it refuses, where it gives up, and what
  stays invisible to it by decision (and must be checked on the page). This
  file and gobj-ui's `CLAUDE.md` used to carry copies of it, and the three
  drifted apart every round: change the rule in the README only.
- **Every text goes through i18n — and must be able to CHANGE language.**
  Passing a string through `t()` once is NOT enough: `refresh_language()` only
  re-translates a node that **carries its key**, so anything composed at render
  time stays in the old language for the life of the view. Text needs
  `i18n`/`data-i18n`; a `title`/`aria-label` needs `data-i18n-title` /
  `data-i18n-aria-label`; a composed string (`` `${key} · ${t(mode)}` ``) must be
  split so the translatable halves carry their own key (`createElement2` **trims**
  text nodes — space a separator with CSS). What a WIDGET draws (a Tabulator
  header, its paginator, a formatter) is reachable by no attribute: the view
  subscribes to the shell's **`EV_LANGUAGE_CHANGED`** (published by
  `yui_shell_language_changed`, which the app calls after switching its i18next)
  and re-renders **in the action** — never from a raw
  `i18next.on("languageChanged")` listener. Tabulator's own chrome goes through
  `yui_tabulator_lang(t)` / `yui_tabulator_relocalize(table, t)` (gobj-ui).
  **A missing key is invisible**: i18next answers an unknown key with the key
  ITSELF, so it renders in lower-case English and never changes language (that is
  how 46 strings of the treedb editor shipped untranslated); a **duplicate** key
  in a locale file is silent too (an object literal keeps the last one). Both are
  caught by the `validate-locales` gobj-ui publishes (7.26.25+): every SPA's
  `prebuild` runs `node node_modules/@yuneta/gobj-ui/scripts/validate-locales.mjs`
  and keeps NO copy (the copies had drifted into three families with different
  rules; only gobj-ui's `test-app`, whose catalog has English as the source,
  keeps its own). What is particular to an app goes in its `package.json`
  (`"validate-locales": {"attr_keys", "array_keys"}`), and plurals are
  compared per language (7.26.26+). It also scans the gobj-ui modules the app mounts, because **the
  library translates through the APP's i18next**. Details: gobj-ui's README
  ("Conventions → i18n").
- **Every SPA has a Preferences page at `/preferences`, with at least
  Theme, Language and Navigation** (rule of 2026-11-26). It is gobj-ui's
  page: `C_YUI_PREFERENCES` as the route's gclass, or its parts
  (`yui_pref_*`) in the app's own view when the app adds fields with
  actions of their own (gui_agent, gui_treedb). The app registers how it
  reads and changes its theme and its language once, with
  `yui_preferences_setup()`. The navigation is ONE for the app and the
  shell keeps it (`yui_shell_nav_mode`); every `C_YUI_NODE` tree follows
  it unless it declares a `nav_mode` of its own. A page and not a dialog:
  linkable, it survives an F5. The rule in full is in gobj-ui's README
  ("Preferences").
- **A table of an admin view: a filter on every column, the paginator
  always, the toolbar in one row** (rule of 2026-11-25). Each column of data
  has a header filter, the footer shows the paginator also when all the rows
  fit in one page, the table holds every row in the browser (local
  pagination), and each toolbar above it is a `yui_toolbar()`: one row that
  scrolls sideways on a phone, never two. On a phone the paginator itself is
  one line of icons (`tabulator.css`, gobj-ui 7.32.6). **Every table with a
  paginator remembers its rows per page** (rule of 2026-12-09, gobj-ui
  7.33.3), per table and per browser: the same `persist_id` to
  `yui_table_paging()` and `yui_table_wire()`, or
  `yui_table_restore_page_size()` + `yui_table_keep_page_size()` for a table
  that pages from the backend. The admin views are
  the treedb editor of each app, the accounts views, `gui_treedb` and
  `gui_agent`. The
  one exception is the records of a timeranger2 topic, which page from the
  backend. The rule in full, and the helpers of `yui_table_standard.js`
  (`yui_table_paging`, `yui_table_filters`, `yui_text_filter` for a cell that
  shows something else than its value, `yui_tree_filter` for a `dataTree`,
  `yui_table_wire`), are in gobj-ui's README ("Conventions" -> *A table: a
  filter on every column, the paginator always, the toolbar in one row*).
- **A tab does not repeat its name, and a row of controls stays still**
  (rule of 2026-12-16). The label of a tab names what it shows, so its
  content does not show the name again as a title. The controls of a row do
  not move when the reader changes tab or when the data changes: nothing with
  a width that changes (a name, a count, a state) goes before them in their
  row. The rule in full, with its example and its check, is in gobj-ui's
  README ("Conventions" -> *A tab does not repeat its name, and a row of
  controls stays still*).
- **Indentation is always FOUR spaces.** Anywhere structure is shown as
  indentation — a rendered tree (site map, JSON viewer), a `<pre>` dump, any
  `JSON.stringify` that reaches the screen — one level is four characters:
  `JSON.stringify(v, null, 4)`, never `2`. Rendered trees indent in **`ch`**
  (`padding-left: 4ch`), not `rem`, so the guides follow the row's own
  monospace font instead of drifting from the text at some zoom level. **Why:**
  the reader is using the indentation to see the shape, and a shape whose width
  changes between two panels of the same app is one more thing to decode.
- **No transitions/animations.** Menus, popovers, tooltips and state changes
  appear instantly — no fade/slide/glide. If a third-party lib injects
  transition CSS, override it (`transition: none !important`). Don't add
  decorative animation unless explicitly requested.
  **A mark of work in progress always moves** (user, 2026-12-02: *"El
  movimiento de los spin sí está permitido"*): a spinner, Bulma's
  `is-loading` and a `progress` with no value are not decoration, and a still
  one says nothing. They move also under `prefers-reduced-motion: reduce` (an
  Android with "Remove animations" stopped them in an app that honoured it),
  so no `prefers-reduced-motion` rule and no `animation: none` may reach them.
  A blanket `animation: none` on `*` stops a `progress` and a `.loader` (not
  `is-loading`, whose spin is a `::after`): exclude them,
  `*:not(progress):not(.loader)` (gobj-ui's schema editor).
- **Buttons in rows: icon required; label optional, icon-only when it doesn't
  fit.** Every button in a row that gets narrow on mobile carries an icon.
  **Keep the text label** when the labelled row still fits at the narrowest
  supported width (~360px) **in the longest supported locale** — a bare icon is
  always less legible, and two bare icons side by side read as the same
  control. Drop to icon-only (`<span class="is-hidden-mobile">Label</span>`)
  only when it would not fit. **Decide this once, at design time, against the
  longest locale — never measure at runtime:** the width depends on the
  language (`raw json` vs `JSON crudo`), so a measured rule shows text in
  English and icons in Spanish in the same toolbar, and flips shape on
  `EV_LANGUAGE_CHANGED`. The `title` + `aria-label` are mandatory here as
  everywhere (see the rule above) — icon-only is simply the case where they
  are the ONLY name. Verify against the real stylesheet — jsdom does not load
  Bulma, so it cannot catch this.
  Canonical pair: `C_YUI_TREEDB_TOPICS`'s toolbar never holds more than two
  buttons, so its labels stay on mobile (a deliberate, commented exception);
  `C_YUI_TREEDB_GRAPH`'s has many more and keeps `is-hidden-mobile`.
- **Bulma helpers carry `!important`** (`.is-flex`, `.is-hidden`): a bare
  inline `style.display = 'none'` loses to them. Toggle `is-hidden`, or use
  `style.setProperty('display', 'none', 'important')` /
  `removeProperty('display')`. jsdom tests don't load Bulma CSS and can't
  catch this — verify display toggles against the real stylesheet.
- **`yui_icons.css` (gobj-ui) is a small CSS-mask set, not FontAwesome** — an
  undefined `yi-*` class renders as a solid black square. Grep the real set
  before using an icon
  (`grep -oE '^\.yi-[a-z0-9-]+::before' src/yui_icons.css`); a missing glyph
  is added as a deliberate mask rule, never referenced on hope. **Every icon
  is 1em TALL** (gobj-ui 7.32.6): a glyph wider than tall goes into the
  width list of `yui_icons.css` (1.125em for a 576 viewBox, 1.25em for 640),
  and `yui_icons.test.js` names one that is missing. A glyph of a toolbar
  goes through `yui_toolbar_icon()`, the one size of every toolbar (1.25rem),
  in buttons of one height (no `is-small` beside a normal button). **A tab
  and a menu entry take the same size** (gobj-ui 7.32.7; before, their 16px
  glyphs looked smaller right under a toolbar): `['span', {class: 'icon'},
  [yui_toolbar_icon(icon)]]`, never an `icon is-small` with a bare `<i>`.
  So does the title bar of a `C_YUI_WINDOW` (its icon, and the minimize /
  maximize / close SVGs in a box of that size) and the header of a shell
  dialog (back, close), gobj-ui 7.32.9. Import the helper from
  `yui_toolbar_icon.js` where no toolbar is drawn: `yui_toolbar.js` brings
  the keys of its scroll arrows to every app. The app bar, the icon bar, the
  cards and the dock of windows are other bands, with their own sizes.
- **One icon shape per meaning — never reuse a glyph because it is there.**
  The shape says what the control does:

  | Shape | Meaning | Icons |
  |---|---|---|
  | chevron | opens or closes ONE thing, or scrolls | `yi-chevron-*` (row handle, pill, toolbar scroll, period nav) |
  | shafted arrow | steps through a sequence, or goes back | `yi-arrow-up/down/left/right` (layout stepper, back) |
  | tree box | one LEVEL of the whole tree | `yi-square-minus` / `yi-square-plus` (fold stepper) |
  | double chevron | ALL of it | `yi-angles-down` / `yi-angles-up` (expand / collapse all) |

  **Why:** until gobj-ui `7.23.147` the chevron did four jobs, several in ONE
  row — the treedb graph's toolbar had four `chevron-down`s (two select
  carets, next layout, one more level), and "expand all" everywhere was a row
  handle's chevron rotated 90° by CSS, because it was "the only one
  available". A new meaning gets its own mask (the paths come from
  FontAwesome Free, solid; the set already mixes 6.x and 7.x) and never a
  rotation of an existing one. Before adding a control, look at what else is
  in the row: two controls with the same shape and different actions is the
  bug. The native `<select>` caret is a chevron-down too — do not put a
  chevron-down button beside one.
