# Qt `.ui` screens in MFF — design (draft for the user's approval)

The user's answers so far (03/12/2026, via master): questions 1, 2, 4, 5 and 6 (§13), question 3 decided by master, and the rule that pages follow MFF's CSS while each window's organisation, button places and actions are ported faithfully. Approved by the user on 03/12/2026 ("we can try crystaleye").

**UI only (the user's rule, 03/12/2026).** The MFF modules crystaleye, guidamx, scouteum, cremp and temcontrol are UI only, as much as possible. Every feature lives in Nucleo and the matching C++ program, never in the MFF module:
- the bindings name only reads, steps and the renderer's own client actions (§4.2);
- what a user may do is the program's decision, made from the facts Nucleo gives it, such as the user's MFF roles (`api.md` §1.2);
- a module registers only its screens and the components that draw custom widgets.

**Built (0.21.0, phase 1):**
- `nucleo-uic` and `nucleo_add_screens`;
- `screens_dir` and the screen routes;
- the client's screen rules and the MFF roles;
- the batch quick call;
- the app event stream;
- `?max=` previews;
- `ScreenAnswer`.

Tested by `tests/screens_test.py`.

DESIGN ONLY: nothing is built until the user approves it. This follows the user's decision of 03/12/2026 (via master) and the brief `ui-converter-brief.md`.

Nucleo leads, and owns the converter, the two file formats and the serving. mff-core owns the renderer; its design is `mff-core-screen-renderer-design.md` (shared notes, 03/12/2026), and this document takes its shapes and answers its questions (§8). Each program's session writes its bindings; for CrystalEye that is crystaleye.

Order: CrystalEye, then guida-MX, CREMP, TemControl, Scouteum.

## 1. The idea in one paragraph

A program's Qt Creator `.ui` files stay the reference. At build time, the program's CMake turns each `.ui` into a **screen description** (JSON). The program's session writes one **binding file** per screen, saying what each widget shows and what it does through Nucleo. A check fails the build when something is unbound. The program installs both files with its other files; Nucleo serves them for the version it actually runs. MFF's core draws any description with one generic React renderer, in the MFF theme, and wires the bindings through core's backend to Nucleo. When a `.ui` changes, the next build of the program changes the MFF page.

```
 .ui (Qt Creator) ──nucleo-uic──► <screen>.screen.json ─┐
 <screen>.bind.json (program's session) ──check──────────┤  installed with the program
                                                         ▼
                       Nucleo: GET /apps/{app}/screens/{id}  (or the instrument's agent sends them)
                                                         ▼
          core backend (/api/screens/...)  ──►  coreApi.ui.ScreenHost (React, MFF theme, viewer + Focus)
```

## 2. The converter (`nucleo-uic`, part of the Nucleo SDK)

- **What it is.** A command-line program in the Nucleo SDK that needs Qt Core only. It reads `.ui` XML with `QXmlStreamReader`, following Qt's schema (`ui4.xsd`, Qt 6.11). It does not run any widget code. The output is the same on every machine, so golden files can be checked in.
  - **Rejected alternative:** loading the `.ui` with `QUiLoader` and walking the live widgets. That needs QtWidgets, every custom widget's plugin, and a display.
- **CMake.** `nucleo_add_screens(<target> SCREENS main.ui setup.ui BINDINGS screens/ COMMANDS commands.json)`, from `NucleoConfig.cmake`. It:
  - runs `nucleo-uic` on each `.ui`;
  - runs the binding check (§4.8);
  - installs `<screen>.screen.json`, `<screen>.bind.json` and the icons the screens use into `share/<app>/screens/`.
  - **A failed check fails the build.**
- **What it keeps.**
  - The widget tree, and every `objectName`. Every interactive widget must have a name the program chose; Qt Creator's defaults such as `pushButton_3` are reported (§4.8).
  - The Qt class, with promoted widgets keeping their class name and header.
  - The properties listed in §3.3.
  - Layouts: kind, margins, spacing, stretch factors, and grid row, column and spans.
  - Spacers, size policies, minimum, maximum and fixed sizes.
  - Splitter orientation and the starting sizes.
  - The tab order, and button groups.
  - `QAction`s with text, shortcut, checkable and icon; menus, the menu bar, tool bars and the status bar.
  - `buddy` links between labels and fields.
  - Icons from `.qrc` resources: copied into the screens folder as files, and named in the description.
- **What it drops: all Qt styling** (the user's rule, 03/12/2026). The pages follow MFF's CSS, the theme. What is ported faithfully is each window's organisation, where every button sits, and what it does.
  - Stylesheets, fonts, palettes, colours, borders, gradients and pixel sizes are not written into the description.
  - When a colour carries a meaning, it is not a style. Examples are a job's state or a failed count shown in red. The program's bindings then give it as a theme role with an expression (`role`, §4.1), as data, never as a Qt colour.
- **Secrets never leave the build.** guida-MX's `dialogccp4cloud.ui` holds preset CCP4 Cloud ids as combo box items.
  - A binding can mark a widget `"private": true`. Its items, text and placeholder are then not written into the description, and the page fills it only from a read the program controls.
  - The converter also refuses, and fails the build on, any string that looks like a credential, unless that widget is marked private. A credential here means: a widget whose objectName contains token, key, secret or password and that has text or items, or a run of 20 or more letters and digits with no spaces, in any text or item.
  - The failure message names the widget, never the value.
- **What it refuses.** A Qt class that is not in §3.4 and not declared custom stops the build, naming the file and the widget. An unknown class never reaches a page as a blank.
- **`<connections>` in the `.ui`** (signal → slot): reported as a warning. Behaviour belongs in the bindings, not in the `.ui`.

## 3. The screen description (`<screen>.screen.json`, format 1)

Nucleo owns this format. Its shape is mff-core's §2, with these names.

```json
{
  "format": 1,
  "kind": "screen",
  "app": "crystaleye",
  "screen": "main",
  "title": "CrystalEye",
  "program": {"name": "crystaleye", "version": "1.0.48"},
  "source": {"file": "mainwindow.ui", "sha256": "…"},
  "converter": "nucleo-uic 0.21.0",
  "top": "window",
  "root": { "name": "centralwidget", "class": "QWidget", "layout": { … } },
  "menubar": [{"name": "menuFile", "title": "&File", "items": ["actionOpen", "-", "actionQuit"]}],
  "toolbars": [{"name": "mainToolBar", "items": ["actionRefresh", "actionScore"]}],
  "statusbar": {"name": "statusbar"},
  "actions": {"actionOpen": {"text": "&Open…", "shortcut": "Ctrl+O", "checkable": false, "icon": "icons/open.svg"}},
  "tab_order": ["plateCombo", "inspectionCombo", "plateMap"],
  "button_groups": {"scoreGroup": ["score0", "score1", "score2"]},
  "custom_classes": {"PlateMapView": {"header": "platemapview.h", "extends": "QWidget"}}
}
```

- **`top`:** `window` (QMainWindow), `dialog` (QDialog) or `panel` (a QWidget form).

### 3.1 Node

```json
{"name": "plateCombo", "class": "QComboBox",
 "props": {"toolTip": "Plate", "editable": false, "enabled": true},
 "size": {"min": [120, 0], "max": null, "fixed": null, "policy": ["Expanding", "Fixed"], "stretch": [0, 0]},
 "buddy_of": null,
 "layout": null,
 "pages": null}
```

- **Containers.**
  - A container holds its children in `layout` (§3.2).
  - The page containers instead have `pages`: QTabWidget, QStackedWidget and QToolBox. Each page is `{"node": Node, "title": "…", "icon": …}`.
  - QSplitter has `"split": {"orientation": "horizontal", "sizes": [300, 900], "children": [Node, …]}`.
  - QScrollArea has one child node.
  - A QGroupBox is a node with a `title` and `checkable` prop, plus its layout.
- **Nested screens.** A promoted widget whose class has its own `.ui` in the same program is an **include**: `{"name": "leftPanel", "class": "LeftPanel", "include": "leftpanel"}`. The renderer draws that screen in place, with its own bindings. CrystalEye's main window nests ten such views (LeftPanel, DropView, PlateMapView, …).
  - An included screen shares the page variables of the top-level screen that holds it, so a plate chosen in the left panel is `$plate` in the drop view.
  - The build check refuses an include cycle.
- **Absolute geometry.** A widget placed by `geometry` with no layout keeps `"geometry": [x, y, w, h]`, and its parent has `"layout": {"kind": "absolute", "size": [w, h]}`. guida-MX's main window (1900×1000) and its CCP4 Cloud dialog are built this way, with no layout at all.
  - The renderer draws such a form **scaled to the available width**, keeping every position and size in proportion, as a picture of the Qt window would be.
  - Text keeps MFF's compact size, and there is a minimum scale below which the page scrolls.
  - The check warns. guida-MX moves its two layout-free windows to layouts in Qt Creator (§13, question 5); the absolute drawing stays as a fallback.

### 3.2 Layout

```json
{"kind": "grid", "margins": [6, 6, 6, 6], "spacing": [6, 6],
 "items": [{"node": Node, "row": 0, "col": 1, "row_span": 1, "col_span": 2, "align": "left|vcenter"},
           {"spacer": {"orientation": "horizontal", "policy": "Expanding", "size": [40, 20]}, "row": 0, "col": 3}],
 "stretch": {"rows": [0, 1], "cols": [0, 0, 1]}}
```

- `kind` is `vbox`, `hbox`, `grid` or `form`. A form's items carry `"role": "label" | "field" | "spanning"`.
- `items` are in Qt's order. A box layout's per-item stretch is `items[i].stretch`.

### 3.3 Properties kept

These are kept per class, with values in plain JSON: strings, numbers, booleans and `[w, h]`.
- **All widgets:** `text`, `title`, `toolTip`, `statusTip`, `whatsThis`, `placeholderText`, `enabled`, `visible`, `checkable`, `checked`, `readOnly`, `maxLength`, `inputMask`, `echoMode`.
- **Numeric fields:** `minimum`, `maximum`, `singleStep`, `decimals`, `suffix`, `prefix`, `value`.
- **Lists and tabs:** `currentIndex`, `orientation`, and items declared in the `.ui` (combo box items, list items, table headers).
- **Dates:** `displayFormat`, mapped to dd/MM/yyyy. Shown dates always follow the MFF rule; the `.ui`'s format is not used for display.
- **Text and frames:** `wordWrap`, `alignment`, `frameShape` (only to tell a line from a box).
- **Images:** `pixmap` (an icon file) and `iconSize`.

### 3.4 Qt classes and layouts covered

The list is fixed from the five programs' inventories. Nucleo may not read their repositories, so each session sends its own. Requested on 03/12/2026 from crystaleye, guida-mx and cremp; TemControl and Scouteum have no live session today.

From CREMP's (18 `.ui` files) and guida-MX's (4) inventories, both received 03/12/2026, and the usual set of Qt Designer classes until CrystalEye's arrives:
- **Basic widgets:** QWidget, QFrame (with Line), QLabel, QPushButton, QToolButton, QCheckBox, QRadioButton.
- **Input fields:** QLineEdit, QPlainTextEdit, QTextEdit, QTextBrowser (read-only text), QSpinBox, QDoubleSpinBox, QComboBox, QSlider, QScrollBar, QDateEdit, QDateTimeEdit.
- **Display:** QProgressBar, QDialogButtonBox.
- **Containers:** QGroupBox, QTabWidget, QStackedWidget, QToolBox, QSplitter, QScrollArea.
- **Item views:** QTableView/QTableWidget, QTreeView/QTreeWidget, QListView/QListWidget.
- **Window parts:** QMainWindow, QDialog, QMenuBar, QMenu, QToolBar, QStatusBar.
- **Layouts:** QGridLayout, QHBoxLayout, QVBoxLayout, QFormLayout, spacers, and no layout (absolute geometry, §3.1).
- **Not used by CREMP or guida-MX:** QTableView, QTreeView, QListView, QTreeWidget, QToolBar, QToolBox, QGridLayout, and model classes. Both use item widgets only (QTableWidget, QListWidget), filled in code. These stay in format 1 but can wait until a program needs them.
- **CrystalEye (12 `.ui` files, received 03/12/2026):** adds QToolButton, QTableView (with sorting and a filter box, from bindings), QTreeWidget, and QMenu with two actions. It uses no toolbar.
- **Custom (promoted) classes seen:** ImageView (CrystalEye: zoom, pan, click as a fraction, numbered marks; a core built-in, agreed with mff-core), PlateMapWidget (CrystalEye; a registered custom widget of mff-crystaleye until a second program needs one), QCustomPlot (CREMP 4 plots; guida-MX 3, made in code), QPdfView (CREMP and guida-MX reports), MarkedProgressBar (CREMP), PieChartWidget (guida-MX, made in code).
  - Plots and PDF views appear in more than one program. Core should provide them once, as shared components: `PdfView`, and `Plot` drawn from a small series description that the program's read returns (`{"kind": "line|scatter|bars", "series": [...], "limits": [...]}`).
  - They should not be written again per module.

The table in §10 gets the real counts per program when the inventories arrive. A class that only one program uses can go into that program's phase rather than the first release, as mff-core's spike proposes with 12 classes.

## 4. Bindings (`<screen>.bind.json`, format 1)

Written by the program's session, checked at build time, served with the description.

```json
{
  "format": 1, "kind": "bindings", "app": "crystaleye", "screen": "main",
  "roots": ["wellimages"],
  "vars": {"plate": {"default": null, "persist": true}, "drop": {"default": null}, "scope": {"default": "mine", "persist": true}},
  "reads": {
    "plates":  {"quick": "plates.list", "args": {}, "refresh": {"events": ["plates.changed"], "poll_s": 0}},
    "wells":   {"quick": "plate.wells", "args": {"plate_id": "$plate"}, "when": "$plate != null"},
    "records": {"quick": "plate.records", "args": {"plate_id": "$plate"}, "refresh": {"events": ["scores.changed"]}}
  },
  "widgets": {
    "plateCombo": {"items": "reads.plates.plates", "label": "barcode", "value": "id", "var": "plate", "persist": true},
    "score3":     {"on": {"clicked": [{"quick": "score.add", "args": {"well_drop_id": "$drop", "level": 3}},
                                       {"refresh": "records"}]},
                   "enabled": "$drop != null"},
    "plateMap":   {"custom": "PlateMapView", "props": {"wells": "reads.wells.wells", "selected": "$drop"}, "var": "drop"},
    "statusbar":  {"shows": "reads.records.summary"},
    "notesEdit":  {"local": true},
    "debugPanel": {"unsupported": "Qt only: developer tools"}
  },
  "actions": {"actionRefresh": {"on": {"triggered": [{"refresh": "*"}]}},
              "actionSettings": {"on": {"triggered": [{"client": "openScreen", "screen": "setup", "as": "dialog"}]}}}
}
```

`roots` lists the app's file roots (registration `file_roots`) that the screen's images and PDFs come from. Core serves a root and path only when a served binding or read names that root for the screen, and refuses path traversal itself; Nucleo checks the path stays inside the root as it does today. The build check refuses a root that is not in the registration.

`vars` are the screen's page variables. `persist: true` makes core keep one per user. The program's session chooses which, for example CrystalEye's staff scope and its Plate links search, sort and last choices, which are kept in QSettings today. A var without `persist` lasts while the page is open.

### 4.1 What a widget's binding may say

| Key | Meaning |
|---|---|
| `shows` | A value to display (label text, field value, progress), as a path such as `reads.<read>.<path>`, `state.<path>` (an instrument), or `$var`, or a text with `${…}` parts (`"Drop ${$d.number}"`, 0.23.0). Optional `format`: `date`, `datetime`, `number:2`, `bytes` or `percent`. Dates are shown dd/MM/yyyy. |
| `items`, `label`, `value` | The options of a combo box, list or radio group, from a read; which field is the label and which is the value. |
| `where` | A filter on `items`, `rows` or a `repeat` list: an expression over `$it`, the list item, e.g. `"$it.picture == $picture"` (CrystalEye's marks of the shown picture). |
| `rows`, `columns`, `mode` | Item views: the rows (a list in a read), the columns `[{key, title, format, sort}]`, and `mode` `client` (≤ 2000 rows) or `server`. In server mode the read takes `{offset, limit, sort, filter}` (mff-core §7). |
| `var` | The screen variable the widget's value or selection is kept in (`vars`). Other bindings use it as `$name`. `$objectName` also gives a widget's current value directly. |
| `persist` | Whether the renderer keeps the value per user. Inputs are kept by default (mff-core §6). |
| `on` | Event → a list of steps (§4.2). The events are Qt's names: `clicked`, `toggled`, `changed`, `activated`, `triggered`, `selected`, `double_clicked`. |
| `enabled`, `visible`, `checked` | An expression (§4.3). |
| `role` | A theme role (`danger`, `warn`, `ok`, `muted`, `accent`) from an expression, when a colour carries a meaning: `{"danger": "$job.state == 'failed'"}`. It is never taken from a Qt stylesheet. |
| `custom` | The React component that draws a promoted widget, by registry name, with its `props` (expressions or paths). |
| `needs_lease` | Instruments: disabled unless the user holds the lease (§6). It is true by default for every widget that sends a control command. |
| `repeat` | A widget drawn once per item of a list, as `$<as>` in its bindings. The template is either another screen (`"screen": "jobcard"`, CREMP's job cards in a wrapping flow) or **a hidden widget in the same `.ui`** (`"template": "scoreButtonTemplate"`, CrystalEye's 0–9 score buttons, its well-order buttons, its model check boxes and its "Drop N" buttons): `{"items": "reads.setup.levels", "template": "scoreButtonTemplate", "as": "level", "flow": "wrap"}`. A template widget is not drawn itself; the Qt window may use the same hidden widget as its prototype. |
| `key` | A keyboard key for this widget's main event: `"0"`…`"9"`, `"Escape"`, `"F5"`. In a `repeat` it can be an expression (`"$level.level"`). Keys are ignored while a text field has focus. A `QAction`'s shortcut in the `.ui` needs no binding key. |
| `context` | A right-click menu: `[{"text": "Copy", "steps": [{"client": "copy", "from": "selection"}]}]`. guida-MX's results-table Copy and CREMP's "Remove selected" are this case. |
| `task_form` | A task's parameter form drawn from its task JSON (`GET /apps/{app}/tasks/{task}`), by the renderer's built-in form: `{"task": "$task", "project": "$project", "job": "$job", "read_only": "…"}`. CREMP's window builds its form in C++ with no `.ui`, from its own older copies of 4 task files compiled into the window (`resources/tasks_json/`), not from the task JSON Nucleo loads (cremp, 03/12/2026). The page uses Nucleo's task JSON, so it follows what Nucleo validates and runs. |
| `private` | Never publish this widget's static text or items (above, §2). |
| `page` | The page a QStackedWidget or QTabWidget shows: an expression giving the page's objectName or index. A `var` on the same widget keeps the user's tab. |
| `none` | A combo box's empty first entry, with this label (its value is null). |
| `multi`, `value` | Item views: several rows may be selected (the `var` then holds a list), and the row field kept as the selection's value. |
| `sort_var`, `filter` | Item views: the var that keeps the user's sort column and direction (persist it to keep it), and an expression whose text filters the rows on all columns (`"$filterEdit"`). |
| `tree` | A QTreeWidget drawn from flat rows: `{"key": "id", "parent": "parent_id"}`. |
| `var_key`, `default_item` | On a repeated check box: `var` holds the list of ticked items' keys, `var_key` is the item's key (`"$model.id"`), and `default_item: true` ticks items not seen before. |
| `colour`, `colour_swatch` | A colour that is **data from the program** (for example a score level's colour set in CrystalEye's Setup) on a button, or as a small swatch. It is never a Qt stylesheet colour. |
| `image` | A picture on a label or button: `{"root": "<file root>", "path": <expr>, "max": 256}` (§5.4). |
| `format` | `date`, `datetime` (shown dd/MM/yyyy), `number[:n]`, `bytes`, `percent`, `text`, or `html` (rich text from the program, sanitised by the renderer). |
| `tooltip` | A tool tip from data (0.23.0): an expression or a text with `${…}` parts, e.g. on a repeated button `"Score ${$level.level}: ${$level.description}"`. A static tool tip stays in the `.ui` (`toolTip`). |
| `edit_var` | Item views with editor columns (0.23.0, agreed with mff-core 04/12/2026): the var that holds the table's rows with the user's unsaved edits, passed whole to a save step (`{"quick": "setup.save", "args": {"levels": "$levelRows"}, "writes": true}`). CrystalEye's Setup > Scoring tables are this case. Rules:<br>• The rows of the read are copied into the var only while it is clean or null, so a refresh never overwrites unsaved edits. It is clean again after a `writes: true` quick that takes the var as an argument answers `ok`. `{"set": "<var>", "value": null}` discards the draft, and the rows are copied again.<br>• Rows are matched by the table's `value` key (default `id`), which must be unique and stable. The table draws from the var, and does not re-sort while a cell is being edited.<br>• Text and number cells commit on Enter or on leaving the cell; then the editor's `on.changed` runs, if given, with `$row` (updated) and `$value`.<br>• `persist` on the var keeps the unsaved draft over leaving or reloading the page (drafts are not lost).<br>• All the arguments of one request stay under 64 KB.<br>The build check refuses an `edit_var` that is not a declared var, is the same var as the table's `var` (the selection), is on a widget without `rows` and an editor column, or is written by anything else than its table and the null `set`. |
| `editor` (in `columns`) | An editable cell: `{"kind": "text"|"number"|"colour"|"choice"|"check", "items", "label", "value", "enabled", "on": {"changed": [steps]}}`; in its expressions and steps `$row` is the row and `$value` the new value. |

In the steps of a widget's events, `$item` is the item chosen (combo box, list or table row). A custom widget's component names its own events, for example `clicked_at`, and their data is `$event`. `in` takes any list: `$model.id in $models`.
| `local` | Pure page state with no Nucleo call (a filter box, a tab). |
| `unsupported` | Not drawn in MFF, with the reason (a Qt-only tool). |

### 4.2 Steps

Steps run in order. A step that fails stops the list, and its errors are shown (§5).
- `{"quick": "<name>", "args": {…}}`: a quick request of the program. Add `"project": "$var"` to run it in a project folder (Nucleo 0.19.0).
- `{"submit": "<task>", "params": {…}, "project": "$var", "key": "…"}`: a job.
- `{"command": "<name>", "args": {…}}`: an instrument command. It needs the lease if it is a control command.
- `{"set": "<var>", "value": <expr>}` and `{"set": "<var>", "from": "result.<path>"}`.
- `{"step": "<var>", "by": 1, "in": "<list path>", "key": "<field>"}`: the next or previous item of a list, stopping at the ends. `"wrap": true` makes it wrap around. CrystalEye's previous/next well and drop steppers use this. `"is_first"` and `"is_last"` of the same step can be used in expressions: `first($well, reads.wells.wells, "id")`, `last(...)`.
- `{"refresh": "<read>"}`, or `"*"` for every read.
- `{"confirm": "<text>"}`: core's confirm dialog. Cancelling stops the list.
- `{"toggle": "<var>"}` flips a true/false var; with `"value": <expr>` it adds that value to a list var, or removes it if present.
- `{"client": "<action>", …}`: one of the renderer's own actions; a module adds none (UI only).
  - Actions: `openScreen` (`"screen"`, `"as": "dialog"|"tab"`), `closeScreen`, `copy`, `download`, `pickServerFolder`.
  - `play`: `{"client": "play", "step": <var>, "in": <list>, "key": <field>, "every_ms": 800, "running": <var>}` steps the var through the list on a timer while `running` is true (CrystalEye's history Play).
  - `stop`.

Arguments are expressions or literals. `${…}` inside a string builds text, e.g. `"P${$plate}"`.

- An argument whose expression does not resolve is sent as `null`, not left out.
- A read's `args`, `project` and `when` may use another read's answer (`reads.<other>.<path>`): it runs once that answer is there (core 0.1.287).

**Order and stale answers (the renderer's rules, for every screen).**
- Steps that write (`quick` with `"writes": true`, `submit`, `command`) run one at a time per screen, in click order. CrystalEye's write queue is this case.
- A step list with no writing step is not queued: such lists run side by side.
- When a read is asked again before its answer arrives, the older answer is dropped.

### 4.3 Expressions

The language follows mff-core §2. There is no JavaScript and no `eval`. Nucleo's checker and core's renderer each implement the same grammar, and both run the test file `tests/screens/expressions.json` (cases with expected results):

```
expr    := or
or      := and ("or" and)*
and     := not ("and" not)*
not     := "not" not | cmp
cmp     := sum (("=="|"!="|"<"|">"|"<="|">=") sum | "in" list)?
sum     := atom
atom    := "$"name | "$it" ("." name)* | path | number | string | "true" | "false" | "null" | "(" expr ")" | func
path    := ("reads"|"state"|"lease"|"vars"|"program") ("." name | "[" number "]")*
func    := ("isEmpty"|"count"|"len"|"first"|"last") "(" expr ("," expr)* ")"
list    := "[" (expr ("," expr)*)? "]"
```

An expression with a path that does not resolve is false, and its widget shows empty. `program.version` and `program.name` come from the screen description, for example a version label.

The case file carries `"grammar": 1`. Nucleo owns it. Each new version goes to mff-core as a file in the shared notes, with its sha256; core vendors a copy and checks the hash.

### 4.4 Answers of reads and steps (one convention for every program)

A quick request or command used by a screen answers this object:

```json
{"ok": false, "message": "This drop is already scored by you.", "errors": {"score3": "already scored"}, "result": {…},
 "events": ["scores.changed"]}
```

- **Every** request a screen uses answers this object, whoever else calls it: one shape per request, not one per caller. Nucleo does not tell the tools whether the caller is a screen. A 200 answer without `ok` (or an array) is a program error (`bad_answer`), shown on the page and never guessed (core 0.1.285, 04/12/2026).
- `ok`: when false, the renderer shows `message` and puts each `errors` entry at its widget. It also takes its keys from the `.ui`'s objectNames.
  - On a step: `message` is shown ("The request failed" when there is none), each `errors[objectName]` under that widget (any class), `events` are still handled, the remaining steps stop, and `result` is ignored.
  - On a read: `reads.<name>` is undefined, the message is shown until that read next works, and its `errors` and `events` are ignored.
  - Nucleo's own failure (`502 {"error": {"code", "message"}}`) is handled as `ok: false` with the message "Nucleo: <message>".
- `result`: what the read or the step gives back. `reads.<name>.<path>` resolves inside `result` (no `result`: undefined). `{"set": "<var>", "from": "result.<path>"}` reads the `result` of the latest quick before it in the same step list.
- `events`: app events this action caused. Nucleo publishes them (§5.3) so that other open pages refresh.
- `nucleo-tools` gets a helper for this answer, `ScreenAnswer`. An instrument agent's reply uses the same object in `data`.
- Today a quick request that fails exits with `{"error": …}` and answers 502 `tools_failed`. A screen action answers 200 with `ok: false` instead, so a refusal is not an error.
- **Rules that live in C++ stay there.** The quick request re-checks everything, and the browser is never trusted (mff-core §7). The `.ui`'s own limits (min, max, maxLength, validators) and the simple `enabled` expressions are a convenience on the page.

### 4.5 Program behaviour that has no `.ui` form (CrystalEye's `Session`)

CrystalEye keeps its browsing state and behaviour in a C++ class `Session`: the selection, filters, plate order, write queue, the next drop after scoring, drop stepping, and which marks belong to a picture. It has no `.ui` form. The design splits it three ways, so that no program logic is written a second time in React:
1. **Browsing state is page variables** (`vars`), kept per user by core: selected plate, inspection, well, drop, view, filters, ticked models, plate order, scope. This includes the Plate links search and sort and the staff scope choice, which are kept in QSettings today. Simple moves use `set` and `step`.
2. **Facts the program computes come in the answers.** Examples are whether the user may record on this picture (`can_record`, with the message why not), the drop to show after a score (`next` in `score.add`'s answer, set by a step), which marks belong to a picture, and a drop's heat colour as a role or palette index. The program keeps one place for each rule and both the window and the page use it. crystaleye adds the fields its replies lack.
3. **Ordering and stale answers** are the renderer's general rules (§4.2).

crystaleye's list of the facts its answers would add (03/12/2026; not built, to be agreed when its bindings are written):
- `can_record` and `record_message`;
- `next_drop` from `score.add` (with `next` and `sort` arguments);
- `picture` on each mark and score;
- a new `plate.heat` (level, role or palette index, and the hover text per drop, plus the threshold);
- `counts` and a per-drop `score_summary` text;
- `first` and `latest` flags on pictures;
- `available` per scoring model.

Nucleo hosts no per-screen session process. A program that needs more than this (none of the five, as far as the inventories show) would answer with the facts, not move its logic into bindings.

### 4.6 Custom widgets

A promoted widget is drawn by the component registered under its class name in core's registry (mff-core §5). Image views, plate maps, plots and 3D views are written once in the module's React code. A missing component is a labelled box on the page and a build warning, but only if the binding's `custom` names a component that the module's manifest does not declare.

### 4.7 Shared data shapes for built-in components

Core ships these components once, registered under the Qt class names, and a module may still register its own under the same name. The programs' reads deliver their data in the shapes below, which Nucleo owns.

**`task_form`: the task JSON, schema 1** (`docs/tools-guide.md` §5, `design.md` §7.2). This is the format the window's `ParameterForm` uses; no second format is made for MFF.
- **Types:** `checkbox`, `integer`, `real`, `text`, `combobox`, `checklist`, `stringlist`, `file`, `folder`, `folder_list`, `job_picker`. Any other type is refused by Nucleo when it loads the task.
- **Keys:** `id`, `type`, `label`, `tooltip` (the help), `default`, `default_from_prefs`, `required` (enforced at submit), `min`, `max`, `decimals`, `options` (`[{label, value}]`: the enum), `options_from` (`{quick, args}`, run in the project folder), `job_types`, `status_filter`, `filter`, `dialog_start_dir_from_prefs`, `group`, `visible_if` and `enabled_if` (`{"param", "equals"}`).
- **Groups:** the task's `groups` (`[{id, title, collapsed}]`).
- **Units** are part of the label, as now ("Cs (mm)"). There is no separate units key, and `depends_on` is expressed by `visible_if`, `enabled_if` and the `${id}` in `options_from` args.
- **Folder and file kinds:** `file`, `folder` and `folder_list` use core's server-folder picker.
- **Format number:** the task JSON's `schema`, 1 today.
- **CREMP (cremp, 03/12/2026).** The 7 task files Nucleo loads use only checkbox, checklist, combobox, file, folder, folder_list, integer, job_picker, real and text.
  - The `slurm_target` type (param `run_mode`) exists only in the window's own older copies. Nucleo's `execution` block does that job, so MFF needs no such type.
  - The window's copies differ from Nucleo's files; for example, Nucleo's `import_epu` has `microscopes_json`. The page follows Nucleo's files.

**`Plot` (QCustomPlot), plot format 1.** A read returns it inline:
```json
{"plot": 1, "title": "Dose per movie",
 "x": {"label": "Movie", "scale": "linear", "type": "number", "min": null, "max": null},
 "y": {"label": "Dose (e/Å²)", "scale": "linear"}, "y2": null,
 "series": [{"name": "dose", "kind": "scatter", "x": [1, 2, 3], "y": [40.1, 39.8, 52.0],
             "err": null, "axis": "y", "colour": "accent", "marker": "circle"},
            {"name": "excluded", "kind": "scatter", "x": [3], "y": [52.0], "colour": "danger", "marker": "cross"}],
 "lines": [{"axis": "y", "value": 45.0, "label": "upper limit", "colour": "warn"}],
 "legend": true}
```
- **`kind`:** `line`, `scatter`, `bar` or `step`.
- **Axes:** `scale` is `linear` or `log`, and `type` is `number` or `date` (ISO strings, shown dd/MM/yyyy).
- **`err`:** symmetric error bars, or null.
- **`colour`:** a theme role (`accent`, `ok`, `warn`, `danger`, `muted`) or an index into the theme's chart palette (0–9). Where colours tell series apart, such as guida-MX's pipelines, the program gives each series a fixed palette index, so a pipeline keeps its colour on every chart. The theme decides the actual colours.
- **`lines`:** limit lines (CREMP's sigma-clip limits).
- **Size limit:** at most 20 000 points per series; the program decimates above that. Data are inline in the read's answer, within the 32 MiB read limit.
- **Interaction** is the renderer's: zoom, pan, value on hover, double-click to reset. Nothing in the format turns it off.

**`PieChart` (guida-MX's PieChartWidget, core's DrillDownPie):** `{"pie": 1, "slices": [{"label", "value", "colour"}]}`.

**`MarkedProgressBar` (CREMP):** props `{"value": 0.42, "marker": 0.15, "text": "movies 420/1000"}`. `value` and `marker` are fractions 0–1; the marker is a vertical line.

**`PdfView` (QPdfView):** props `{"file": {"root": "…", "path": "…"}}` or `{"job_file": {"project", "job", "path"}}`. The PDF is fetched through core from Nucleo's file routes.

### 4.8 The build check (`nucleo-uic --check`)

It fails the build on any of these:
- an interactive widget (a button, field, combo box, view, checkable group, or action) with no binding and no `local` or `unsupported`;
- a Qt default objectName on an interactive widget;
- a binding for an objectName the screen does not have;
- a `$` reference or `reads.` path to something not declared;
- an expression that does not parse;
- a quick request not in the registration's `quick_requests`, or a task not in its `tasks_dir`. An instrument's commands are checked against the program's `commands.json`, the list its agent publishes at `hello`.
- an item view bound to a read with `mode: client` that the program marks as possibly large.

Warnings, which do not stop the build: absolute geometry, `<connections>`, and a promoted class with no component declared.

## 5. Serving (Nucleo)

### 5.1 Apps on the server (CrystalEye, guida-MX, CREMP)

- **Registration.** A new optional key, `"screens_dir": "/opt/nucleo-apps/<app>/<version>/share/<app>/screens"`. It is root-owned like `tasks_dir`. Nucleo loads and checks the files at start and on reload; a bad file is refused with a warning in the log. Because the screens belong to the registered program version, the page always matches the quick requests it calls.
- **Routes:**
  - `GET /apps/{app}/screens` → `{"format": 1, "program": {"name", "version"}, "screens": [{"screen", "title", "top", "hash"}]}`.
  - `GET /apps/{app}/screens/{screen}` → `{"description": …, "bindings": …, "hash": "<sha256 of both>"}`. It has `ETag: "<hash>"`; `If-None-Match` gives `304`.
  - `GET /apps/{app}/screens/{screen}/icons/{file}`.
- **Who.** The same rule as any `GET` under the app: a MUNGE user with access to the app, or a service client whose entry names the app. MFF's backend reaches them with its token and `X-Nucleo-On-Behalf-Of` (mff-core §1).

### 5.2 Instruments (TemControl, Scouteum)

- The program runs on its Windows PC, so its screens travel with its agent. At `hello` the agent sends the hash of its screen bundle. Nucleo asks for the bundle only when it does not have that hash: `POST /instruments/{name}/agent/screens`, the files as JSON, signed like every agent request, at most 4 MiB in batches.
- Nucleo keeps the bundle per hash under `<storage>/.nucleo/instruments/<name>/screens/<hash>/`. The routes then serve the bundle of the agent that is **running now**:
  - `GET /instruments/{name}/screens`;
  - `GET /instruments/{name}/screens/{screen}` (with `ETag`).
- When the agent is offline, the last bundle is served with `"online": false`.
- `docs/instrument-agent.md` gets the new call when TemControl or Scouteum reaches this phase.

### 5.3 Reads, steps and events (mff-core §8, questions 2–4)

- **Reads** are quick requests, as now. To read several keys in one round trip, Nucleo adds a batch: `POST /apps/{app}/quick` with `{"requests": [{"id": "plates", "name": "plates.list", "args": {}}, …]}`.
  - Built in 0.21.0: Nucleo runs them side by side, each as any quick request (one tools process each), at most 20 per call. A single process for a whole batch (a `quick-batch` command) is not built. It will be considered if measured start-up times call for it.
  - The answer is `{"answers": {"plates": <answer or {"error"}>, …}}`. The usual limits apply to each: 30 s and 32 MiB.
  - Instruments: `GET /instruments/{name}/state` (the whole snapshot); the bindings pick paths in it.
- **Steps** need no new command route. A quick request, a job submit (`POST /apps/{app}/submit`) or an instrument command (`POST /instruments/{name}/commands`) answers the §4.4 object.
- **Events.**
  - **Apps:** Nucleo keeps a per-app event stream with the same shape as an instrument's: `GET /apps/{app}/events?after=<seq>&wait=<s>`, a long-poll that resumes from `seq`. Entries come from:
    - the `events` of every action's answer;
    - job changes in that app: `{"type": "job", "project", "job", "task", "state"}`, shown only to the job's user.
  - The stream is kept in memory, the last 10 000 entries per app. A Nucleo restart changes `epoch`, and pages then read again.
  - **Instruments:** the existing `GET /instruments/{name}/stream?after=&wait=` (replies, events, state, lease).
  - Core turns either into its one SSE connection per open screen. The resume token is `seq`, with `epoch` telling a reset.
  - Agreed with mff-core: one upstream long-poll per user and app, with that user's `X-Nucleo-On-Behalf-Of`, fanned out to that user's open screens only, never shared between users. On an `epoch` change core re-reads every read.
  - An app event names no user's data. A page that gets one re-reads through its own reads as its own user, so one user's event never shows another user's rows.

### 5.4 Images (mff-core §8, question 6)

- **App files:** `GET /apps/{app}/files/{root}/{path}` exists (file roots, read as the user). It gets `?max=256|512|1024|2048`, a JPEG preview as in the training store. Bindings name an image as `{"root": "wellimages", "path": "…"}`.
- **Training images:** `GET /training/images/{sha}?max=` exists.
- **Instrument live video:** §5.8. **Instrument live frames:** the frame API from the AI plan (`docs/ai-skills-images-video-plan.md`) is not built. It becomes `GET /instruments/{name}/frames/latest?max=` and `/frames/{id}`, when TemControl or Scouteum reaches this phase. A polled latest frame at 2–10 per second is the plan, as in mff-core §7.

### 5.8 Live video (the user's answer to question 6, 03/12/2026)

The goal is an experience as close as possible to sitting at the instrument PC: a real video stream. When the network cannot carry it, the viewer has a control for resolution and frame rate, going down step by step to polled frames. The path is instrument PC → Nucleo → core's backend → browser. Nucleo is a relay: it never decodes or re-encodes video.

**Codec and container.**
- H.264, constrained baseline (no B-frames), encoded on the instrument PC.
- One keyframe every second, so a new viewer starts within about a second.
- Fragmented MP4: an init segment, then fragments of about 100 ms. Browsers play this natively through Media Source Extensions (MSE), with no plug-in.
- Encoder: FFmpeg's `h264_mf` (Windows' own Media Foundation encoder, using the GPU where there is one), linked into `nucleo-agent`, LGPL.
- `libx264` is not used (GPL).

**Renditions and the control.**
- The program's instrument registration lists its renditions for each stream. For TemControl's camera, for example: `[{"id": "full", "size": [808, 608], "fps": 25}, {"id": "full10", "size": [808, 608], "fps": 10}, {"id": "half", "size": [404, 304], "fps": 10}]`, then `frames`, a polled JPEG at 1–2 per second.
- The viewer's control (resolution and rate) picks one of these.
- Nucleo tells the agent which renditions are watched now, in its poll answer. The agent encodes **only those, at most two at once**, and stops when nobody watches.
  - A viewer who asks for a third rendition gets the nearest one being sent.
  - No transcoding is done on the server.
- `frames` come from the agent's frame upload (`/frames/latest`, §5.4), not from the video.
- **Automatic fallback.** The renderer starts at the top rendition and goes one step down when the stream stalls: its buffer runs dry twice within 10 s. It steps up again after 30 s without a stall. A choice made by the viewer stops the automatic steps until they pick "Auto" again.

**Transport.** One WebSocket per hop, carrying binary fMP4 fragments plus small JSON control messages: stream start, rendition change, end.
1. **Instrument PC → Nucleo.** The agent opens an outbound WebSocket, `GET /instruments/{name}/agent/video?stream=camera&rendition=full` with upgrade, signed like every agent request (HMAC key, §6 of `instruments.md`). No port is opened on the PC.
   - Qt HTTP Server 6.11 has the upgrade (`QHttpServerWebSocketUpgradeResponse`), and `Qt6WebSockets` is in the Qt install. Both were checked as present on 03/12/2026; neither has been used yet.
2. **Nucleo → core's backend.** `GET /instruments/{name}/video/{stream}?rendition=full` with upgrade. It carries MFF's token, `X-Nucleo-On-Behalf-Of` and `X-Nucleo-Screen` (§5.7).
   - Nucleo keeps the init segment and the fragments since the last keyframe, so a new viewer starts at once.
   - Each viewer has its own send queue. A viewer that falls more than 2 s behind is dropped to the next keyframe, never slowing the others or the agent.
3. **Core's backend → browser.** Core's own WebSocket on MFF's origin, behind its session and its page check. The browser plays the stream through MSE in a `VideoView` component, a core built-in.
   - One upstream per user, stream and rendition, as for events (§5.3).

**Latency and bandwidth.** These are targets, to be measured in the first tests, not measured yet.
- **Latency:** at most 500 ms from the camera to the screen on the facility network. The budget:
  - encode 50–100 ms;
  - each hop under 20 ms;
  - one 100 ms fragment held at the relay;
  - the browser's buffer kept at 100–200 ms. The renderer seeks to the live edge when it falls behind.
- **Bandwidth, as encoder settings:**
  - 808×608 at 25/s: about 2 Mbit/s per viewer;
  - 808×608 at 10/s: about 1 Mbit/s;
  - 404×304 at 10/s: about 0.3 Mbit/s;
  - polled frames: about 50–100 KiB each.
- The PC uploads only what is watched, at most two renditions, whatever the number of viewers. Nucleo and core fan out on nusbf.

**Who may watch.**
- Watching needs the program's page in MFF's Access page (§5.7) and a screen whose bindings show the stream: `{"custom": "VideoView", "props": {"stream": "camera"}}`, the allow-list of §5.6.
- Watching needs no lease. Controls still do (§6).
- The local Qt window can watch through Nucleo too, as a MUNGE controller.
- At the TemControl phase, MFF reaches `/instruments` with its token (§6).

**Recording in the run.**
- **Always.** The instrument's run session log (`instruments.md` §5.1, §7.1) gets one entry per stream start and stop, rendition change, and viewer joining or leaving. Each entry gives the user, the rendition, the bytes sent and the frames dropped. These are also stream entries of type `video`, so the three records hold who watched what, when.
- **The video itself.** It is kept only when the run asks: the program or the operator sets `record` for the session, and a binding can offer a Record button. Nucleo then appends the top rendition's fragments to `<storage>/.nucleo/instruments/<name>/sessions/<session>/video/<stream>-<ddMMyyyy-HHmmss>.mp4`, a playable file. At 2 Mbit/s that is about 0.9 GB per hour. How long such files are kept is not decided.
- **Frames for AI training** stay as they are: episodes upload frames to the training store (`training-store.md` §3.4), separately from the video.

**Core's side (agreed with mff-core, 03/12/2026).**
- **The socket.** It is a new route in core's existing upgrade handler (login, module gate and page check first): `/api/screens/:module/:app/video/:stream?rendition=…`. It opens one upstream WebSocket to Nucleo per user, stream and rendition, and drops it when the last browser socket for it closes, on logout, or when page access is lost.
- **What core keeps.** Core keeps and decodes no video. Fragments pass through unchanged; JSON control messages go both ways.
- **What the browser plays.** The MSE codec string is `avc1.42C0xx`. A browser that cannot play it falls back to frames and says so.
- **Deployment.** This needs the `ws` package in core's backend: `npm ci` and a restart when it ships. The Apache proxy already carries WebSocket upgrades on `/api`.
- **Viewers in the run log.** Nucleo records viewers from its own upstream connections, one per user, stream and rendition. Core does not forward joins and leaves.

**Phase.** This is built with TemControl or Scouteum (§12, phase 4), after mff-core's spike and CrystalEye. CrystalEye, guida-MX and CREMP show stored pictures only.

### 5.5 Program version (mff-core §8, question 7)

- **Apps:** every description carries `program.version` from the registration Nucleo runs, and `GET /apps/{app}` gives the same. A new registration means a new hash, and the page is fetched again.
- **Instruments:** `GET /instruments/{name}` already gives `agent.version`. The bundle served is the running agent's.
- **Range:** the formats Nucleo serves are given in `GET /health` as `"screens": {"formats": [1, 1]}`.

### 5.6 What MFF may call: the served bindings are the allow-list (§13, question 3)

If the user approves, a program's screens replace hand-kept lists of quick requests, tasks and commands. Both sides check:
- **Core (agreed with mff-core):**
  - The module's manifest lists only screens: `nucleoScreens: [{app, screens}]`.
  - Core's backend fetches and caches the bindings itself, with its token, never from the browser.
  - The browser may ask only for a read or step that appears in the bindings of a listed screen: the same request name, and argument keys matching that step in the binding.
  - It also passes the module access gate and the user check.
  - A name in no served binding is refused, even if Nucleo would accept it.
- **Nucleo:** the client entry names screens instead of request lists, for example `"screens": {"crystaleye": ["main", "setup"]}`. Nucleo then accepts from that client only the quick requests, tasks and commands named in the bindings of those screens of the program version it runs, still only for the users in `users`.

So a binding cannot be used to reach something its program's screens do not offer. The argument check is stricter than today's lists.

### 5.7 Who uses the pages: MFF decides, Nucleo checks the account (§13, question 4)

The user's decision of 03/12/2026: nobody gets the generated pages by default. The user decides who uses each program's page, in MFF's Access page. Nucleo keeps no list of MFF users for screens.

**Core (agreed with mff-core, 03/12/2026):**
- Each program declares one `page_key` in its module manifest's `pages`.
- Before every screen request, including reading the description, core checks `canAccessPage(user, module, pageKey)`.
  - The page is not `openByDefault`, so nobody has it until an admin grants it on the Access page, by user, group or role.
  - MFF's developer and administrator roles always pass core's checks; Nucleo's group check still applies to them.
- Core refuses the user unless their MFF account is active and can sign in.
- Core then sends `X-Nucleo-On-Behalf-Of: <that user>` (the MFF user name is the Unix account name, the user's decision of 30/11/2026).
- Core also sends `X-Nucleo-Screen: <app>/<screen>`, naming the screen the request comes from. That screen must be in the module manifest's `nucleoScreens`, and the request in its served bindings (§5.6).
- A user without page access never reaches Nucleo.

**Nucleo:**
- **Who MFF may act for.** The client entry names a Unix group instead of a list of users: `"screens": {"crystaleye": ["main", "setup"]}, "screen_users": {"group": "DomainUsers"}`. Nucleo accepts any on-behalf-of user who is a member of that group, the facility users' group, as it already checks for MUNGE users. It refuses system accounts and anyone outside the group.
- **What the request may be.** The request must be one the named screen's bindings offer (§5.6). Every job and quick request still runs as that Unix account, with its own file permissions, as now.
- **Admin.** A token is never an admin, as now, even acting for namlb.
- **What does not change.**
  - `users` in the client entry stays for the routes that are not screens: today's submit, quick and training uses.
  - `[table_target.*] users`, which jobs may write the facility tables, stays as it is.
  - Both are separate decisions from this one.
- **Logging.** Every screen request is logged with the client, the on-behalf-of user and the screen (`requests-<date>.jsonl`).

**What this means.** Nucleo trusts MFF's access decision for screens. Someone holding MFF's token could act for any facility user, within the actions the served screens offer. The token stays root-only on the server (`/etc/nucleo/mff.token`, 0600) and in core's backend configuration. A narrower alternative, signing every request per user, was considered. It is not proposed: MFF's backend would hold the signing key anyway.

## 6. Lease (instrument programs)

The lease exists already (`docs/instruments.md` §4.1, since 28/11/2026):
- the routes `GET/POST /instruments/{name}/lease`, `…/lease/renew` and `…/lease/release`, by holder (`on_behalf_of`) since 0.22.0;
- a `ttl_s` of 30–3600 s, the registration's `lease_ttl_s` (120 s) by default;
- the local operator first: while they hold control, leases are revoked and refused with `409 local_control`;
- every change is a `lease` entry in the stream.

So the renderer's `lease` key is `GET …/lease` plus the stream entries. `lease.mine` means the remote lease's holder is this user.
- A widget that sends a control command is disabled unless `lease.mine`. When the local operator has control, the strip says so and offers nothing.
- **Holder.** Today the holder is the MUNGE user plus `on_behalf_of`. Core's backend is one Unix user acting for many MFF users, so `on_behalf_of` is the MFF user, as the cryoEM design already assumes.
- **Renewal (agreed with mff-core):** core's backend renews while that user's screen is open and visible, using a heartbeat from the browser. It releases the lease on close, on logout, or after two missed heartbeats.
- **Open point:** instruments accept MUNGE controllers only. Core's backend would call them with MUNGE as its own Unix account, and that account must be in each instrument's `controllers`. The alternative is Nucleo accepting MFF's service token on `/instruments` for the instruments named in its client entry. Nucleo and mff-core both recommend the token, which is one way of reaching Nucleo for everything, with core sending only the commands its module's manifest lists. It is built at the TemControl phase.

## 7. Display and closeness

This is mff-core §3–§4, which Nucleo agrees with:
- **Viewer and Focus:** every generated tab is `viewer: true, focus: true`, full height and no padding, like Moorhen. The screen fills the module area.
- **Layout:** the Qt layout, resized to the browser area the way the Qt window resizes. Controls use MFF's compact density, not Qt's pixel sizes. Below the window's minimum size the page scrolls; it is not squashed. There is no separate phone layout.
- **Splitters** are draggable, starting from the `.ui`'s sizes.
- **Main window chrome:** the menu bar and tool bar share one strip; the status bar is a thin strip.
- **Dialogs** are modal inside the tab. A QMessageBox is core's confirm dialog. A file dialog is the server-folder picker.
- **Styling:** MFF's CSS only (the user's rule, 03/12/2026). No Qt styling is ported. Colours that carry a meaning come from the bindings' `role`.

## 8. Answers to mff-core's §8

1. **Screens:** §5.1 and §5.2. ETag is the hash; `format`, `program.version` and `hash` are in every answer.
2. **State reads:** quick requests, with a new batch call for several keys in one round trip (§5.3). Instruments read `GET …/state`.
3. **Commands:** no new route. A quick request, a job submit or an instrument command, all answering `{ok, errors, message, result, events}` (§4.4).
4. **Events:** a long-poll with `seq` as the resume token: per app (new, §5.3) and per instrument (exists). Core makes its SSE from them. Without events, the binding's `poll_s` applies.
5. **Lease:** it exists (§6). Renewal is core's job while the tab is open; the expiry is `ttl_s`; loss comes as a stream `lease` entry with `state: revoked|expired|released`.
6. **Images:** `?max=` on app file routes (new), training images (exist), and live frames (later, §5.4).
7. **Program version:** §5.5.
8. **Classes:** §3.4, completed in §10 from the inventories.

**Key names.** Nucleo takes mff-core's shapes with these renames, for one style in all of Nucleo's JSON: `rowSpan`/`colSpan` → `row_span`/`col_span`, `onClick` → `on.clicked`, `needsLease` → `needs_lease`, `bind` → `var`, `state` (the binding's reads) → `reads`. The renderer's `lease.*` and `state.*` (an instrument's snapshot) keep their names.

## 9. Tests

- **Converter golden files.** For each program's screens, `.ui` → JSON is checked into Nucleo's tests as fixtures: copies sent by the sessions, since Nucleo may not read their repositories. A test `.ui` covers every class in §3.4.
- **Expressions.** One case file shared by `nucleo-uic` and core's renderer (§4.3).
- **Build check.** Unbound widgets, bad references and unknown classes, each refused with its message.
- **Serving.** Routes, ETag and 304, access, a bad bundle refused, and an instrument bundle by hash (with the simulated TemControl).
- **CrystalEye's main window, Qt against MFF** (mff-core §10). Geometry by objectName, not pixels, because the theme differs:
  - **Qt side:** the real window offscreen at 1366×768 with fixture data. For every named widget it dumps class, text and `geometry()` relative to the window, and grabs a PNG. crystaleye adds the switch for this to its window, e.g. `--dump-geometry FILE`.
  - **MFF side:** headless Chrome at the same size, against a fake Nucleo with the same fixtures. Each element carries `data-object-name`, and `getBoundingClientRect()` is dumped.
  - **Pass:** the same objectNames and labels, the same order along each row and column, and each box within 12% of the window size. Anything outside is listed.
  - **For the user:** the two PNGs side by side with the boxes drawn, on every run.

## 10. Inventories (to be filled from the sessions' answers)

Sources: `crystaleye-ui-inventory.md`, `cremp-ui-inventory.md` and `guida-mx-ui-inventory.md` in the shared notes (03/12/2026).

| Program | `.ui` files | Layouts | Custom widgets | Built in C++ (not in `.ui`) |
|---|---|---|---|---|
| CrystalEye | 12: main window (menu Tools: Refresh F5, Setup…; status bar), the non-modal Setup window (a tab widget with Plate links and Scoring), and 10 views nested by promotion | vbox 26, hbox 14, form 2; no grid; no stylesheets | ImageView ×3, PlateMapWidget; 10 nested views (includes) | 0–9 score buttons, well-order buttons, model check boxes, "Drop N" buttons (→ `repeat` with templates in the `.ui`); keyboard 0–9, Esc (→ `key`); table models (→ `columns`); browsing logic in `Session` (§4.5) |
| guida-MX | 4: main window (no layout, absolute geometry, 1900×1000) and 3 dialogs | vbox 5, hbox 5; main window and CCP4 Cloud dialog absolute | QPdfView | results table's 38 columns; Live Graphs tab (QGridLayout, 2 pie charts, 3 QCustomPlot); session picker dialog; ligand 2D popup |
| CREMP | 18: main window, 9 dialogs, job card, expanded job, palette, detail, 4 results widgets | vbox 49, hbox 20, form 18; no grid | QCustomPlot, QPdfView, MarkedProgressBar | job cards in a flow layout; job parameter form (C++, from the window's own copies of the task files); results widgets; preference table rows with per-row buttons |
| TemControl | no live session | | | |
| Scouteum | no live session | | | |

What the two inventories show for the design:
- **CREMP:** regular layouts, no menus, no grids. Its 91 stylesheets are dropped; the job-state colours become `role` expressions. Its job page is repeated cards (`repeat`) and task-JSON forms (`task_form`). Its button rules by job state become `visible` expressions on `$job.state`.
- **guida-MX:** layout-free forms (scaled, §3.1). It has a secret in a `.ui` (`private`), and a results table whose columns are code (`columns` in the binding). Its plots are code (`Plot`).

**Widgets built in C++.** A part of a window that is built in C++ rather than in `.ui` cannot be converted. The design's answer is that each program moves such parts into `.ui` files: a dynamic part becomes a `.ui` template plus a binding whose `items` repeat it. Otherwise the part is drawn as a custom widget. Which parts this concerns comes from §10.

## 11. Versions

- **Format.** Description and bindings carry `format` (an integer). Additions are optional keys within a format; a breaking change is a new format.
  - Nucleo serves only the formats it knows (`/health`).
  - Core draws `formats.min..max` and shows a notice outside that range (mff-core §9).
- **Converter.** The converter's version is written in each description. A program rebuilt with a newer converter in the same format needs no change elsewhere.
- **Three versions** take part: the program, Nucleo and core. A screen comes from the running program; Nucleo checks its format; core draws it or shows the notice with the three versions.

## 12. Phases (after the user's approval)

1. **Nucleo (done in 0.21.0):**
   - `nucleo-uic` (converter and check) and `nucleo_add_screens`;
   - `screens_dir` and the screen routes;
   - the batch quick call;
   - the per-app event stream;
   - `?max=` on file routes;
   - `ScreenAnswer`;
   - the client's screen rules (§5.6, §5.7);
   - the MFF roles (`api.md` §1.2).

   **mff-core:** its spike, then its routes and `ScreenHost`.
   **Renderer status (mff-core, core 0.1.286, 04/12/2026; reported by mff-core, not checked here).** Drawn: the rest of §4, including `tooltip` and `${…}` in `shows`; an ISO date with no `format` is shown day month year. **Not drawn yet** (keys ignored, cells read-only):
   - binding keys `context`, `task_form`, `page`, `none`, `multi`, `sort_var`, `filter`, `tree`, `var_key`, `default_item`, `colour`, `colour_swatch`, `image` on a label or button, `mode: server`, `needs_lease`, column `editor`, `edit_var`; `format: html` is shown as plain text;
   - steps `toggle`, `submit`, `command`, and client actions `download`, `pickServerFolder`, `play`, `stop`;
   - the `program` path root;
   Done in core 0.1.287 (48a5817): `$item` for table and list rows, and a custom widget's data as `$event` (ImageView `clicked`: `$event.x`, `$event.y`).
   `coreApi.screens.registerAction` (module client actions, against §4.2) was removed in core 0.1.288 (master's decision). master has ordered the missing parts in crystaleye's order (main window first, then Setup).
2. **CrystalEye:** crystaleye moves C++-built parts into `.ui` where needed, writes `main.bind.json`, and gives its quick requests the §4.4 answer. Then comes the Qt-against-MFF comparison.
3. **guida-MX, CREMP:** new classes and custom widgets only, plus job action steps (cancel, hold, rerun, delete, copy) for CREMP's job cards: not in format 1 yet. CREMP's job forms are drawn by the renderer from Nucleo's task JSON (`task_form`). Whether CREMP's window also moves from its own copies of the task files to Nucleo's task JSON is cremp's decision; nucleo-gui's `ParameterForm` does this.
4. **TemControl, Scouteum:** the agent's screen bundle (§5.2), the lease strip, live frames, and the instrument access decision (§6).

## 13. Questions for the user

1. **Closeness: ANSWERED 03/12/2026.** The layout is adapted to the browser width, not exact pixels. The pages follow the MFF app's CSS. What must be ported faithfully is the organisation of each window, where every button sits, and what it does. Qt styling is not ported.
2. **Parts built in C++: ANSWERED 03/12/2026.** The Qt programs move everything possible into their `.ui` files. What cannot move (plots, PDF views, image views) stays a custom widget.
3. **Rights: DECIDED 03/12/2026 (by master).** The served bindings are the only allow-list, checked by both core and Nucleo (§5.6). This replaces the hand lists in Nucleo's `clients.json` and core's manifests.
   - Both core and Nucleo check it, core also checking each request's argument names.
   - Users without access to the module are still refused.
4. **Who may use the generated pages: ANSWERED 03/12/2026.** Nobody gets them by default. The user grants each program's page in MFF's Access page. Nucleo keeps no list of MFF users for screens: it accepts the on-behalf-of user MFF passes, who must be in the facility users' group, for the actions of the named screen (§5.7).
5. **Absolute layouts (guida-MX): ANSWERED 03/12/2026**, following from question 2. guida-MX converts its main window and CCP4 Cloud dialog to layouts in Qt Creator. guida-mx is told once the design is approved, not before. Core still draws an absolute layout as a fallback, with a build warning.
6. **Live images: ANSWERED 03/12/2026.** A real video stream, as close as possible to the local machine, with a resolution and rate control down to polled frames (§5.8). mff-core's other questions, 2–5 and 7, (§12 of its note): secondary windows as sub-tabs, file dialogs as the server-folder picker, one menu and tool bar strip, polled live frames at 2–10 per second, and the local operator always first.
