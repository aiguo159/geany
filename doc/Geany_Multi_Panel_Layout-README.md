# Geany Multi-Panel Layout

This document describes the multi-panel layout system added to Geany.
The feature lets you rearrange the three standard areas (sidebar, editors,
message window) and split any of them into multiple independent panels.

---

## Table of Contents

1. [Concepts](#1-concepts)
2. [User Guide](#2-user-guide)
	- [Splitting panels](#21-splitting-panels)
	- [Moving widgets between panels](#22-moving-widgets-between-panels)
	- [Saving and switching layouts](#23-saving-and-switching-layouts)
	- [Defining layouts by spec](#24-defining-layouts-by-spec)
	- [Predefined layouts](#25-predefined-layouts)
3. [Developer Reference](#3-developer-reference)
	- [Design overview](#31-design-overview)
	- [Data structures](#32-data-structures)
	- [Panel lifecycle](#33-panel-lifecycle)
	- [Component lifecycle](#34-component-lifecycle)
	- [Layout spec format](#35-layout-spec-format)
	- [Save / restore pipeline](#36-save--restore-pipeline)
	- [Editor tabs in custom panels](#37-editor-tabs-in-custom-panels)
	- [Key files and symbols](#38-key-files-and-symbols)

---

## 1. Concepts

### Panel

A **Panel** is a `GtkNotebook` wrapper.  Each panel holds one or more
*components* (widgets) as notebook tabs and can be placed anywhere in the
main window by a split operation.

Three panels exist from the moment Geany starts and cannot be closed:

| `panel->name` (internal) | Spec / user-facing alias | Default content                      |
|--------------------------|--------------------------|--------------------------------------|
| `SideBar`                | `SideBar`                | Symbols, Documents                   |
| `EditorPanel`            | `Editors`                | All open editor tabs                 |
| `MessageWindow`          | `MessageWindow`          | Status, Compiler, Messages, Scribble |

> **Note on "EditorPanel" vs "Editors":** The C struct field `panel_editors->name`
> is `"EditorPanel"`.  The user-facing layout spec and the Preferences → Layout UI
> use the shorter alias `"Editors"` (returned by the internal helper
> `panel_spec_name()`).  The serialised config tree (`ui_layout_tree`) uses the
> real `panel->name`, so it stores `P:EditorPanel`.

Additional panels created by the user are called **user panels**.  Their
names are derived from the panel they were split from:
`MessageWindow-1`, `MessageWindow-2`, …; e.g., when you split `MessageWindow-1`,
the next panel will be `MessageWindow-2`.

### Component (widget)

A **Component** is a widget that lives inside a panel's notebook as a tab.
The six built-in components are:

| ID           | Display name | Default panel   |
|--------------|--------------|-----------------|
| `symbols`    | Symbols      | SideBar         |
| `documents`  | Documents    | SideBar         |
| `status`     | Status       | MessageWindow   |
| `compiler`   | Compiler     | MessageWindow   |
| `messages`   | Messages     | MessageWindow   |
| `scribble`   | Scribble     | MessageWindow   |

Dynamically created widgets (VTE terminals, plugin-contributed tabs) are
automatically wrapped as components the first time they appear in a panel.

### Layout

A **Layout** is a named description of how the three mandatory panels
(plus any extra panels) are arranged spatially.  It is expressed as a
compact text string called a *layout spec* (see §2.4).

---

## 2. User Guide

### 2.1 Splitting panels {#21-splitting-panels}

Right-click on any notebook tab in any panel.  The context menu contains
four split items at the bottom:

| Item          | Effect                                                |
|---------------|-------------------------------------------------------|
| Split Up      | Creates a new panel above the current one             |
| Split Down    | Creates a new panel below the current one             |
| Split Left    | Creates a new panel to the left of the current one    |
| Split Right   | Creates a new panel to the right of the current one   |

The two panels share the available space 50 / 50 at creation time.
You can drag the divider handle between them to resize.

To **close** a user panel: right-click any tab in that panel →
**Panel ▶ Close**.  A dialog asks which panel should receive the
components currently in the closing panel.

### 2.2 Moving widgets between panels

**Components** (sidebar tabs, message-window tabs, VTE terminals):

Right-click the component's notebook tab → **Move To ▶** and select
the destination panel.  The component moves immediately.

**Editor tabs**:

Right-click the editor's notebook tab → **Move To ▶** and select the
destination panel.  The editor tab moves to that panel's notebook.

To open a *second view* of the same file in another panel without
removing it from the current one, use **Open in Panel ▶** in the same
right-click menu.  Both views share the same Scintilla document buffer.

### 2.3 Saving and switching layouts

The current panel arrangement can be named and saved via
**View ▶ Layout ▶ Save Current Layout…**  (this item appears only when
the layout has been modified since the last save).

To switch to a different layout use **View ▶ Layout ▶ Switch To ▶** and
choose any predefined or user-created layout.

The active layout (including user panels and divider positions) is
persisted automatically in `geany.conf` when Geany exits, and restored
at startup.

<a id="24-defining-layouts-by-spec"></a>

### 2.4 Defining layouts by spec

Open **Edit ▶ Preferences ▶ Interface ▶ Layouts**.

The layout list shows all available layouts.  The currently active one
is displayed in bold; predefined layouts are prefixed with `(*)`.

To **add** a new layout click **Add**, enter a name and a *layout spec*,
then click **OK**.  Click **Help** in that dialog for a quick reference.

To **delete** a user layout select it and click **Delete**
(predefined layouts and the currently active layout cannot be deleted).

To **apply** a layout select it and click **Apply**, or double-click it.

#### Layout spec syntax

```
spec   := panel_name
        | 'h' '(' spec (',' spec)+ ')'
        | 'v' '(' spec (',' spec)+ ')'
```

`h(…)` means **horizontal** split — children sit side by side.
`v(…)` means **vertical** split — children sit one above the other.

Panel names are case-sensitive.  The three mandatory panels must appear
exactly once each: `SideBar`, `EditorPanel`, `MessageWindow`.
Additional panels (`SideBar-2`, `MessageWindow-2`, etc.) may appear as
needed by the spec; they are created automatically when the spec is applied.

Implementation: N-ary splits are folded right-associatively into binary `GtkPaned`
widgets:

```
h(A, B, C, D)  →  HPaned(A, HPaned(B, HPaned(C, D)))
```

**Examples**

```
# Original 3-column Geany layout
h(SideBar, Editors, MessageWindow)

# Original 2-column with stacked editors/message-window Geany layout:
# Sidebar on the left; on the right editors on top of message window
h(SideBar, v(Editors, MessageWindow))

# Four columns
h(SideBar, SideBar-2, Editors, MessageWindow)

# Five columns
h(SideBar, SideBar-2, Editors, MessageWindow, MessageWindow-2)

# Two sidebars + editors + two message windows (vertically stacked)
h(SideBar, SideBar-2, Editors, v(MessageWindow, MessageWindow-2))

# Deeply nested example
h(v(h(SideBar, SideBar-2), SideBar-3), Editors, v(MessageWindow, MessageWindow-2))
```

<a id="25-predefined-layouts"></a>

### 2.5 Predefined layouts

| Name        | Spec                                                                   |
|-------------|------------------------------------------------------------------------|
| `3-column`  | `h(SideBar, Editors, MessageWindow)`                                   |
| `1-2`       | `h(SideBar, v(Editors, MessageWindow))`                                |
| `4-column`  | `h(SideBar, SideBar-2, Editors, MessageWindow)`                        |
| `5-column`  | `h(SideBar, SideBar-2, Editors, MessageWindow, MessageWindow-2)`       |
| `3-2`       | `h(SideBar, SideBar-2, Editors, v(MessageWindow, MessageWindow-2))`    |

Predefined layouts cannot be deleted or renamed.

---

<a id="3-developer-reference"></a>

## 3. Developer Reference

<a id="31-design-overview"></a>

### 3.1 Design overview

The layout subsystem is implemented almost entirely in `src/ui_utils.c`
(with declarations in `src/ui_utils.h`).  The rest of Geany treats it
as a black box accessed through the public API listed in §3.8.

Key design decisions:

* **Panel = GtkNotebook wrapper.**  Every visible area is a
  `GtkNotebook`.  The `GeanyPanel` struct adds a name, a component list,
  and two flags on top of it.  The three mandatory panels reuse the
  `GtkNotebook` widgets that Geany's Glade UI already creates, so all
  existing code that writes to `main_widgets.notebook`,
  `main_widgets.sidebar_notebook`, or
  `main_widgets.message_window_notebook` continues to work unchanged.

* **Binary paned tree.**  The spatial layout is a tree of
  `GtkHPaned` / `GtkVPaned` nodes with `GtkNotebook` leaves.  Splits
  add a paned node and closing a panel removes one, always keeping the
  tree balanced.

* **Spec string as source of truth.**  A compact text notation
  (`h(A, v(B, C))`) is used to describe the tree.  It is validated,
  parsed, serialised, and stored in `geany.conf`.  This makes it easy to
  type layouts by hand in Preferences.

* **Components are first-class.**  Widgets living inside the
  `GtkNotebook`s are wrapped in `GeanyComponent` structs with a stable
  `id`, a display `name`, and a back-pointer to their current panel.
  Moving a component is a single call to `ui_component_move_to_panel`.

* **Late-arriving components (VTE, plugins)** are handled via a
  `pending_comp_placements` hash table.  The layout is restored at
  startup before VTE initialises; when VTE adds its widget to the
  message-window notebook the `page-added` signal fires, the
  auto-wrapper (`on_panel_page_added`) creates a `GeanyComponent`, and
  immediately moves it to whatever panel was saved.

<a id="32-data-structures"></a>

### 3.2 Data structures

```c
/* ui_utils.h */

typedef struct _GeanyComponent {
    gchar      *id;         /* stable key, e.g. "symbols", "auto_Terminal_0" */
    gchar      *name;       /* display name shown in tab, e.g. "Symbols"      */
    GtkWidget  *widget;     /* the actual content widget                       */
    GtkWidget  *tab_label;  /* event-box wrapping the tab label                */
    GeanyPanel *parent;     /* panel currently hosting this component          */
} GeanyComponent;

struct _GeanyPanel {
    gchar     *name;           /* e.g. "SideBar", "MessageWindow-2"    */
    GtkWidget *notebook;       /* the underlying GtkNotebook           */
    GList     *components;     /* GeanyComponent* list                 */
    gboolean   is_editor_panel;/* TRUE → notebook tracked by notebook.c */
    gboolean   is_immutable;   /* TRUE → no rename/close in menus      */
};
```

Global singletons and lists:

```c
GeanyPanel *panel_sidebar;    /* immutable */
GeanyPanel *panel_editors;    /* immutable */
GeanyPanel *panel_msgwindow;  /* immutable */

GList      *all_panels;       /* every panel, immutable ones first */

GeanyComponent *comp_symbols, *comp_documents;          /* sidebar */
GeanyComponent *comp_status, *comp_compiler,
               *comp_messages, *comp_scribble;          /* msgwindow */
```

<a id="33-panel-lifecycle"></a>

### 3.3 Panel lifecycle

#### Creation (split)

`ui_panel_split(panel, horizontal, insert_after)`:

1. Records `panel->notebook`'s current allocated size (`GtkAllocation`).
2. Creates a new `GtkHPaned` or `GtkVPaned`.
3. Removes `panel->notebook` from its parent; inserts the new paned in
   its place (handles both `GtkPaned` and `GtkBox` parents).
4. Sets `gtk_widget_set_size_request(panel->notebook, 80, 80)` so the
   existing panel has a minimum size too.
5. Creates a new `GtkNotebook` with `size_request(80, 80)`.
6. Names the new panel: strips any trailing `-N` suffix from the source
   panel name to get a *base* name, scans `all_panels` for existing
   `{base}-N` names, and uses the next integer — guaranteeing flat
   sequential names (`MessageWindow-1`, `MessageWindow-2`, …).
7. Packs both notebooks into the paned; sets `gtk_paned_set_position`
   to half the recorded size so the initial split is 50/50.

#### Destruction (close)

`ui_panel_close_and_destroy(panel)` (static):

1. Closes any secondary editor views hosted in the panel.
2. Rescues any remaining editor primary tabs by moving them to
   `panel_editors`.
3. Unregisters the notebook from `notebook.c` if it was an editor
   notebook.
4. Removes the panel from `all_panels`.
5. Collapses the paned: holds `g_object_ref` on the sibling and on the
   paned itself, removes both children, splices the sibling back into
   the grandparent (handles `GtkPaned`, `GtkBox`, or generic container
   grandparents), then `gtk_widget_destroy` + `g_object_unref` both.
6. Frees the `GeanyPanel` struct.

The `g_object_ref` before `gtk_container_remove` is important: removing
a widget from its container drops the container's reference; without the
extra ref the widget would be finalised before `gtk_widget_destroy` is
called, causing a use-after-free.

<a id="34-component-lifecycle"></a>

### 3.4 Component lifecycle

#### Auto-wrapping (on_panel_page_added)

When a widget is added to a non-editor panel's `GtkNotebook` (via the
`page-added` signal), `on_panel_page_added` fires.  It skips pages that
already have `"geany_document"` GObject data (those are editor tabs
managed elsewhere) and pages already tracked by any component.  For new,
untracked pages it:

1. Creates a `GeanyComponent` with `id = "auto_{label}_{page_num}"` and
   `name` taken from the existing tab label text.
2. Replaces the raw `GtkLabel` tab label with an event-box wrapper so
   the component receives right-click events.
3. Appends the component to `panel->components`.
4. Checks `pending_comp_placements` (a `GHashTable` keyed by component
   name): if the component was saved in a different panel it is
   immediately moved there via `ui_component_move_to_panel`.

#### Moving

`ui_component_move_to_panel(comp, new_panel)`:

1. `ui_panel_remove_component(old_panel, comp)` — removes the page from
   the old notebook and drops it from `old_panel->components`.
2. `ui_panel_add_component(new_panel, comp)` — appends the page to the
   new notebook and updates `comp->parent`.
3. Calls `ui_panel_check_empty(old_panel)` — a no-op for now (panels
   persist when empty; user must close them explicitly).

<a id="35-layout-spec-format"></a>

### 3.5 Layout spec format

The **user-facing** spec uses lower-case `h(…)` / `v(…)` with
comma-separated children and is the format accepted in Preferences.

Internally, after calling `ui_layout_apply_spec`, the live paned tree is
serialised to a different format stored in `geany.conf`:

```
H(pos, child1, child2)    # GtkHPaned with divider at pos pixels
V(pos, child1, child2)    # GtkVPaned with divider at pos pixels
P:PanelName               # GtkNotebook leaf for the named panel
NULL                      # missing child (degenerate tree)
```

Example serialised tree:

```
H(420,P:SideBar,H(600,P:EditorPanel,P:MessageWindow))
```

The paned position values are written at save time and restored at load
time so divider positions are remembered across sessions.

Validation (`validate_layout_spec`) enforces:

* The spec is structurally sound (balanced parentheses, no empty groups).
* All three mandatory panels (`SideBar`, `Editors`, `MessageWindow`)
  appear exactly once.
* No panel name is duplicated.

> **Double-click to apply:** Double-clicking a layout row in Preferences → Layout
> applies that layout immediately (equivalent to the Apply button).

<a id="36-save--restore-pipeline"></a>

### 3.6 Save / restore pipeline

#### At exit (`configuration_save` → `keyfile.c`)

```
ui_layout_save(config)
    ├── serialise paned tree   → geany.conf [geany] ui_layout_tree
    ├── save 6 built-in comp positions → comp_symbols_panel, etc.
    └── save extra comp positions (VTE etc.) → [component_panels] group

ui_layout_save_user_layouts(config)
    ├── active_layout          → geany.conf [geany] active_layout
    ├── user layout names      → layout_names (semicolon-separated)
    ├── each user spec         → layout_spec_{name}
    └── paned positions/layout → layout_positions_{name}
```

#### At startup (`configuration_load` → `keyfile.c`)

```
ui_layout_restore(config)          ← called before VTE init
    ├── restore paned tree from ui_layout_tree
    ├── restore 6 built-in component positions (already-existing widgets)
    └── populate pending_comp_placements from [component_panels]
        (deferred: applied when each component widget first appears)

ui_layout_load_user_layouts(config)
    └── restore user layout list and active layout name

# … later in libmain.c …
vte_init()
    └── VTE widget added to msgwindow.notebook
        → on_panel_page_added fires
            → GeanyComponent created
            → pending_comp_placements checked
            → component moved to saved panel if needed
```

#### Switching layouts at runtime (`ui_layout_switch_to_named`)

1. Saves current paned positions for the old layout name.
2. Calls `ui_layout_apply_spec(new_spec)` which tears down all user
   panels, detaches the three mandatory notebooks, rebuilds the tree
   from the spec, and reattaches the notebooks.
3. Restores paned positions for the new layout name (if any were saved).
4. Restores component positions: the 6 built-ins go back to their
   default panels; custom panel placements are re-applied.

<a id="37-editor-tabs-in-custom-panels"></a>

### 3.7 Editor tabs in custom panels

Editor primary tabs are managed by `notebook.c`, not by the component
system.  Moving an editor tab uses `notebook_move_editor_tab`, which
calls `notebook_register_editor_notebook(dst)` on the destination so
that `document_get_current()` and the MRU list work correctly across all
panels.

Secondary views (same Scintilla buffer, different panel) are created by
`editor_open_secondary_view`.  They are stored as `GeanySecondaryView`
structs and use GObject data keys on the vbox page widget:

| Key                       | Value                                  |
|---------------------------|----------------------------------------|
| `"geany_document"`        | `GeanyDocument *` (on both views)      |
| `"geany_secondary_view"`  | `GeanySecondaryView *` (secondary only)|
| `"geany_view_num"`        | integer ≥ 2 used in menu labels        |
| `"geany_tab_label_widget"`| `GtkLabel *` for the tab title         |

The focused editor notebook (`focused_editor_nb` in `notebook.c`) is
updated on every `switch-page` and `set-focus-child` signal across all
registered editor notebooks.  `document_get_current()` queries it so
the symbol list, status bar, and window title always reflect the last
active editor regardless of which panel it lives in.

<a id="38-key-files-and-symbols"></a>

### 3.8 Key files and symbols

| File                   | Role                                              |
|------------------------|---------------------------------------------------|
| `src/ui_utils.h`       | Public API: structs, extern globals, declarations |
| `src/ui_utils.c`       | Full implementation                               |
| `src/notebook.c`       | Multi-notebook editor tracking, tab moves         |
| `src/notebook.h`       | `notebook_register_editor_notebook`, etc.         |
| `src/editor.c`         | Secondary view creation / destruction             |
| `src/editor.h`         | `editor_open_secondary_view`, etc.                |
| `src/prefs.c`          | Preferences dialog Layout tab                     |
| `src/keyfile.c`        | Config save / restore hooks                       |
| `src/vte.c`            | VTE terminal; uses `notebook_get_last_active_document` |

**Key public API summary**

```c
/* Panels */
GeanyPanel *ui_panel_new(GtkWidget *nb, gboolean is_editor, const gchar *name);
void        ui_panel_free(GeanyPanel *panel);
GeanyPanel *ui_panel_split(GeanyPanel *panel, gboolean horizontal, gboolean insert_after);
GeanyPanel *ui_panel_find_by_notebook(GtkNotebook *nb);

/* Components */
GeanyComponent *ui_component_new(const gchar *id, const gchar *name,
                                  GtkWidget *widget, GtkWidget *tab_label);
void            ui_component_free(GeanyComponent *comp);
void            ui_panel_add_component(GeanyPanel *panel, GeanyComponent *comp);
void            ui_panel_remove_component(GeanyPanel *panel, GeanyComponent *comp);
void            ui_component_move_to_panel(GeanyComponent *comp, GeanyPanel *new_panel);

/* Layouts */
gboolean    ui_layout_apply_spec(const gchar *spec);
void        ui_layout_save(GKeyFile *config);
void        ui_layout_restore(GKeyFile *config);
void        ui_layout_save_user_layouts(GKeyFile *config);
void        ui_layout_load_user_layouts(GKeyFile *config);
void        ui_layout_menu_init(void);
void        ui_layout_mark_unsaved(void);

const gchar *ui_layout_get_active_name(void);
GList       *ui_layout_get_all_names(void);         /* caller frees list */
gboolean     ui_layout_is_predefined(const gchar *name);
void         ui_layout_switch_to_named(const gchar *name);
gboolean     ui_layout_restore_positions(const gchar *name);
gboolean     ui_layout_add_user(const gchar *name, const gchar *spec, gchar **error_msg);
gboolean     ui_layout_delete_user(const gchar *name);

/* Helpers */
void    ui_panel_append_panel_submenu(GtkWidget *menu, GeanyPanel *panel);
gchar  *ui_tab_get_label_text(GtkNotebook *nb, GtkWidget *page); /* caller frees */
void    ui_layout_mark_unsaved(void);
```

**Configuration keys written to `geany.conf`**

| Group               | Key                         | Value                              |
|---------------------|-----------------------------|------------------------------------|
| `[geany]`           | `ui_layout_tree`            | Serialised paned tree              |
| `[geany]`           | `active_layout`             | Layout name or `"unsaved"`         |
| `[geany]`           | `comp_symbols_panel`        | Panel name                         |
| `[geany]`           | `comp_documents_panel`      | Panel name                         |
| `[geany]`           | `comp_status_panel`         | Panel name                         |
| `[geany]`           | `comp_compiler_panel`       | Panel name                         |
| `[geany]`           | `comp_messages_panel`       | Panel name                         |
| `[geany]`           | `comp_scribble_panel`       | Panel name                         |
| `[component_panels]`| `{component name}`          | Panel name (VTE, plugins, …)       |
| `[geany]`           | `layout_names`              | `;`-separated user layout names    |
| `[geany]`           | `layout_spec_{name}`        | Layout spec string                 |
| `[geany]`           | `layout_positions_{name}`   | `;`-separated paned positions      |
