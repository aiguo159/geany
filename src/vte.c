/*
 *      vte.c - this file is part of Geany, a fast and lightweight IDE
 *
 *      Copyright 2005 The Geany contributors
 *
 *      This program is free software; you can redistribute it and/or modify
 *      it under the terms of the GNU General Public License as published by
 *      the Free Software Foundation; either version 2 of the License, or
 *      (at your option) any later version.
 *
 *      This program is distributed in the hope that it will be useful,
 *      but WITHOUT ANY WARRANTY; without even the implied warranty of
 *      MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *      GNU General Public License for more details.
 *
 *      You should have received a copy of the GNU General Public License along
 *      with this program; if not, write to the Free Software Foundation, Inc.,
 *      51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

/*
 * Virtual Terminal Emulation setup and handling code, using the libvte plugin library.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#ifdef HAVE_VTE

#include "vte.h"

#include "callbacks.h"
#include "document.h"
#include "notebook.h"
#include "geanyobject.h"
#include "msgwindow.h"
#include "prefs.h"
#include "sciwrappers.h"
#include "support.h"
#include "ui_utils.h"
#include "utils.h"
#include "keybindings.h"

/* include stdlib.h AND unistd.h, because on GNU/Linux pid_t seems to be
 * in stdlib.h, on FreeBSD in unistd.h, sys/types.h is needed for C89 */
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <signal.h>
#include <string.h>
#include <errno.h>


VteInfo vte_info = { FALSE, FALSE, FALSE, NULL, NULL };
VteConfig vte_config;

static GModule *module = NULL;
static struct VteFunctions *vf;
static gchar *gtk_menu_key_accel = NULL;

/* Per-terminal instance state */
typedef struct
{
	GtkWidget *vte;
	GtkWidget *hbox;          /* container (vte + scrollbar) added to the notebook */
	GtkWidget *menu;          /* right-click popup menu */
	GtkWidget *label;         /* notebook tab label widget */
	GPid       pid;
	gboolean   clean;         /* no unread output / untouched prompt */
	guint      label_update_source;
} VteTerminalTab;

static GPtrArray *vte_terminals = NULL;   /* GPtrArray of VteTerminalTab* */
static guint vte_terminal_counter = 0;    /* monotonically increasing label counter */

/* use vte wordchars to select paths */
static const gchar VTE_WORDCHARS[] = "-A-Za-z0-9,./?%&#:_";
static const gchar VTE_ADDITIONAL_WORDCHARS[] = "-,./?%&#:_";


/* Incomplete VteTerminal struct from vte/vte.h. */
typedef struct _VteTerminal VteTerminal;
struct _VteTerminal
{
	GtkWidget widget;
	GtkAdjustment *adjustment;
};

#define VTE_TERMINAL(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), VTE_TYPE_TERMINAL, VteTerminal))
#define VTE_TYPE_TERMINAL (vf->vte_terminal_get_type())

typedef enum {
	VTE_CURSOR_BLINK_SYSTEM,
	VTE_CURSOR_BLINK_ON,
	VTE_CURSOR_BLINK_OFF
} VteTerminalCursorBlinkMode;

typedef enum {
	/* we don't care for the other possible values */
	VTE_PTY_DEFAULT = 0
} VtePtyFlags;


/* Holds function pointers we need to access the VTE API. */
struct VteFunctions
{
	guint (*vte_get_major_version) (void);
	guint (*vte_get_minor_version) (void);
	GtkWidget* (*vte_terminal_new) (void);
	pid_t (*vte_terminal_fork_command) (VteTerminal *terminal, const char *command, char **argv,
										char **envv, const char *directory, gboolean lastlog,
										gboolean utmp, gboolean wtmp);
	gboolean (*vte_terminal_spawn_sync) (VteTerminal *terminal, VtePtyFlags pty_flags,
										 const char *working_directory, char **argv, char **envv,
										 GSpawnFlags spawn_flags, GSpawnChildSetupFunc child_setup,
										 gpointer child_setup_data, GPid *child_pid,
										 GCancellable *cancellable, GError **error);
	void (*vte_terminal_set_size) (VteTerminal *terminal, glong columns, glong rows);
	void (*vte_terminal_set_word_chars) (VteTerminal *terminal, const char *spec);
	void (*vte_terminal_set_word_char_exceptions) (VteTerminal *terminal, const char *exceptions);
	void (*vte_terminal_set_mouse_autohide) (VteTerminal *terminal, gboolean setting);
	void (*vte_terminal_reset) (VteTerminal *terminal, gboolean full, gboolean clear_history);
	GType (*vte_terminal_get_type) (void);
	void (*vte_terminal_set_scroll_on_output) (VteTerminal *terminal, gboolean scroll);
	void (*vte_terminal_set_scroll_on_keystroke) (VteTerminal *terminal, gboolean scroll);
	void (*vte_terminal_set_font) (VteTerminal *terminal, const PangoFontDescription *font_desc);
	void (*vte_terminal_set_scrollback_lines) (VteTerminal *terminal, glong lines);
	gboolean (*vte_terminal_get_has_selection) (VteTerminal *terminal);
	void (*vte_terminal_copy_clipboard) (VteTerminal *terminal);
	void (*vte_terminal_paste_clipboard) (VteTerminal *terminal);
	void (*vte_terminal_paste_primary) (VteTerminal *terminal);
	void (*vte_terminal_set_color_foreground) (VteTerminal *terminal, const GdkColor *foreground);
	void (*vte_terminal_set_color_bold) (VteTerminal *terminal, const GdkColor *foreground);
	void (*vte_terminal_set_color_background) (VteTerminal *terminal, const GdkColor *background);
	void (*vte_terminal_feed_child) (VteTerminal *terminal, const char *data, glong length);
	void (*vte_terminal_set_cursor_blink_mode) (VteTerminal *terminal,
												VteTerminalCursorBlinkMode mode);
	void (*vte_terminal_set_cursor_blinks) (VteTerminal *terminal, gboolean blink);
	void (*vte_terminal_select_all) (VteTerminal *terminal);
	void (*vte_terminal_set_audible_bell) (VteTerminal *terminal, gboolean is_audible);
	GtkAdjustment* (*vte_terminal_get_adjustment) (VteTerminal *terminal);

	/* hack for the VTE 2.91 API using GdkRGBA: we wrap the API to keep using GdkColor on our side */
	void (*vte_terminal_set_color_foreground_rgba) (VteTerminal *terminal, const GdkRGBA *foreground);
	void (*vte_terminal_set_color_bold_rgba) (VteTerminal *terminal, const GdkRGBA *foreground);
	void (*vte_terminal_set_color_background_rgba) (VteTerminal *terminal, const GdkRGBA *background);
};


static VteTerminalTab *vte_create_terminal(void);
static VteTerminalTab *vte_tab_from_widget(GtkWidget *vte_widget);
static void vte_close_tab(VteTerminalTab *tab);
static void on_msgwin_switch_page_vte(GtkNotebook *notebook, GtkWidget *page,
									  guint page_num, gpointer user_data);
static void vte_start(GtkWidget *widget);
static void vte_restart(GtkWidget *widget);
static gboolean vte_button_pressed(GtkWidget *widget, GdkEventButton *event, gpointer user_data);
static gboolean vte_keyrelease_cb(GtkWidget *widget, GdkEventKey *event, gpointer data);
static gboolean vte_keypress_cb(GtkWidget *widget, GdkEventKey *event, gpointer data);
static gboolean vte_register_symbols(GModule *module);
static void vte_popup_menu_clicked(GtkMenuItem *menuitem, gpointer user_data);
static GtkWidget *vte_create_popup_menu(VteTerminalTab *tab);
static void vte_commit_cb(VteTerminal *vte, gchar *arg1, guint arg2, gpointer user_data);
static void vte_drag_data_received(GtkWidget *widget, GdkDragContext *drag_context,
								   gint x, gint y, GtkSelectionData *data, guint info, guint ltime);


enum
{
	POPUP_COPY,
	POPUP_PASTE,
	POPUP_SELECTALL,
	POPUP_CHANGEPATH,
	POPUP_RESTARTTERMINAL,
	POPUP_NEWTERMINAL,
	POPUP_PREFERENCES,
	TARGET_UTF8_STRING = 0,
	TARGET_TEXT,
	TARGET_COMPOUND_TEXT,
	TARGET_STRING,
	TARGET_TEXT_PLAIN
};

/* Set to TRUE by vte_close() so that vte_start / vte_start_idle become
 * no-ops during shutdown.  This prevents the recursive crash where VTE's
 * own dispose emits "child-exited", which calls vte_start, which spawns a
 * new shell, which immediately exits, which emits "child-exited" again… */
static gboolean vte_closing = FALSE;

static const GtkTargetEntry dnd_targets[] =
{
  { (gchar *) "UTF8_STRING", 0, TARGET_UTF8_STRING },
  { (gchar *) "TEXT", 0, TARGET_TEXT },
  { (gchar *) "COMPOUND_TEXT", 0, TARGET_COMPOUND_TEXT },
  { (gchar *) "STRING", 0, TARGET_STRING },
  { (gchar *) "text/plain", 0, TARGET_TEXT_PLAIN },
};


/* replacement for vte_terminal_get_adjustment() when it's not available */
static GtkAdjustment *default_vte_terminal_get_adjustment(VteTerminal *vte)
{
	if (GTK_IS_SCROLLABLE(vte))
		return gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(vte));
	/* this is only valid in < 0.38, 0.38 broke ABI */
	return vte->adjustment;
}


/* Wrap VTE 2.91 API using GdkRGBA with GdkColor so we use a single API on our side */

static void rgba_from_color(GdkRGBA *rgba, const GdkColor *color)
{
	rgba->red = color->red / 65535.0;
	rgba->green = color->green / 65535.0;
	rgba->blue = color->blue / 65535.0;
	rgba->alpha = 1.0;
}

#define WRAP_RGBA_SETTER(name) \
	static void wrap_##name(VteTerminal *terminal, const GdkColor *color) \
	{ \
		GdkRGBA rgba; \
		rgba_from_color(&rgba, color); \
		vf->name##_rgba(terminal, &rgba); \
	}

WRAP_RGBA_SETTER(vte_terminal_set_color_background)
WRAP_RGBA_SETTER(vte_terminal_set_color_bold)
WRAP_RGBA_SETTER(vte_terminal_set_color_foreground)

#undef WRAP_RGBA_SETTER


static gchar **vte_get_child_environment(void)
{
	const gchar *exclude_vars[] = {"COLUMNS", "LINES", "TERM", "TERM_PROGRAM", NULL};

	return utils_copy_environment(exclude_vars, "TERM", "xterm", NULL);
}


static void override_menu_key(void)
{
	if (gtk_menu_key_accel == NULL) /* for restoring the default value */
		g_object_get(G_OBJECT(gtk_settings_get_default()),
			"gtk-menu-bar-accel", &gtk_menu_key_accel, NULL);

	if (vte_config.ignore_menu_bar_accel)
		gtk_settings_set_string_property(gtk_settings_get_default(),
			"gtk-menu-bar-accel", "<Shift><Control><Mod1><Mod2><Mod3><Mod4><Mod5>F10", "Geany");
	else
		gtk_settings_set_string_property(gtk_settings_get_default(),
			"gtk-menu-bar-accel", gtk_menu_key_accel, "Geany");
}


static void on_startup_complete(G_GNUC_UNUSED GObject *dummy)
{
	GeanyDocument *doc = document_get_current();

	/* ensure the widget is mapped and fully initialized, so actions like pasting text work
	 * (see https://github.com/geany/geany/issues/2813 for details) */
	if (vte_config.vte)
		gtk_widget_realize(vte_config.vte);

	if (doc)
		vte_cwd((doc->real_path != NULL) ? doc->real_path : doc->file_name, FALSE);
}


static void on_add_new_terminal_activate(G_GNUC_UNUSED GtkMenuItem *menuitem,
										 G_GNUC_UNUSED gpointer user_data)
{
	vte_add_terminal();
}


void vte_init(void)
{
	if (vte_info.have_vte == FALSE)
	{	/* vte_info.have_vte can be false even if VTE is compiled in, think of command line option */
		geany_debug("Disabling terminal support");
		return;
	}

	if (!EMPTY(vte_info.lib_vte))
	{
		module = g_module_open(vte_info.lib_vte, G_MODULE_BIND_LAZY);
	}
#ifdef VTE_MODULE_PATH
	else
	{
		module = g_module_open(VTE_MODULE_PATH, G_MODULE_BIND_LAZY);
	}
#endif

	if (module == NULL)
	{
		gint i;
		const gchar *sonames[] = {
#ifdef __APPLE__
			"libvte-2.91.0.dylib", "libvte-2.91.dylib",
			"libvte2_90.9.dylib", "libvte2_90.dylib",
#endif
			"libvte-2.91.so", "libvte-2.91.so.0",
			"libvte2_90.so", "libvte2_90.so.9",
			NULL
		};

		for (i = 0; sonames[i] != NULL && module == NULL; i++)
		{
			module = g_module_open(sonames[i], G_MODULE_BIND_LAZY);
		}
	}

	if (module == NULL)
	{
		vte_info.have_vte = FALSE;
		geany_debug("Could not load libvte.so, embedded terminal support disabled");
		return;
	}
	else
	{
		geany_debug("Loaded libvte from %s", g_module_name(module));
		vf = g_new0(struct VteFunctions, 1);
		if (vte_register_symbols(module))
			vte_info.have_vte = TRUE;
		else
		{
			vte_info.have_vte = FALSE;
			g_free(vf);
			/* FIXME: is closing the module safe? see vte_close() and test on FreeBSD */
			/*g_module_close(module);*/
			module = NULL;
			return;
		}
	}

	vte_terminals = g_ptr_array_new();
	/* Restore previously saved terminal count (default 1). */
	{
		gint i;
		gint count = MAX(1, vte_info.terminal_count);
		for (i = 0; i < count; i++)
			vte_create_terminal();
	}

	/* setup the F10 menu override (so it works before the widget is first realised). */
	override_menu_key();

	/* Add "New Terminal" to the Tools menu */
	{
		GtkWidget *tools_menu = ui_lookup_widget(main_widgets.window, "tools1_menu");
		if (tools_menu)
		{
			GtkWidget *sep = gtk_separator_menu_item_new();
			GtkWidget *item = gtk_menu_item_new_with_mnemonic(_("_New Terminal"));

			gtk_widget_show(sep);
			gtk_container_add(GTK_CONTAINER(tools_menu), sep);

			gtk_widget_show(item);
			gtk_container_add(GTK_CONTAINER(tools_menu), item);
			g_signal_connect(item, "activate",
				G_CALLBACK(on_add_new_terminal_activate), NULL);
		}
	}

	/* Update vte_config.vte when the user switches to a different terminal page */
	g_signal_connect(msgwindow.notebook, "switch-page",
		G_CALLBACK(on_msgwin_switch_page_vte), NULL);

	g_signal_connect(geany_object, "geany-startup-complete", G_CALLBACK(on_startup_complete), NULL);
}


static void on_vte_realize(GtkWidget *widget, G_GNUC_UNUSED gpointer user_data)
{
	/* the vte widget has to be realised before color changes take effect */
	vte_apply_user_settings();
}


static gboolean vte_start_idle(gpointer user_data)
{
	if (vte_closing)
		return FALSE;
	VteTerminalTab *tab = user_data;
	vte_start(tab->vte);
	return FALSE;
}


static gboolean on_vte_focus_in(GtkWidget *widget, G_GNUC_UNUSED GdkEventFocus *event,
								gpointer user_data)
{
	VteTerminalTab *tab = user_data;
	vte_config.vte  = tab->vte;
	vte_config.menu = tab->menu;
	return FALSE;
}


static void on_msgwin_switch_page_vte(G_GNUC_UNUSED GtkNotebook *notebook, GtkWidget *page,
									  G_GNUC_UNUSED guint page_num,
									  G_GNUC_UNUSED gpointer user_data)
{
	guint i;
	if (vte_closing || !vte_terminals)
		return;
	for (i = 0; i < vte_terminals->len; i++)
	{
		VteTerminalTab *tab = g_ptr_array_index(vte_terminals, i);
		if (tab->hbox == page)
		{
			vte_config.vte  = tab->vte;
			vte_config.menu = tab->menu;
			break;
		}
	}
}


/* Look up the VteTerminalTab that owns the given vte widget. */
static VteTerminalTab *vte_tab_from_widget(GtkWidget *vte_widget)
{
	guint i;
	if (!vte_terminals)
		return NULL;
	for (i = 0; i < vte_terminals->len; i++)
	{
		VteTerminalTab *tab = g_ptr_array_index(vte_terminals, i);
		if (tab->vte == vte_widget)
			return tab;
	}
	return NULL;
}


static void on_vte_close_terminal_activate(G_GNUC_UNUSED GtkMenuItem *menuitem,
										   gpointer user_data)
{
	vte_close_tab((VteTerminalTab *) user_data);
}


/* Remove and destroy one terminal tab.  Updates vte_config.vte afterwards. */
static void vte_close_tab(VteTerminalTab *tab)
{
	gint page_num = gtk_notebook_page_num(GTK_NOTEBOOK(msgwindow.notebook), tab->hbox);

	/* stop the shell */
	g_signal_handlers_disconnect_by_func(tab->vte, G_CALLBACK(vte_start), NULL);
	if (tab->pid > 0)
	{
		kill(tab->pid, SIGINT);
		tab->pid = 0;
	}
	if (tab->label_update_source > 0)
	{
		g_source_remove(tab->label_update_source);
		tab->label_update_source = 0;
	}

	g_ptr_array_remove(vte_terminals, tab);

	/* removing the page destroys hbox, scrollbar, and vte; the label survives
	 * because we hold our own reference acquired in vte_create_terminal */
	gtk_notebook_remove_page(GTK_NOTEBOOK(msgwindow.notebook), page_num);

	g_object_unref(tab->label);
	gtk_widget_destroy(tab->menu);
	g_object_unref(tab->menu);
	g_free(tab);

	/* update vte_config.vte to whichever tab is now current, or NULL */
	if (vte_terminals->len > 0)
	{
		gint cur = gtk_notebook_get_current_page(GTK_NOTEBOOK(msgwindow.notebook));
		GtkWidget *cur_page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(msgwindow.notebook), cur);
		guint i;
		for (i = 0; i < vte_terminals->len; i++)
		{
			VteTerminalTab *t = g_ptr_array_index(vte_terminals, i);
			if (t->hbox == cur_page)
			{
				vte_config.vte  = t->vte;
				vte_config.menu = t->menu;
				break;
			}
		}
	}
	else
	{
		vte_config.vte  = NULL;
		vte_config.menu = NULL;
	}
}


/* Create one terminal tab and append it to the message-window notebook. */
static VteTerminalTab *vte_create_terminal(void)
{
	VteTerminalTab *tab;
	GtkWidget *vte, *scrollbar, *hbox;
	gchar *label_text;

	tab = g_new0(VteTerminalTab, 1);
	tab->clean = TRUE;

	vte_terminal_counter++;

	tab->vte = vte = vf->vte_terminal_new();
	scrollbar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL,
		vf->vte_terminal_get_adjustment(VTE_TERMINAL(vte)));
	gtk_widget_set_can_focus(scrollbar, FALSE);

	/* create menu now so copy/paste shortcuts work before the widget is shown */
	tab->menu = vte_create_popup_menu(tab);
	g_object_ref_sink(tab->menu);

	hbox = tab->hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(hbox), vte, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(hbox), scrollbar, FALSE, FALSE, 0);

	/* set the default widget size first to prevent VTE expanding too much,
	 * sometimes causing the hscrollbar to be too big or out of view. */
	gtk_widget_set_size_request(GTK_WIDGET(vte), 10, 10);
	vf->vte_terminal_set_size(VTE_TERMINAL(vte), 30, 1);

	vf->vte_terminal_set_mouse_autohide(VTE_TERMINAL(vte), TRUE);
	if (vf->vte_terminal_set_word_chars)
		vf->vte_terminal_set_word_chars(VTE_TERMINAL(vte), VTE_WORDCHARS);
	else if (vf->vte_terminal_set_word_char_exceptions)
		vf->vte_terminal_set_word_char_exceptions(VTE_TERMINAL(vte), VTE_ADDITIONAL_WORDCHARS);

	gtk_drag_dest_set(vte, GTK_DEST_DEFAULT_ALL,
		dnd_targets, G_N_ELEMENTS(dnd_targets), GDK_ACTION_COPY);

	/* pass tab as user_data so per-instance callbacks work */
	g_signal_connect(vte, "child-exited",        G_CALLBACK(vte_start),          NULL);
	g_signal_connect(vte, "button-press-event",  G_CALLBACK(vte_button_pressed), tab);
	g_signal_connect(vte, "event",               G_CALLBACK(vte_keypress_cb),    NULL);
	g_signal_connect(vte, "key-release-event",   G_CALLBACK(vte_keyrelease_cb),  tab);
	g_signal_connect(vte, "commit",              G_CALLBACK(vte_commit_cb),      tab);
	g_signal_connect(vte, "motion-notify-event", G_CALLBACK(on_motion_event),    NULL);
	g_signal_connect(vte, "drag-data-received",  G_CALLBACK(vte_drag_data_received), NULL);
	g_signal_connect(vte, "focus-in-event",      G_CALLBACK(on_vte_focus_in),    tab);

	/* register in the global list before vte_start_idle so the tab can be found */
	g_ptr_array_add(vte_terminals, tab);

	/* make this the active terminal */
	vte_config.vte  = vte;
	vte_config.menu = tab->menu;

	/* start shell on idle otherwise the initial prompt can get corrupted */
	g_idle_add(vte_start_idle, tab);

	if (vte_terminal_counter == 1)
		label_text = g_strdup(_("Terminal"));
	else
		label_text = g_strdup_printf(_("Terminal %u"), vte_terminal_counter);

	tab->label = gtk_label_new(label_text);
	g_free(label_text);
	/* Keep our own reference so the label is not destroyed if the notebook
	 * releases it (e.g. during page reorders triggered by older configs). */
	g_object_ref_sink(tab->label);

	/* Connect before show_all so the callback fires even when the notebook is
	 * already visible (i.e. for every terminal added after the first). */
	g_signal_connect_after(vte, "realize", G_CALLBACK(on_vte_realize), NULL);

	gtk_widget_show_all(hbox);

	if (vte_terminal_counter == 1)
	{
		/* first terminal always goes at the fixed MSG_VTE slot */
		gtk_notebook_insert_page(GTK_NOTEBOOK(msgwindow.notebook), hbox, tab->label, MSG_VTE);
	}
	else
	{
		gint page_num;
		gtk_notebook_append_page(GTK_NOTEBOOK(msgwindow.notebook), hbox, tab->label);
		page_num = gtk_notebook_page_num(GTK_NOTEBOOK(msgwindow.notebook), hbox);
		gtk_notebook_set_current_page(GTK_NOTEBOOK(msgwindow.notebook), page_num);
		msgwin_show_hide(TRUE);
		/* If the VTE was realized synchronously during show_all (because the
		 * notebook is already mapped), on_vte_realize may have already fired.
		 * Call vte_apply_user_settings() unconditionally to be safe. */
		if (gtk_widget_get_realized(vte))
			vte_apply_user_settings();
	}

	return tab;
}


/* Context for the tree-walk that blocks "child-exited" on any VteTerminal
 * that survived vte_close()'s per-tab loop (e.g. plugin-owned terminals). */
typedef struct {
	GType vte_type;
	guint sig_id;
} BlockVteData;

static void block_vte_child_exited_cb(GtkWidget *widget, gpointer data)
{
	BlockVteData *d = data;
	if (G_TYPE_CHECK_INSTANCE_TYPE(widget, d->vte_type))
		g_signal_handlers_block_matched(widget, G_SIGNAL_MATCH_ID,
		                                d->sig_id, 0, NULL, NULL, NULL);
	if (GTK_IS_CONTAINER(widget))
		gtk_container_forall(GTK_CONTAINER(widget), block_vte_child_exited_cb, d);
}


void vte_close(void)
{
	/* Signal vte_start / vte_start_idle to become no-ops immediately so that
	 * VTE's own "child-exited" emission during widget disposal cannot re-enter
	 * the spawn path and cause a recursive crash. */
	vte_closing = TRUE;

	/* Look up the signal ID once; we need it both for per-tab blocking below
	 * and for the whole-tree sweep afterwards. */
	guint sig_id = g_signal_lookup("child-exited", vf->vte_terminal_get_type());

	/* free all terminal tabs before unloading the vte module;
	 * this prevents a segfault on X close when the message window is hidden */
	if (vte_terminals)
	{
		guint i;
		for (i = 0; i < vte_terminals->len; i++)
		{
			VteTerminalTab *tab = g_ptr_array_index(vte_terminals, i);
			g_signal_handlers_disconnect_by_func(tab->vte, G_CALLBACK(vte_start), NULL);
			/* Block ALL remaining "child-exited" instance handlers (e.g. from plugins)
			 * BEFORE destroying the widget.  gtk_widget_destroy(tab->hbox) below will
			 * trigger vte_terminal_dispose() → emit_child_exited(); blocking here
			 * prevents any plugin handler from being called. */
			if (sig_id)
				g_signal_handlers_block_matched(tab->vte, G_SIGNAL_MATCH_ID,
				                                sig_id, 0, NULL, NULL, NULL);
			if (tab->pid > 0)
				kill(tab->pid, SIGINT);
			if (tab->label_update_source > 0)
				g_source_remove(tab->label_update_source);
			/* Destroy the hbox (container for vte + scrollbar) explicitly.
			 * gtk_widget_destroy() triggers gtk_widget_dispose() on the hbox,
			 * which calls gtk_container_remove(notebook, hbox) to unparent it,
			 * then destroys its children.  This guarantees the VTE is gone from
			 * the widget tree before gtk_widget_destroy(main_widgets.window) is
			 * called later, so vte_terminal_dispose() cannot fire a second time
			 * with plugin handlers in an invalid state. */
			if (GTK_IS_WIDGET(tab->hbox))
				gtk_widget_destroy(tab->hbox);
			g_object_unref(tab->label);
			gtk_widget_destroy(tab->menu);
			g_object_unref(tab->menu);
			g_free(tab);
		}
		g_ptr_array_free(vte_terminals, TRUE);
		vte_terminals = NULL;
	}

	/* Sweep the entire main-window widget tree and block "child-exited" on
	 * any VteTerminal instance that is NOT managed by vte_terminals — most
	 * notably plugin-owned terminals (e.g. the Scope plugin's GDB console).
	 * plugins_finalize() runs right after vte_close() returns; if we skip
	 * this sweep, plugin signal handlers on those widgets become dangling
	 * pointers by the time gtk_widget_destroy(main_widgets.window) fires
	 * vte_terminal_dispose() → emit_child_exited(). */
	if (sig_id && main_widgets.window)
	{
		BlockVteData d = { vf->vte_terminal_get_type(), sig_id };
		block_vte_child_exited_cb(main_widgets.window, &d);
	}

	vte_config.vte  = NULL;
	vte_config.menu = NULL;
	g_free(vte_config.shell);
	g_free(vte_config.font);
	g_free(vte_config.send_cmd_prefix);
	g_free(vf);
	g_free(gtk_menu_key_accel);
	/* Don't unload the module explicitly because it causes a segfault on FreeBSD. The segfault
	 * happens when the app really exits, not directly on g_module_close(). This still needs to
	 * be investigated. */
	/*g_module_close(module); */
}


static gboolean set_dirty_idle(gpointer user_data)
{
	VteTerminalTab *tab = user_data;
	gtk_widget_set_name(tab->label, "geany-terminal-dirty");
	tab->label_update_source = 0;
	return FALSE;
}


static void set_clean(VteTerminalTab *tab, gboolean value)
{
	if (tab->clean != value)
	{
		if (tab->label)
		{
			if (tab->label_update_source > 0)
			{
				g_source_remove(tab->label_update_source);
				tab->label_update_source = 0;
			}
			if (value)
				gtk_widget_set_name(tab->label, NULL);
			else
				tab->label_update_source = g_timeout_add(150, set_dirty_idle, tab);
		}
		tab->clean = value;
	}
}


static gboolean vte_keyrelease_cb(GtkWidget *widget, GdkEventKey *event, gpointer data)
{
	VteTerminalTab *tab = data;
	if (ui_is_keyval_enter_or_return(event->keyval) ||
		((event->keyval == GDK_KEY_c) && (event->state & GDK_CONTROL_MASK)))
	{
		/* assume any text on the prompt has been executed when pressing Enter/Return */
		set_clean(tab, TRUE);
	}
	return FALSE;
}


static gboolean vte_keypress_cb(GtkWidget *widget, GdkEventKey *event, gpointer data)
{
	if (vte_config.enable_bash_keys)
		return FALSE;	/* Ctrl-[CD] will be handled by the VTE itself */

	if (event->type != GDK_KEY_RELEASE)
		return FALSE;

	if ((event->keyval == GDK_KEY_c ||
		event->keyval == GDK_KEY_d ||
		event->keyval == GDK_KEY_C ||
		event->keyval == GDK_KEY_D) &&
		event->state & GDK_CONTROL_MASK &&
		! (event->state & GDK_SHIFT_MASK) && ! (event->state & GDK_MOD1_MASK))
	{
		vte_restart(widget);
		return TRUE;
	}
	return FALSE;
}


static void vte_commit_cb(VteTerminal *vte, gchar *arg1, guint arg2, gpointer user_data)
{
	VteTerminalTab *tab = user_data;
	set_clean(tab, FALSE);
}


static void vte_start(GtkWidget *widget)
{
	if (vte_closing)
		return;
	VteTerminalTab *tab = vte_tab_from_widget(widget);
	/* split the shell command line, so arguments will work too */
	gchar **argv = g_strsplit(vte_config.shell, " ", -1);

	if (argv != NULL)
	{
		gchar **env = vte_get_child_environment();

		if (vf->vte_terminal_spawn_sync)
		{
			GPid *pidp = tab ? &tab->pid : NULL;
			if (! vf->vte_terminal_spawn_sync(VTE_TERMINAL(widget), VTE_PTY_DEFAULT,
											  vte_info.dir, argv, env, 0, NULL, NULL,
											  pidp, NULL, NULL))
			{
				if (tab) tab->pid = -1;
			}
		}
		else
		{
			GPid new_pid = vf->vte_terminal_fork_command(VTE_TERMINAL(widget), argv[0], argv, env,
												vte_info.dir, TRUE, TRUE, TRUE);
			if (tab) tab->pid = new_pid;
		}
		g_strfreev(env);
		g_strfreev(argv);
	}
	else if (tab)
		tab->pid = 0; /* use 0 as invalid pid */

	if (tab)
		set_clean(tab, TRUE);
}


static void vte_restart(GtkWidget *widget)
{
	VteTerminalTab *tab = vte_tab_from_widget(widget);
	vte_get_working_directory(); /* try to keep the working directory when restarting the VTE */
	if (tab && tab->pid > 0)
	{
		kill(tab->pid, SIGINT);
		tab->pid = 0;
	}
	vf->vte_terminal_reset(VTE_TERMINAL(widget), TRUE, TRUE);
	vte_start(widget);
	if (tab)
		set_clean(tab, TRUE);
}


static gboolean vte_button_pressed(GtkWidget *widget, GdkEventButton *event, gpointer user_data)
{
	VteTerminalTab *tab = user_data;
	if (event->button == 3)
	{
		/* make this terminal the active one so popup actions target it */
		vte_config.vte  = tab->vte;
		vte_config.menu = tab->menu;
		gtk_widget_grab_focus(widget);
		gtk_menu_popup_at_pointer(GTK_MENU(tab->menu), (GdkEvent *) event);
		return TRUE;
	}
	else if (event->button == 2)
	{
		/* make this terminal the active one so actions target it */
		vte_config.vte  = tab->vte;
		vte_config.menu = tab->menu;
		gtk_widget_grab_focus(widget);
		if (event->type == GDK_BUTTON_PRESS)
		{
			if (vf->vte_terminal_paste_primary != NULL)
				vf->vte_terminal_paste_primary(VTE_TERMINAL(widget));
			else
				vf->vte_terminal_paste_clipboard(VTE_TERMINAL(widget));
		}
		return TRUE;
	}
	return FALSE;
}


static void vte_set_cursor_blink_mode(GtkWidget *vte)
{
	if (vf->vte_terminal_set_cursor_blink_mode != NULL)
		/* vte >= 0.17.1 */
		vf->vte_terminal_set_cursor_blink_mode(VTE_TERMINAL(vte),
			(vte_config.cursor_blinks) ? VTE_CURSOR_BLINK_ON : VTE_CURSOR_BLINK_OFF);
	else
		/* vte < 0.17.1 */
		vf->vte_terminal_set_cursor_blinks(VTE_TERMINAL(vte), vte_config.cursor_blinks);
}


static gboolean vte_is_2_91(void)
{
	guint major = vf->vte_get_major_version ? vf->vte_get_major_version() : 0;
	guint minor = vf->vte_get_minor_version ? vf->vte_get_minor_version() : 0;

	/* 2.91 API started at 0.38 */
	return ((major > 0 || (major == 0 && minor >= 38)) ||
	        /* 0.38 doesn't have runtime version checks, so check a symbol that didn't exist before */
	        vf->vte_terminal_spawn_sync != NULL);
}


static gboolean vte_register_symbols(GModule *mod)
{
	#define BIND_SYMBOL_FULL(name, dest) \
		g_module_symbol(mod, name, (void*)(dest))
	#define BIND_SYMBOL(field) \
		BIND_SYMBOL_FULL(#field, &vf->field)
	#define BIND_REQUIRED_SYMBOL_FULL(name, dest) \
		G_STMT_START { \
			if (! BIND_SYMBOL_FULL(name, dest)) \
			{ \
				g_critical(_("invalid VTE library \"%s\": missing symbol \"%s\""), \
						g_module_name(mod), name); \
				return FALSE; \
			} \
		} G_STMT_END
	#define BIND_REQUIRED_SYMBOL(field) \
		BIND_REQUIRED_SYMBOL_FULL(#field, &vf->field)
	#define BIND_REQUIRED_SYMBOL_RGBA_WRAPPED(field) \
		G_STMT_START { \
			BIND_REQUIRED_SYMBOL_FULL(#field, &vf->field##_rgba); \
			vf->field = wrap_##field; \
		} G_STMT_END

	BIND_SYMBOL(vte_get_major_version);
	BIND_SYMBOL(vte_get_minor_version);
	BIND_REQUIRED_SYMBOL(vte_terminal_new);
	BIND_REQUIRED_SYMBOL(vte_terminal_set_size);
	if (! BIND_SYMBOL(vte_terminal_spawn_sync))
		/* vte_terminal_spawn_sync() is available only in 0.38 */
		BIND_REQUIRED_SYMBOL(vte_terminal_fork_command);
	/* 0.38 removed vte_terminal_set_word_chars() */
	BIND_SYMBOL(vte_terminal_set_word_chars);
	/* 0.40 introduced it under a different API */
	BIND_SYMBOL(vte_terminal_set_word_char_exceptions);
	BIND_REQUIRED_SYMBOL(vte_terminal_set_mouse_autohide);
	BIND_REQUIRED_SYMBOL(vte_terminal_reset);
	BIND_REQUIRED_SYMBOL(vte_terminal_get_type);
	BIND_REQUIRED_SYMBOL(vte_terminal_set_scroll_on_output);
	BIND_REQUIRED_SYMBOL(vte_terminal_set_scroll_on_keystroke);
	BIND_REQUIRED_SYMBOL(vte_terminal_set_font);
	BIND_REQUIRED_SYMBOL(vte_terminal_set_scrollback_lines);
	BIND_REQUIRED_SYMBOL(vte_terminal_get_has_selection);
	BIND_REQUIRED_SYMBOL(vte_terminal_copy_clipboard);
	BIND_REQUIRED_SYMBOL(vte_terminal_paste_clipboard);
	BIND_SYMBOL(vte_terminal_paste_primary);

	if (vte_is_2_91())
	{
		BIND_REQUIRED_SYMBOL_RGBA_WRAPPED(vte_terminal_set_color_foreground);
		BIND_REQUIRED_SYMBOL_RGBA_WRAPPED(vte_terminal_set_color_bold);
		BIND_REQUIRED_SYMBOL_RGBA_WRAPPED(vte_terminal_set_color_background);
	}
	else
	{
		BIND_REQUIRED_SYMBOL(vte_terminal_set_color_foreground);
		BIND_REQUIRED_SYMBOL(vte_terminal_set_color_bold);
		BIND_REQUIRED_SYMBOL(vte_terminal_set_color_background);
	}
	BIND_REQUIRED_SYMBOL(vte_terminal_feed_child);
	if (! BIND_SYMBOL(vte_terminal_set_cursor_blink_mode))
		/* vte_terminal_set_cursor_blink_mode() is only available since 0.17.1, so if we don't find
		 * this symbol, we are probably on an older version and use the old API instead */
		BIND_REQUIRED_SYMBOL(vte_terminal_set_cursor_blinks);
	BIND_REQUIRED_SYMBOL(vte_terminal_select_all);
	BIND_REQUIRED_SYMBOL(vte_terminal_set_audible_bell);
	if (! BIND_SYMBOL(vte_terminal_get_adjustment))
		/* vte_terminal_get_adjustment() is available since 0.9 and removed in 0.38 */
		vf->vte_terminal_get_adjustment = default_vte_terminal_get_adjustment;

	#undef BIND_REQUIRED_SYMBOL_RGBA_WRAPPED
	#undef BIND_REQUIRED_SYMBOL
	#undef BIND_REQUIRED_SYMBOL_FULL
	#undef BIND_SYMBOL
	#undef BIND_SYMBOL_FULL

	return TRUE;
}


void vte_apply_user_settings(void)
{
	VteConfig *vc = &vte_config;
	PangoFontDescription *font_desc;
	guint i;

	if (! ui_prefs.msgwindow_visible || !vte_terminals)
		return;

	font_desc = pango_font_description_from_string(vc->font);

	for (i = 0; i < vte_terminals->len; i++)
	{
		VteTerminalTab *tab = g_ptr_array_index(vte_terminals, i);
		vf->vte_terminal_set_scrollback_lines(VTE_TERMINAL(tab->vte), vc->scrollback_lines);
		vf->vte_terminal_set_scroll_on_keystroke(VTE_TERMINAL(tab->vte), vc->scroll_on_key);
		vf->vte_terminal_set_scroll_on_output(VTE_TERMINAL(tab->vte), vc->scroll_on_out);
		vf->vte_terminal_set_font(VTE_TERMINAL(tab->vte), font_desc);
		vf->vte_terminal_set_color_foreground(VTE_TERMINAL(tab->vte), &vc->colour_fore);
		vf->vte_terminal_set_color_bold(VTE_TERMINAL(tab->vte), &vc->colour_fore);
		vf->vte_terminal_set_color_background(VTE_TERMINAL(tab->vte), &vc->colour_back);
		vf->vte_terminal_set_audible_bell(VTE_TERMINAL(tab->vte), prefs.beep_on_errors);
		vte_set_cursor_blink_mode(tab->vte);
	}

	pango_font_description_free(font_desc);
	override_menu_key();
}


static void vte_popup_menu_clicked(GtkMenuItem *menuitem, gpointer user_data)
{
	switch (GPOINTER_TO_INT(user_data))
	{
		case POPUP_COPY:
		{
			if (!vte_config.vte) break;
			if (vf->vte_terminal_get_has_selection(VTE_TERMINAL(vte_config.vte)))
				vf->vte_terminal_copy_clipboard(VTE_TERMINAL(vte_config.vte));
			break;
		}
		case POPUP_PASTE:
		{
			if (!vte_config.vte) break;
			vf->vte_terminal_paste_clipboard(VTE_TERMINAL(vte_config.vte));
			break;
		}
		case POPUP_SELECTALL:
		{
			vte_select_all();
			break;
		}
		case POPUP_CHANGEPATH:
		{
			GeanyDocument *doc = notebook_get_last_active_document();
			if (doc != NULL)
				vte_cwd(doc->file_name, TRUE);
			break;
		}
		case POPUP_RESTARTTERMINAL:
		{
			if (!vte_config.vte) break;
			vte_restart(vte_config.vte);
			break;
		}
		case POPUP_NEWTERMINAL:
		{
			vte_add_terminal();
			break;
		}
		case POPUP_PREFERENCES:
		{
			GtkWidget *notebook, *tab_page;

			prefs_show_dialog();

			notebook = ui_lookup_widget(ui_widgets.prefs_dialog, "notebook2");
			tab_page = ui_lookup_widget(ui_widgets.prefs_dialog, "frame_term");

			gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook),
				gtk_notebook_page_num(GTK_NOTEBOOK(notebook), GTK_WIDGET(tab_page)));

			break;
		}
	}
}


static GtkWidget *vte_create_popup_menu(VteTerminalTab *tab)
{
	GtkWidget *menu, *item;
	/* one accel group shared across all terminal popup menus */
	static GtkAccelGroup *accel_group = NULL;

	menu = gtk_menu_new();

	if (!accel_group)
	{
		accel_group = gtk_accel_group_new();
		gtk_window_add_accel_group(GTK_WINDOW(main_widgets.window), accel_group);
	}

	item = gtk_image_menu_item_new_from_stock(GTK_STOCK_COPY, NULL);
	gtk_widget_add_accelerator(item, "activate", accel_group,
		GDK_KEY_c, GEANY_PRIMARY_MOD_MASK | GDK_SHIFT_MASK, GTK_ACCEL_VISIBLE);
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);
	g_signal_connect(item, "activate", G_CALLBACK(vte_popup_menu_clicked), GINT_TO_POINTER(POPUP_COPY));

	item = gtk_image_menu_item_new_from_stock(GTK_STOCK_PASTE, NULL);
	gtk_widget_add_accelerator(item, "activate", accel_group,
		GDK_KEY_v, GEANY_PRIMARY_MOD_MASK | GDK_SHIFT_MASK, GTK_ACCEL_VISIBLE);
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);
	g_signal_connect(item, "activate", G_CALLBACK(vte_popup_menu_clicked), GINT_TO_POINTER(POPUP_PASTE));

	item = gtk_separator_menu_item_new();
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);

	item = gtk_image_menu_item_new_from_stock(GTK_STOCK_SELECT_ALL, NULL);
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);
	g_signal_connect(item, "activate", G_CALLBACK(vte_popup_menu_clicked), GINT_TO_POINTER(POPUP_SELECTALL));

	item = gtk_separator_menu_item_new();
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);

	item = gtk_image_menu_item_new_with_mnemonic(_("_Set Path From Document"));
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);
	g_signal_connect(item, "activate", G_CALLBACK(vte_popup_menu_clicked), GINT_TO_POINTER(POPUP_CHANGEPATH));

	item = gtk_image_menu_item_new_with_mnemonic(_("_Restart Terminal"));
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);
	g_signal_connect(item, "activate", G_CALLBACK(vte_popup_menu_clicked), GINT_TO_POINTER(POPUP_RESTARTTERMINAL));

	item = gtk_separator_menu_item_new();
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);

	item = gtk_menu_item_new_with_mnemonic(_("_New Terminal"));
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);
	g_signal_connect(item, "activate", G_CALLBACK(vte_popup_menu_clicked), GINT_TO_POINTER(POPUP_NEWTERMINAL));

	item = gtk_menu_item_new_with_mnemonic(_("_Close Terminal"));
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);
	g_signal_connect(item, "activate", G_CALLBACK(on_vte_close_terminal_activate), tab);

	item = gtk_separator_menu_item_new();
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);

	item = gtk_image_menu_item_new_from_stock(GTK_STOCK_PREFERENCES, NULL);
	gtk_widget_show(item);
	gtk_container_add(GTK_CONTAINER(menu), item);
	g_signal_connect(item, "activate", G_CALLBACK(vte_popup_menu_clicked), GINT_TO_POINTER(POPUP_PREFERENCES));

	msgwin_menu_add_common_items(GTK_MENU(menu));

	return menu;
}


/* If the command could be executed, TRUE is returned, FALSE otherwise (i.e. there was some text
 * on the prompt). */
gboolean vte_send_cmd(const gchar *cmd)
{
	VteTerminalTab *tab;

	g_return_val_if_fail(cmd != NULL, FALSE);

	if (!vte_config.vte)
		return FALSE;

	tab = vte_tab_from_widget(vte_config.vte);

	if (tab && tab->clean)
	{
		vf->vte_terminal_feed_child(VTE_TERMINAL(vte_config.vte), cmd, strlen(cmd));
		set_clean(tab, TRUE); /* vte_terminal_feed_child() also marks the vte as not clean */
		return TRUE;
	}
	else
		return FALSE;
}


/* Taken from Terminal by os-cillation: terminal_screen_get_working_directory, thanks.
 * Determines the working directory using various OS-specific mechanisms and stores the determined
 * directory in vte_info.dir. Note: vte_info.dir contains the real path. */
const gchar *vte_get_working_directory(void)
{
	VteTerminalTab *tab = vte_config.vte ? vte_tab_from_widget(vte_config.vte) : NULL;
	GPid active_pid = tab ? tab->pid : 0;

	if (active_pid > 0)
	{
		gchar  buffer[4096 + 1];
		gchar *file = g_strdup_printf("/proc/%d/cwd", active_pid);
		gint   length = readlink(file, buffer, sizeof(buffer));

		if (length > 0 && *buffer == '/')
		{
			buffer[length] = '\0';
			g_free(vte_info.dir);
			vte_info.dir = g_strdup(buffer);
		}
		else if (length == 0)
		{
			gchar *cwd = g_get_current_dir();

			if (cwd != NULL)
			{
				if (chdir(file) == 0)
				{
					g_free(vte_info.dir);
					vte_info.dir = g_get_current_dir();
					if (chdir(cwd) != 0)
						geany_debug("%s: %s", G_STRFUNC, g_strerror(errno));
				}
				g_free(cwd);
			}
		}
		g_free(file);
	}

	return vte_info.dir;
}


/* Changes the current working directory of the VTE to the path of the given filename.
 * filename is expected to be in UTF-8 encoding.
 * filename can also be a path, then it is used directly.
 * If force is set to TRUE, it will always change the cwd
 */
void vte_cwd(const gchar *filename, gboolean force)
{
	if (vte_info.have_vte && (vte_config.follow_path || force) &&
		filename != NULL && g_path_is_absolute(filename))
	{
		gchar *path;

		if (g_file_test(filename, G_FILE_TEST_IS_DIR))
			path = g_strdup(filename);
		else
			path = g_path_get_dirname(filename);

		vte_get_working_directory(); /* refresh vte_info.dir */
		if (! utils_str_equal(path, vte_info.dir))
		{
			/* use g_shell_quote to avoid problems with spaces, '!' or something else in path */
			gchar *quoted_path = g_shell_quote(path);
			const gchar *cmd_prefix = vte_config.send_cmd_prefix ? vte_config.send_cmd_prefix : "";
			gchar *cmd = g_strconcat(cmd_prefix, "cd ", quoted_path, "\n", NULL);
			if (! vte_send_cmd(cmd))
			{
				const gchar *msg = _("Directory not changed because the terminal may contain some input (press Ctrl+C or Enter to clear it).");
				ui_set_statusbar(FALSE, "%s", msg);
				geany_debug("%s", msg);
			}
			g_free(quoted_path);
			g_free(cmd);
		}
		g_free(path);
	}
}


static void vte_drag_data_received(GtkWidget *widget, GdkDragContext *drag_context,
								   gint x, gint y, GtkSelectionData *data, guint info, guint ltime)
{
	if (info == TARGET_TEXT_PLAIN)
	{
		if (gtk_selection_data_get_format(data) == 8 && gtk_selection_data_get_length(data) > 0)
			vf->vte_terminal_feed_child(VTE_TERMINAL(widget),
				(const gchar*) gtk_selection_data_get_data(data),
				gtk_selection_data_get_length(data));
	}
	else
	{
		gchar *text = (gchar*) gtk_selection_data_get_text(data);
		if (!EMPTY(text))
			vf->vte_terminal_feed_child(VTE_TERMINAL(widget), text, strlen(text));
		g_free(text);
	}
	gtk_drag_finish(drag_context, TRUE, FALSE, ltime);
}


static void on_check_run_in_vte_toggled(GtkToggleButton *togglebutton, GtkWidget *user_data)
{
	g_return_if_fail(GTK_IS_WIDGET(user_data));
	gtk_widget_set_sensitive(user_data, gtk_toggle_button_get_active(togglebutton));
}


static void on_term_font_set(GtkFontButton *widget, gpointer user_data)
{
	const gchar *fontbtn = gtk_font_button_get_font_name(widget);

	if (! utils_str_equal(fontbtn, vte_config.font))
	{
		SETPTR(vte_config.font, g_strdup(gtk_font_button_get_font_name(widget)));
		vte_apply_user_settings();
	}
}


static void on_term_fg_color_set(GtkColorButton *widget, gpointer user_data)
{
	gtk_color_button_get_color(widget, &vte_config.colour_fore);
}


static void on_term_bg_color_set(GtkColorButton *widget, gpointer user_data)
{
	gtk_color_button_get_color(widget, &vte_config.colour_back);
}


void vte_append_preferences_tab(void)
{
	if (vte_info.have_vte)
	{
		GtkWidget *frame_term, *button_shell, *entry_shell;
		GtkWidget *check_run_in_vte, *check_skip_script;
		GtkWidget *font_button, *fg_color_button, *bg_color_button;

		button_shell = GTK_WIDGET(ui_lookup_widget(ui_widgets.prefs_dialog, "button_term_shell"));
		entry_shell = GTK_WIDGET(ui_lookup_widget(ui_widgets.prefs_dialog, "entry_shell"));
		ui_setup_open_button_callback(button_shell, NULL,
			GTK_FILE_CHOOSER_ACTION_OPEN, GTK_ENTRY(entry_shell));

		check_skip_script = GTK_WIDGET(ui_lookup_widget(ui_widgets.prefs_dialog, "check_skip_script"));
		gtk_widget_set_sensitive(check_skip_script, vte_config.run_in_vte);

		check_run_in_vte = GTK_WIDGET(ui_lookup_widget(ui_widgets.prefs_dialog, "check_run_in_vte"));
		g_signal_connect(G_OBJECT(check_run_in_vte), "toggled",
			G_CALLBACK(on_check_run_in_vte_toggled), check_skip_script);

		font_button = ui_lookup_widget(ui_widgets.prefs_dialog, "font_term");
		g_signal_connect(font_button, "font-set",  G_CALLBACK(on_term_font_set), NULL);

		fg_color_button = ui_lookup_widget(ui_widgets.prefs_dialog, "color_fore");
		g_signal_connect(fg_color_button, "color-set", G_CALLBACK(on_term_fg_color_set), NULL);

		bg_color_button = ui_lookup_widget(ui_widgets.prefs_dialog, "color_back");
		g_signal_connect(bg_color_button, "color-set", G_CALLBACK(on_term_bg_color_set), NULL);

		frame_term = ui_lookup_widget(ui_widgets.prefs_dialog, "frame_term");
		gtk_widget_show_all(frame_term);
	}
}


void vte_select_all(void)
{
	if (vf->vte_terminal_select_all != NULL && vte_config.vte)
		vf->vte_terminal_select_all(VTE_TERMINAL(vte_config.vte));
}


void vte_send_selection_to_vte(void)
{
	GeanyDocument *doc;
	gchar *text;
	gsize len;

	if (!vte_config.vte) return;

	doc = document_get_current();
	g_return_if_fail(doc != NULL);

	if (sci_has_selection(doc->editor->sci))
	{
		text = sci_get_selection_contents(doc->editor->sci);
	}
	else
	{	/* Get the current line */
		gint line_num = sci_get_current_line(doc->editor->sci);
		text = sci_get_line(doc->editor->sci, line_num);
	}

	len = strlen(text);

	if (vte_config.send_selection_unsafe)
	{	/* Explicitly append a trailing newline character to get the command executed,
		   this is disabled by default as it could cause all sorts of damage. */
		if (text[len-1] != '\n' && text[len-1] != '\r')
		{
			SETPTR(text, g_strconcat(text, "\n", NULL));
			len++;
		}
	}
	else
	{	/* Make sure there is no newline character at the end to prevent unwanted execution */
		while (text[len-1] == '\n' || text[len-1] == '\r')
		{
			text[len-1] = '\0';
			len--;
		}
	}

	vf->vte_terminal_feed_child(VTE_TERMINAL(vte_config.vte), text, len);

	/* show the active terminal tab */
	{
		VteTerminalTab *active = vte_tab_from_widget(vte_config.vte);
		gint page = active
			? gtk_notebook_page_num(GTK_NOTEBOOK(msgwindow.notebook), active->hbox)
			: MSG_VTE;
		gtk_notebook_set_current_page(GTK_NOTEBOOK(msgwindow.notebook), page);
	}
	gtk_widget_grab_focus(vte_config.vte);
	msgwin_show_hide(TRUE);

	g_free(text);
}


/* Open a new terminal tab, inheriting the active terminal's working directory. */
void vte_add_terminal(void)
{
	if (!vte_info.have_vte)
		return;

	/* Update vte_info.dir to the active shell's cwd before starting the new tab */
	vte_get_working_directory();
	vte_create_terminal();
}


/* Return the number of currently open terminal tabs. */
guint vte_get_terminal_count(void)
{
	return vte_terminals ? vte_terminals->len : 0;
}


/* Return TRUE if w is one of the VTE terminal widgets (for focus/select-all checks). */
gboolean vte_is_terminal_widget(GtkWidget *w)
{
	guint i;
	if (!vte_terminals)
		return FALSE;
	for (i = 0; i < vte_terminals->len; i++)
	{
		VteTerminalTab *tab = g_ptr_array_index(vte_terminals, i);
		if (tab->vte == w)
			return TRUE;
	}
	return FALSE;
}


#endif
