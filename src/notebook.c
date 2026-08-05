/*
 *      notebook.c - this file is part of Geany, a fast and lightweight IDE
 *
 *      Copyright 2006 The Geany contributors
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
 * Notebook tab Drag 'n' Drop reordering and tab management.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include "notebook.h"

#include "callbacks.h"
#include "documentprivate.h"
#include "editor.h"
#include "geanyobject.h"
#include "highlighting.h"
#include "keybindings.h"
#include "main.h"
#include "support.h"
#include "ui_utils.h"
#include "utils.h"

#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>


#define GEANY_DND_NOTEBOOK_TAB_TYPE	"geany_dnd_notebook_tab"

static const GtkTargetEntry drag_targets[] =
{
	{ (gchar *) GEANY_DND_NOTEBOOK_TAB_TYPE, GTK_TARGET_SAME_APP | GTK_TARGET_SAME_WIDGET, 0 }
};

static const GtkTargetEntry files_drop_targets[] = {
	{ (gchar *) "STRING",			0, 0 },
	{ (gchar *) "UTF8_STRING",		0, 0 },
	{ (gchar *) "text/plain",		0, 0 },
	{ (gchar *) "text/uri-list",	0, 0 }
};

static const gsize MAX_MRU_DOCS = 20;
static GQueue *mru_docs = NULL;
static guint mru_pos = 0;

static gboolean switch_in_progress = FALSE;
static GtkWidget *switch_dialog = NULL;
static GtkWidget *switch_dialog_label = NULL;

/* Multi-panel editor notebook support */
static GList *editor_notebooks = NULL;       /* all editor notebooks; primary (main_widgets.notebook) is always first */
static GtkNotebook *focused_editor_nb = NULL; /* last notebook that had a page switch */
static GeanyDocument *last_active_editor_doc = NULL; /* last focused editor document across all panels */


static void
notebook_page_reordered_cb(GtkNotebook *notebook, GtkWidget *child, guint page_num,
		gpointer user_data);

static void
on_window_drag_data_received(GtkWidget *widget, GdkDragContext *drag_context,
		gint x, gint y, GtkSelectionData *data, guint target_type,
		guint event_time, gpointer user_data);

static void
notebook_tab_close_clicked_cb(GtkButton *button, gpointer user_data);

static void setup_tab_dnd(void);


/* Walk up from doc's PRIMARY sci to find the direct notebook child widget (the vbox).
 * Always uses primary_sci so we find the primary tab, not a secondary view.
 * Returns NULL if the sci is not inside any notebook. */
static GtkWidget *editor_find_notebook_child(GeanyDocument *doc)
{
	/* Use primary_sci to locate the primary tab, not the currently active sci
	 * (which may be a secondary view in a different panel). */
	ScintillaObject *primary = doc->editor->primary_sci
		? doc->editor->primary_sci : doc->editor->sci;
	GtkWidget *child = GTK_WIDGET(primary);
	GtkWidget *parent = gtk_widget_get_parent(child);
	while (parent && !GTK_IS_NOTEBOOK(parent))
	{
		child = parent;
		parent = gtk_widget_get_parent(child);
	}
	return GTK_IS_NOTEBOOK(parent) ? child : NULL;
}


gint notebook_get_total_editor_pages(void)
{
	gint total = 0;
	for (GList *l = editor_notebooks; l; l = l->next)
	{
		GtkNotebook *nb = GTK_NOTEBOOK(l->data);
		gint n = gtk_notebook_get_n_pages(nb);
		for (gint i = 0; i < n; i++)
		{
			GtkWidget *page = gtk_notebook_get_nth_page(nb, i);
			/* Don't count secondary view pages as independent editor pages */
			if (page && !g_object_get_data(G_OBJECT(page), "geany_secondary_view"))
				total++;
		}
	}
	return total;
}


GtkNotebook *notebook_get_focused_editor(void)
{
	if (focused_editor_nb)
		return focused_editor_nb;
	return GTK_NOTEBOOK(main_widgets.notebook);
}


/* Returns the last document that was active in any editor panel.
 * Falls back to document_get_current() if no tracking has occurred yet.
 * Use this instead of document_get_current() when a non-editor widget (e.g. VTE)
 * needs the most recently focused editor document. */
GeanyDocument *notebook_get_last_active_document(void)
{
	if (last_active_editor_doc && DOC_VALID(last_active_editor_doc))
		return last_active_editor_doc;
	return document_get_current();
}


GtkNotebook *notebook_find_for_doc(GeanyDocument *doc)
{
	if (!doc || !doc->editor || !doc->editor->sci)
		return NULL;
	GtkWidget *child = editor_find_notebook_child(doc);
	if (!child) return NULL;
	GtkWidget *parent = gtk_widget_get_parent(child);
	if (!parent || !GTK_IS_NOTEBOOK(parent)) return NULL;
	return GTK_NOTEBOOK(parent);
}


/* Fires when any descendant of an editor notebook gets keyboard focus.
 * Used to track which editor panel is active when clicking in the text area
 * (no switch-page fires in that case, especially with single-tab notebooks). */
static void on_editor_notebook_set_focus_child(GtkContainer *container,
                                               GtkWidget *child,
                                               gpointer user_data)
{
	if (!child) return;  /* focus leaving this notebook */

	GtkNotebook *nb = GTK_NOTEBOOK(container);
	if (focused_editor_nb == nb) return;  /* already the focused notebook, no change */

	focused_editor_nb = nb;

	/* Trigger the full UI update (symbols, statusbar, window title, etc.)
	 * for the newly active document.  Skip non-GtkBox pages (components/plugins). */
	if (!GTK_IS_BOX(child)) return;
	GeanyDocument *doc = document_get_from_notebook_child(child);
	if (doc)
	{
		last_active_editor_doc = doc;
		callbacks_handle_switch_page(doc);
	}
}


gboolean notebook_has_editor_tabs(GtkNotebook *nb)
{
	if (!nb) return FALSE;
	gint n = gtk_notebook_get_n_pages(nb);
	for (gint i = 0; i < n; i++)
	{
		GtkWidget *page = gtk_notebook_get_nth_page(nb, i);
		/* Non-GtkBox pages (e.g. VTE hbox is GtkBox, but component or plugin
		 * widgets may not be) are never editor tabs — skip them silently. */
		if (!page || !GTK_IS_BOX(page)) continue;
		/* Skip secondary views — only count primary editor tabs */
		if (document_get_from_notebook_child(page)
			&& !g_object_get_data(G_OBJECT(page), "geany_secondary_view"))
			return TRUE;
	}
	return FALSE;
}


void notebook_move_editor_tab(GtkNotebook *src, gint page_num, GtkNotebook *dst, gint pos)
{
	GtkWidget *child = gtk_notebook_get_nth_page(src, page_num);
	if (!child) return;

	/* Ensure dst is tracked as an editor notebook before the move */
	notebook_register_editor_notebook(dst);

	GtkWidget *tab_label = gtk_notebook_get_tab_label(src, child);
	if (tab_label) g_object_ref(tab_label);
	g_object_ref(child);

	gtk_notebook_remove_page(src, page_num);

	gint new_page = gtk_notebook_insert_page(dst, child, tab_label, pos);

	if (tab_label) g_object_unref(tab_label);
	g_object_unref(child);

	gtk_notebook_set_tab_reorderable(dst, child, TRUE);
	gtk_notebook_set_tab_detachable(dst, child, TRUE);
	gtk_notebook_set_current_page(dst, new_page);
	focused_editor_nb = dst;

	/* If src lost all editor tabs and is not the primary notebook, unregister it */
	if (src != GTK_NOTEBOOK(main_widgets.notebook) && !notebook_has_editor_tabs(src))
		notebook_unregister_editor_notebook(src);
}


void notebook_move_doc_to_panel(GeanyDocument *doc, const gchar *panel_name)
{
	if (!doc || !panel_name || !*panel_name) return;

	GeanyPanel *target = NULL;
	for (GList *l = all_panels; l; l = l->next)
	{
		GeanyPanel *p = (GeanyPanel *)l->data;
		if (p->name && g_str_equal(p->name, panel_name)) { target = p; break; }
	}
	if (!target) return;

	GtkNotebook *src_nb = notebook_find_for_doc(doc);
	if (!src_nb || GTK_NOTEBOOK(target->notebook) == src_nb) return;

	GtkWidget *nb_child = editor_find_notebook_child(doc);
	if (!nb_child) return;
	gint page_num = gtk_notebook_page_num(src_nb, nb_child);
	if (page_num < 0) return;

	notebook_move_editor_tab(src_nb, page_num, GTK_NOTEBOOK(target->notebook), -1);
}


void notebook_remove_page_in(GtkNotebook *nb, gint page_num)
{
	gint current = gtk_notebook_get_current_page(nb);

	if (page_num == current && gtk_notebook_get_n_pages(nb) > 1)
	{
		gint next_page;
		if (file_prefs.tab_order_ltr)
			next_page = current + 1;
		else if (current > 0)
			next_page = current - 1;
		else
			next_page = current + 1;

		/* Clamp: after removal there will be one fewer page */
		if (next_page >= gtk_notebook_get_n_pages(nb))
			next_page = gtk_notebook_get_n_pages(nb) - 2;
		if (next_page >= 0)
			gtk_notebook_set_current_page(nb, next_page);
	}

	gtk_notebook_remove_page(nb, page_num);
}


static void update_mru_docs_head(GeanyDocument *doc)
{
	if (doc)
	{
		g_queue_remove(mru_docs, doc);
		g_queue_push_head(mru_docs, doc);

		if (g_queue_get_length(mru_docs) > MAX_MRU_DOCS)
			g_queue_pop_tail(mru_docs);
	}
}


/* before the tab changes, add the current document to the MRU list */
static void on_notebook_switch_page(GtkNotebook *notebook,
	gpointer page, guint page_num, gpointer user_data)
{
	GeanyDocument *new;

	/* Track which editor notebook was most recently active */
	focused_editor_nb = notebook;

	if (!mru_docs)
		return; /* notebook_init() hasn't run yet */

	/* Use the page widget directly so this works for any editor notebook.
	 * Non-GtkBox pages (plugins or components in a mixed panel) aren't editor tabs. */
	new = (page && GTK_IS_BOX((GtkWidget *)page))
	    ? document_get_from_notebook_child((GtkWidget *)page) : NULL;

	/* Don't add secondary view page switches to MRU — they're views, not documents */
	if (page && g_object_get_data(G_OBJECT(page), "geany_secondary_view"))
		return;

	/* Track the last editor document switched to across all panels */
	if (new)
		last_active_editor_doc = new;

	/* insert the very first document (when adding the second document
	 * and switching to it) */
	if (g_queue_get_length(mru_docs) == 0 && notebook_get_total_editor_pages() == 2)
		update_mru_docs_head(document_get_current());

	if (!switch_in_progress)
		update_mru_docs_head(new);
}


static void on_document_close(GObject *obj, GeanyDocument *doc)
{
	if (last_active_editor_doc == doc)
		last_active_editor_doc = NULL;

	if (! main_status.quitting)
	{
		g_queue_remove(mru_docs, doc);
		/* this prevents the pop up window from showing when there's a single
		 * document (count all editor notebooks) */
		if (notebook_get_total_editor_pages() == 2)
			g_queue_clear(mru_docs);
	}
}


static GtkWidget *ui_minimal_dialog_new(GtkWindow *parent, const gchar *title)
{
	GtkWidget *dialog;

	dialog = gtk_window_new(GTK_WINDOW_POPUP);

	if (parent)
	{
		gtk_window_set_transient_for(GTK_WINDOW(dialog), parent);
		gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog), TRUE);
	}
	gtk_window_set_title(GTK_WINDOW(dialog), title);
	gtk_window_set_type_hint(GTK_WINDOW(dialog), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_window_set_position(GTK_WINDOW(dialog), GTK_WIN_POS_CENTER_ON_PARENT);

	gtk_widget_set_name(dialog, "GeanyDialog");
	return dialog;
}


static gboolean is_modifier_key(guint keyval)
{
	switch (keyval)
	{
		case GDK_KEY_Shift_L:
		case GDK_KEY_Shift_R:
		case GDK_KEY_Control_L:
		case GDK_KEY_Control_R:
		case GDK_KEY_Meta_L:
		case GDK_KEY_Meta_R:
		case GDK_KEY_Alt_L:
		case GDK_KEY_Alt_R:
		case GDK_KEY_Super_L:
		case GDK_KEY_Super_R:
		case GDK_KEY_Hyper_L:
		case GDK_KEY_Hyper_R:
			return TRUE;
		default:
			return FALSE;
	}
}


static gboolean on_key_release_event(GtkWidget *widget, GdkEventKey *ev, gpointer user_data)
{
	/* user may have rebound keybinding to a different modifier than Ctrl, so check all */
	if (switch_in_progress && is_modifier_key(ev->keyval))
	{
		GeanyDocument *doc;

		switch_in_progress = FALSE;

		if (switch_dialog)
		{
			gtk_widget_destroy(switch_dialog);
			switch_dialog = NULL;
		}

		doc = document_get_current();
		update_mru_docs_head(doc);
		mru_pos = 0;
		document_check_disk_status(doc, TRUE);
	}
	return FALSE;
}


static GtkWidget *create_switch_dialog(void)
{
	GtkWidget *dialog, *widget, *vbox;

	dialog = ui_minimal_dialog_new(GTK_WINDOW(main_widgets.window), _("Switch to Document"));
	gtk_window_set_decorated(GTK_WINDOW(dialog), FALSE);
	gtk_window_set_default_size(GTK_WINDOW(dialog), 200, -1);

	vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_container_set_border_width(GTK_CONTAINER(vbox), 12);
	gtk_container_add(GTK_CONTAINER(dialog), vbox);

	widget = gtk_image_new_from_stock(GTK_STOCK_JUMP_TO, GTK_ICON_SIZE_BUTTON);
	gtk_container_add(GTK_CONTAINER(vbox), widget);

	widget = gtk_label_new(NULL);
	gtk_label_set_justify(GTK_LABEL(widget), GTK_JUSTIFY_CENTER);
	gtk_container_add(GTK_CONTAINER(vbox), widget);
	switch_dialog_label = widget;

	g_signal_connect(dialog, "key-release-event", G_CALLBACK(on_key_release_event), NULL);
	return dialog;
}


static void update_filename_label(void)
{
	guint i;
	guint queue_length;
	GeanyDocument *doc;
	GString *markup = g_string_new(NULL);

	if (!switch_dialog)
	{
		switch_dialog = create_switch_dialog();
		gtk_widget_show_all(switch_dialog);
	}

	queue_length = g_queue_get_length(mru_docs);
	for (i = mru_pos; (i <= mru_pos + 3) && (doc = g_queue_peek_nth(mru_docs, i % queue_length)); i++)
	{
		gchar *basename;

		basename = g_path_get_basename(DOC_FILENAME(doc));
		SETPTR(basename, g_markup_escape_text(basename, -1));

		if (i == mru_pos)
			g_string_printf(markup, "<b>%s</b>", basename);
		else if (i % queue_length == mru_pos)    /* && i != mru_pos */
		{
			/* We have wrapped around and got to the starting document again */
			g_free(basename);
			break;
		}
		else
		{
			g_string_append(markup, "\n");
			if (doc->changed)
				SETPTR(basename, g_strconcat("<span color='red'>", basename, "</span>", NULL));
			g_string_append(markup, basename);
		}
		g_free(basename);
	}
	gtk_label_set_markup(GTK_LABEL(switch_dialog_label), markup->str);
	g_string_free(markup, TRUE);
}


static gboolean on_switch_timeout(G_GNUC_UNUSED gpointer data)
{
	if (!switch_in_progress || switch_dialog)
	{
		return FALSE;
	}

	update_filename_label();
	return FALSE;
}


void notebook_switch_tablastused(void)
{
	GeanyDocument *last_doc;
	gboolean switch_start = !switch_in_progress;

	mru_pos += 1;
	last_doc = g_queue_peek_nth(mru_docs, mru_pos);

	if (! DOC_VALID(last_doc))
	{
		utils_beep();
		mru_pos = 0;
		last_doc = g_queue_peek_nth(mru_docs, mru_pos);
	}
	if (! DOC_VALID(last_doc))
		return;

	switch_in_progress = TRUE;
	document_show_tab(last_doc);

	/* if there's a modifier key, we can switch back in MRU order each time unless
	 * the key is released */
	if (switch_start)
		g_timeout_add(600, on_switch_timeout, NULL);
	else
		update_filename_label();
}


gboolean notebook_switch_in_progress(void)
{
	return switch_in_progress;
}


static gboolean focus_sci(GtkWidget *widget, GdkEventButton *event, gpointer user_data)
{
	GeanyDocument *doc = document_get_current();

	if (doc != NULL && event->button == 1)
	{
		/* If the clicked tab is a secondary view tab, focus its secondary sci.
		 * Otherwise focus the primary sci (swaps back if secondary was active). */
		GtkNotebook *nb = notebook_get_focused_editor();
		gint page = nb ? gtk_notebook_get_current_page(nb) : -1;
		GtkWidget *page_widget = (page >= 0) ? gtk_notebook_get_nth_page(nb, page) : NULL;

		if (page_widget && g_object_get_data(G_OBJECT(page_widget), "geany_secondary_view"))
		{
			/* Find the secondary sci in this page and focus it */
			GList *children = gtk_container_get_children(GTK_CONTAINER(page_widget));
			if (children)
			{
				gtk_widget_grab_focus(GTK_WIDGET(children->data));
				g_list_free(children);
			}
		}
		else
		{
			/* Primary tab: focus the primary sci (swaps editor->sci back if needed) */
			ScintillaObject *target = doc->editor->primary_sci
				? doc->editor->primary_sci : doc->editor->sci;
			gtk_widget_grab_focus(GTK_WIDGET(target));
		}
	}
	return FALSE;
}


static gboolean gtk_notebook_show_arrows(GtkNotebook *notebook)
{
	return gtk_notebook_get_scrollable(notebook);
#if 0
	/* To get this working we would need to define at least the first two fields of
	 * GtkNotebookPage since it is a private field. The better way would be to
	 * subclass GtkNotebook.
struct _FakeGtkNotebookPage
{
	GtkWidget *child;
	GtkWidget *tab_label;
};
 */
	gboolean show_arrow = FALSE;
	GList *children;

	if (! notebook->scrollable)
		return FALSE;

	children = notebook->children;
	while (children)
	{
		struct _FakeGtkNotebookPage *page = children->data;

		if (page->tab_label && ! gtk_widget_get_child_visible(page->tab_label))
			show_arrow = TRUE;

		children = children->next;
	}
	return show_arrow;
#endif
}


static gboolean is_position_on_tab_bar(GtkNotebook *notebook, GdkEventButton *event)
{
	GtkWidget *page;
	GtkWidget *tab;
	GtkWidget *nb;
	GtkPositionType tab_pos;
	gint scroll_arrow_hlength, scroll_arrow_vlength;
	gdouble x, y;

	page = gtk_notebook_get_nth_page(notebook, 0);
	g_return_val_if_fail(page != NULL, FALSE);

	tab = gtk_notebook_get_tab_label(notebook, page);
	g_return_val_if_fail(tab != NULL, FALSE);

	tab_pos = gtk_notebook_get_tab_pos(notebook);
	nb = GTK_WIDGET(notebook);

	gtk_widget_style_get(GTK_WIDGET(notebook), "scroll-arrow-hlength", &scroll_arrow_hlength,
		"scroll-arrow-vlength", &scroll_arrow_vlength, NULL);

	if (! gdk_event_get_coords((GdkEvent*) event, &x, &y))
	{
		x = event->x;
		y = event->y;
	}

	switch (tab_pos)
	{
		case GTK_POS_TOP:
		case GTK_POS_BOTTOM:
		{
			if (event->y >= 0 && event->y <= gtk_widget_get_allocated_height(tab))
			{
				if (! gtk_notebook_show_arrows(notebook) || (
					x > scroll_arrow_hlength &&
					x < gtk_widget_get_allocated_width(nb) - scroll_arrow_hlength))
					return TRUE;
			}
			break;
		}
		case GTK_POS_LEFT:
		case GTK_POS_RIGHT:
		{
			if (event->x >= 0 && event->x <= gtk_widget_get_allocated_width(tab))
			{
				if (! gtk_notebook_show_arrows(notebook) || (
					y > scroll_arrow_vlength &&
					y < gtk_widget_get_allocated_height(nb) - scroll_arrow_vlength))
					return TRUE;
			}
		}
	}

	return FALSE;
}


static void tab_bar_menu_activate_cb(GtkMenuItem *menuitem, gpointer data)
{
	GeanyDocument *doc = data;

	if (! DOC_VALID(doc))
		return;

	document_show_tab(doc);
}


/* Switch to any notebook page — used for secondary view entries in the tab list. */
static void tab_bar_menu_switch_page_cb(GtkMenuItem *item, gpointer data)
{
	GtkWidget *page = data;
	GtkWidget *nb_widget = gtk_widget_get_parent(page);
	if (GTK_IS_NOTEBOOK(nb_widget))
		gtk_notebook_set_current_page(GTK_NOTEBOOK(nb_widget),
		                              gtk_notebook_page_num(GTK_NOTEBOOK(nb_widget), page));
}


static void on_open_in_new_window_activate(GtkMenuItem *menuitem, gpointer user_data)
{
	GeanyDocument *doc = user_data;
	gchar *doc_path;

	g_return_if_fail(doc->is_valid);

	doc_path = utils_get_locale_from_utf8(doc->file_name);
	utils_start_new_geany_instance(doc_path);
	g_free(doc_path);
}


static gboolean has_tabs_on_right(GeanyDocument *doc)
{
	GtkNotebook *nb = notebook_find_for_doc(doc);
	if (!nb) return FALSE;
	GtkWidget *child = editor_find_notebook_child(doc);
	if (!child) return FALSE;
	gint total_pages = gtk_notebook_get_n_pages(nb);
	gint doc_page = gtk_notebook_page_num(nb, child);
	return total_pages > (doc_page + 1);
}


static void on_close_documents_right_activate(GtkMenuItem *menuitem, GeanyDocument *doc)
{
	g_return_if_fail(has_tabs_on_right(doc));
	GtkNotebook *nb = notebook_find_for_doc(doc);
	if (!nb) return;
	GtkWidget *child = editor_find_notebook_child(doc);
	gint current_page = gtk_notebook_get_current_page(nb);
	gint doc_page = child ? gtk_notebook_page_num(nb, child) : -1;
	if (doc_page < 0) return;
	for (gint i = doc_page + 1; i < gtk_notebook_get_n_pages(nb); )
	{
		GtkWidget *page_widget = gtk_notebook_get_nth_page(nb, i);
		GeanyDocument *page_doc = (page_widget && GTK_IS_BOX(page_widget))
			? document_get_from_notebook_child(page_widget) : NULL;
		if (!page_doc || !document_close(page_doc))
			i++; /* only increment if tab wasn't closed */
	}
	/* keep the current tab to the original one unless it has been closed, in
	 * which case use the activated one */
	gtk_notebook_set_current_page(nb, MIN(current_page, doc_page));
}


/* --- Editor tab panel management callbacks --- */

static void on_editor_tab_move_to(GtkMenuItem *item, gpointer user_data)
{
	GeanyDocument *doc = g_object_get_data(G_OBJECT(item), "doc");
	GeanyPanel *target = (GeanyPanel *)user_data;
	if (!doc || !target) return;

	GtkNotebook *src_nb = notebook_find_for_doc(doc);
	if (!src_nb || src_nb == GTK_NOTEBOOK(target->notebook)) return;

	GtkWidget *child = editor_find_notebook_child(doc);
	if (!child) return;
	gint page_num = gtk_notebook_page_num(src_nb, child);
	if (page_num < 0) return;

	notebook_move_editor_tab(src_nb, page_num, GTK_NOTEBOOK(target->notebook), -1);
	ui_layout_mark_unsaved();
}

static void on_editor_tab_split(GtkMenuItem *item, gboolean horizontal, gboolean after)
{
	GeanyDocument *doc = g_object_get_data(G_OBJECT(item), "doc");
	if (!doc) return;

	GtkNotebook *nb = notebook_find_for_doc(doc);
	GeanyPanel *src_panel = nb ? ui_panel_find_by_notebook(nb) : NULL;
	if (!src_panel) return;

	GeanyPanel *new_panel = ui_panel_split(src_panel, horizontal, after);
	if (!new_panel) return;

	GtkWidget *child = editor_find_notebook_child(doc);
	if (!child) return;
	gint page_num = gtk_notebook_page_num(nb, child);
	if (page_num < 0) return;

	notebook_move_editor_tab(nb, page_num, GTK_NOTEBOOK(new_panel->notebook), -1);
	ui_layout_mark_unsaved();
}

static void on_editor_tab_split_up(GtkMenuItem *item, gpointer data)
{ on_editor_tab_split(item, FALSE, FALSE); }

static void on_editor_tab_split_down(GtkMenuItem *item, gpointer data)
{ on_editor_tab_split(item, FALSE, TRUE); }

static void on_editor_tab_split_left(GtkMenuItem *item, gpointer data)
{ on_editor_tab_split(item, TRUE, FALSE); }

static void on_editor_tab_split_right(GtkMenuItem *item, gpointer data)
{ on_editor_tab_split(item, TRUE, TRUE); }


static void on_editor_tab_open_view_in_panel(GtkMenuItem *item, gpointer user_data)
{
	GeanyDocument *doc = g_object_get_data(G_OBJECT(item), "doc");
	GeanyPanel *target = (GeanyPanel *)user_data;
	if (!doc || !target) return;

	/* Ensure the target notebook is registered so set-focus-child fires */
	notebook_register_editor_notebook(GTK_NOTEBOOK(target->notebook));

	editor_open_secondary_view(doc, GTK_NOTEBOOK(target->notebook));
}


static void show_tab_bar_popup_menu(GdkEventButton *event, GeanyDocument *doc)
{
	GtkWidget *menu_item;
	static GtkWidget *menu = NULL;

	if (menu == NULL)
		menu = gtk_menu_new();

	/* clear the old menu items */
	gtk_container_foreach(GTK_CONTAINER(menu), (GtkCallback) (void(*)(void)) gtk_widget_destroy, NULL);

	/* Show only documents in the same panel as the right-clicked tab */
	GtkNotebook *ctx_nb = doc ? notebook_find_for_doc(doc) : notebook_get_focused_editor();
	if (ctx_nb)
	{
		GeanyDocument *active = document_get_current();
		gint current_page_num = gtk_notebook_get_current_page(ctx_nb);
		GtkWidget *current_page = gtk_notebook_get_nth_page(ctx_nb, current_page_num);
		gint n = gtk_notebook_get_n_pages(ctx_nb);
		for (gint i = 0; i < n; i++)
		{
			GtkWidget *page = gtk_notebook_get_nth_page(ctx_nb, i);
			if (!page) continue;

			gchar *label_text = ui_tab_get_label_text(ctx_nb, page);
			if (!label_text) continue;

			GtkWidget *menu_item = gtk_menu_item_new_with_label(label_text);
			g_free(label_text);

			/* For primary editor tabs use document-aware activation; others just switch page */
			GeanyDocument *d = g_object_get_data(G_OBJECT(page), "geany_document");
			gboolean is_secondary = g_object_get_data(G_OBJECT(page), "geany_secondary_view") != NULL;
			if (d && !is_secondary)
			{
				g_signal_connect(menu_item, "activate",
				                 G_CALLBACK(tab_bar_menu_activate_cb), d);
				if (d == active)
					gtk_widget_set_sensitive(menu_item, FALSE);
			}
			else
			{
				g_signal_connect(menu_item, "activate",
				                 G_CALLBACK(tab_bar_menu_switch_page_cb), page);
				if (page == current_page)
					gtk_widget_set_sensitive(menu_item, FALSE);
			}

			gtk_widget_show(menu_item);
			gtk_container_add(GTK_CONTAINER(menu), menu_item);
		}
	}

	menu_item = gtk_separator_menu_item_new();
	gtk_widget_show(menu_item);
	gtk_container_add(GTK_CONTAINER(menu), menu_item);

	menu_item = ui_image_menu_item_new(GTK_STOCK_OPEN, _("Open in New _Window"));
	gtk_widget_show(menu_item);
	gtk_container_add(GTK_CONTAINER(menu), menu_item);
	g_signal_connect(menu_item, "activate",
		G_CALLBACK(on_open_in_new_window_activate), doc);
	/* disable if not on disk */
	if (doc == NULL || !doc->real_path)
		gtk_widget_set_sensitive(menu_item, FALSE);

	/* Panel management: Move To and Split (only when right-clicked on a tab) */
	if (doc != NULL)
	{
		menu_item = gtk_separator_menu_item_new();
		gtk_widget_show(menu_item);
		gtk_container_add(GTK_CONTAINER(menu), menu_item);

		/* Move To submenu */
		GtkWidget *move_menu = gtk_menu_new();
		menu_item = gtk_menu_item_new_with_label(_("Move To"));
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(menu_item), move_menu);
		gtk_widget_show(menu_item);
		gtk_container_add(GTK_CONTAINER(menu), menu_item);

		GtkNotebook *doc_nb = notebook_find_for_doc(doc);
		gboolean has_targets = FALSE;
		for (GList *l = all_panels; l; l = l->next)
		{
			GeanyPanel *p = (GeanyPanel *)l->data;
			GtkWidget *sub = gtk_menu_item_new_with_label(p->name ? p->name : _("Unnamed"));
			g_object_set_data(G_OBJECT(sub), "doc", doc);
			g_signal_connect(sub, "activate", G_CALLBACK(on_editor_tab_move_to), p);
			/* Disable the current panel */
			if (doc_nb && GTK_NOTEBOOK(p->notebook) == doc_nb)
				gtk_widget_set_sensitive(sub, FALSE);
			gtk_widget_show(sub);
			gtk_container_add(GTK_CONTAINER(move_menu), sub);
			has_targets = TRUE;
		}
		if (!has_targets)
		{
			GtkWidget *sub = gtk_menu_item_new_with_label(_("(no panels available)"));
			gtk_widget_set_sensitive(sub, FALSE);
			gtk_widget_show(sub);
			gtk_container_add(GTK_CONTAINER(move_menu), sub);
		}

		/* "Open in Panel" submenu — opens a secondary view (same Scintilla buffer) */
		GtkWidget *view_menu = gtk_menu_new();
		menu_item = gtk_menu_item_new_with_label(_("Open in Panel"));
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(menu_item), view_menu);
		gtk_widget_show(menu_item);
		gtk_container_add(GTK_CONTAINER(menu), menu_item);

		gboolean has_view_targets = FALSE;
		GtkNotebook *doc_nb_view = notebook_find_for_doc(doc);
		for (GList *l = all_panels; l; l = l->next)
		{
			GeanyPanel *p = (GeanyPanel *)l->data;
			GtkWidget *sub = gtk_menu_item_new_with_label(p->name ? p->name : _("Unnamed"));
			g_object_set_data(G_OBJECT(sub), "doc", doc);
			g_signal_connect(sub, "activate", G_CALLBACK(on_editor_tab_open_view_in_panel), p);
			/* Disable the panel where the doc currently lives */
			if (doc_nb_view && GTK_NOTEBOOK(p->notebook) == doc_nb_view)
				gtk_widget_set_sensitive(sub, FALSE);
			gtk_widget_show(sub);
			gtk_container_add(GTK_CONTAINER(view_menu), sub);
			has_view_targets = TRUE;
		}
		if (!has_view_targets)
		{
			GtkWidget *sub = gtk_menu_item_new_with_label(_("(no panels available)"));
			gtk_widget_set_sensitive(sub, FALSE);
			gtk_widget_show(sub);
			gtk_container_add(GTK_CONTAINER(view_menu), sub);
		}

		/* Split items */
		const struct { const gchar *label; GCallback cb; } splits[] = {
			{ N_("Split Up"),    G_CALLBACK(on_editor_tab_split_up)    },
			{ N_("Split Down"),  G_CALLBACK(on_editor_tab_split_down)  },
			{ N_("Split Left"),  G_CALLBACK(on_editor_tab_split_left)  },
			{ N_("Split Right"), G_CALLBACK(on_editor_tab_split_right) },
		};
		for (gsize i = 0; i < G_N_ELEMENTS(splits); i++)
		{
			menu_item = gtk_menu_item_new_with_label(_(splits[i].label));
			g_object_set_data(G_OBJECT(menu_item), "doc", doc);
			g_signal_connect(menu_item, "activate", splits[i].cb, NULL);
			gtk_widget_show(menu_item);
			gtk_container_add(GTK_CONTAINER(menu), menu_item);
		}
	}

	/* Panel submenu (Rename / Close) — shown for mutable user-created panels only */
	if (ctx_nb)
	{
		GeanyPanel *ctx_panel = ui_panel_find_by_notebook(ctx_nb);
		ui_panel_append_panel_submenu(menu, ctx_panel);
	}

	menu_item = gtk_separator_menu_item_new();
	gtk_widget_show(menu_item);
	gtk_container_add(GTK_CONTAINER(menu), menu_item);

	menu_item = gtk_image_menu_item_new_from_stock(GTK_STOCK_CLOSE, NULL);
	gtk_widget_show(menu_item);
	gtk_container_add(GTK_CONTAINER(menu), menu_item);
	g_signal_connect(menu_item, "activate", G_CALLBACK(notebook_tab_close_clicked_cb), doc);
	gtk_widget_set_sensitive(GTK_WIDGET(menu_item), (doc != NULL));

	menu_item = ui_image_menu_item_new(GTK_STOCK_CLOSE, _("Close Ot_her Documents"));
	gtk_widget_show(menu_item);
	gtk_container_add(GTK_CONTAINER(menu), menu_item);
	g_signal_connect(menu_item, "activate", G_CALLBACK(on_close_other_documents1_activate), doc);
	gtk_widget_set_sensitive(GTK_WIDGET(menu_item), (doc != NULL));

	menu_item = ui_image_menu_item_new(GTK_STOCK_CLOSE, _("Close Documents to the _Right"));
	gtk_widget_show(menu_item);
	gtk_container_add(GTK_CONTAINER(menu), menu_item);
	g_signal_connect(menu_item, "activate", G_CALLBACK(on_close_documents_right_activate), doc);
	gtk_widget_set_sensitive(GTK_WIDGET(menu_item), doc != NULL && has_tabs_on_right(doc));

	menu_item = ui_image_menu_item_new(GTK_STOCK_CLOSE, _("C_lose All"));
	gtk_widget_show(menu_item);
	gtk_container_add(GTK_CONTAINER(menu), menu_item);
	g_signal_connect(menu_item, "activate", G_CALLBACK(on_close_all1_activate), NULL);

	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *) event);
}


static gboolean notebook_tab_bar_click_cb(GtkWidget *widget, GdkEventButton *event,
										  gpointer user_data)
{
	if (event->type == GDK_2BUTTON_PRESS)
	{
		GtkNotebook *notebook = GTK_NOTEBOOK(widget);
		GtkWidget *event_widget = gtk_get_event_widget((GdkEvent *) event);
		GtkWidget *child = gtk_notebook_get_nth_page(notebook, gtk_notebook_get_current_page(notebook));

		/* ignore events from the content of the page (impl. stolen from GTK2 tab scrolling)
		 * TODO: we should also ignore notebook's action widgets, but that's more work and
		 * we don't have any of them yet anyway -- and GTK 2.16 don't have those actions. */
		if (event_widget == NULL || event_widget == child || gtk_widget_is_ancestor(event_widget, child))
			return FALSE;

		if (is_position_on_tab_bar(notebook, event))
		{
			document_new_file(NULL, NULL, NULL);
			return TRUE;
		}
	}
	/* right-click is also handled here if it happened on the notebook tab bar but not
	 * on a tab directly */
	else if (event->button == 3)
	{
		show_tab_bar_popup_menu(event, NULL);
		return TRUE;
	}
	return FALSE;
}


static gboolean notebook_tab_bar_scroll_cb(GtkWidget *widget, GdkEventScroll *event)
{
	GtkNotebook *notebook = GTK_NOTEBOOK(widget);
	GtkWidget *child;

	child = gtk_notebook_get_nth_page(notebook, gtk_notebook_get_current_page(notebook));
	if (child == NULL)
		return FALSE;

	switch (event->direction)
	{
		case GDK_SCROLL_RIGHT:
		case GDK_SCROLL_DOWN:
			gtk_notebook_next_page(notebook);
			break;
		case GDK_SCROLL_LEFT:
		case GDK_SCROLL_UP:
			gtk_notebook_prev_page(notebook);
			break;
		default:
			break;
	}

	return TRUE;
}


void notebook_register_editor_notebook(GtkNotebook *nb)
{
	if (!nb || g_list_find(editor_notebooks, nb)) return;
	editor_notebooks = g_list_append(editor_notebooks, nb);
	g_signal_connect(nb, "switch-page", G_CALLBACK(on_notebook_switch_page), NULL);
	/* switch-page-after: drives UI updates (symbols, statusbar, title) on tab switch */
	callbacks_connect_editor_notebook(nb);
	/* set-focus-child: drives UI updates when clicking in editor text area (no tab switch) */
	g_signal_connect(nb, "set-focus-child",
	                 G_CALLBACK(on_editor_notebook_set_focus_child), NULL);
}


void notebook_unregister_editor_notebook(GtkNotebook *nb)
{
	if (!nb) return;
	editor_notebooks = g_list_remove(editor_notebooks, nb);
	g_signal_handlers_disconnect_by_func(nb, on_notebook_switch_page, NULL);
	callbacks_disconnect_editor_notebook(nb);
	g_signal_handlers_disconnect_by_func(nb, on_editor_notebook_set_focus_child, NULL);
	if (focused_editor_nb == nb)
		focused_editor_nb = editor_notebooks ? GTK_NOTEBOOK(editor_notebooks->data) : NULL;
}


void notebook_init(void)
{
	g_signal_connect_after(main_widgets.notebook, "button-press-event",
		G_CALLBACK(notebook_tab_bar_click_cb), NULL);

	g_signal_connect(main_widgets.notebook, "drag-data-received",
		G_CALLBACK(on_window_drag_data_received), NULL);

	mru_docs = g_queue_new();
	g_signal_connect(geany_object, "document-close",
		G_CALLBACK(on_document_close), NULL);

	gtk_widget_add_events(main_widgets.notebook, GDK_SCROLL_MASK);
	g_signal_connect(main_widgets.notebook, "scroll-event", G_CALLBACK(notebook_tab_bar_scroll_cb), NULL);

	/* in case the switch dialog misses an event while drawing the dialog */
	g_signal_connect(main_widgets.window, "key-release-event", G_CALLBACK(on_key_release_event), NULL);

	/* Register the primary editor notebook and its switch-page signal */
	notebook_register_editor_notebook(GTK_NOTEBOOK(main_widgets.notebook));
	focused_editor_nb = GTK_NOTEBOOK(main_widgets.notebook);

	setup_tab_dnd();
}


void notebook_free(void)
{
	g_queue_free(mru_docs);
}


static void setup_tab_dnd(void)
{
	GtkWidget *notebook = main_widgets.notebook;

	g_signal_connect(notebook, "page-reordered", G_CALLBACK(notebook_page_reordered_cb), NULL);
}


static void
notebook_page_reordered_cb(GtkNotebook *notebook, GtkWidget *child, guint page_num,
	gpointer user_data)
{
	/* Not necessary to update open files treeview if it's sorted.
	 * Note: if enabled, it's best to move the item instead of recreating all items. */
	/*sidebar_openfiles_update_all();*/
}


/* call this after the number of tabs in any editor notebook changes. */
static void tab_count_changed(void)
{
	switch (notebook_get_total_editor_pages())
	{
		case 0:
		/* Enables DnD for dropping files into the empty notebook widget */
		gtk_drag_dest_set(main_widgets.notebook, GTK_DEST_DEFAULT_ALL,
			files_drop_targets,	G_N_ELEMENTS(files_drop_targets),
			GDK_ACTION_COPY | GDK_ACTION_MOVE | GDK_ACTION_LINK | GDK_ACTION_ASK);
		break;

		case 1:
		/* Disables DnD for dropping files into the notebook widget and enables the DnD for moving file
		 * tabs. Files can still be dropped into the notebook widget because it will be handled by the
		 * active Scintilla Widget (only dropping to the tab bar is not possible but it should be ok) */
		gtk_drag_dest_set(main_widgets.notebook, GTK_DEST_DEFAULT_MOTION | GTK_DEST_DEFAULT_DROP,
			drag_targets, G_N_ELEMENTS(drag_targets), GDK_ACTION_MOVE);
		break;
	}
}


static gboolean notebook_tab_click(GtkWidget *widget, GdkEventButton *event, gpointer data)
{
	guint state;
	GeanyDocument *doc = (GeanyDocument *) data;

	/* toggle additional widgets on double click */
	if (event->type == GDK_2BUTTON_PRESS)
	{
		if (interface_prefs.notebook_double_click_hides_widgets)
			on_menu_toggle_all_additional_widgets1_activate(NULL, NULL);

		return TRUE; /* stop other handlers like notebook_tab_bar_click_cb() */
	}
	/* close tab on middle click */
	if (event->button == 2)
	{
		document_close(doc);
		return TRUE; /* stop other handlers like notebook_tab_bar_click_cb() */
	}
	/* switch last used tab on ctrl-click */
	state = keybindings_get_modifiers(event->state);
	if (event->button == 1 && state == GEANY_PRIMARY_MOD_MASK)
	{
		keybindings_send_command(GEANY_KEY_GROUP_NOTEBOOK,
			GEANY_KEYS_NOTEBOOK_SWITCHTABLASTUSED);
		return TRUE;
	}
	/* right-click is first handled here if it happened on a notebook tab */
	if (event->button == 3)
	{
		show_tab_bar_popup_menu(event, doc);
		return TRUE;
	}

	return FALSE;
}


static void notebook_tab_close_button_style_set(GtkWidget *btn, GtkRcStyle *prev_style,
												gpointer data)
{
	gint w, h;

	gtk_icon_size_lookup_for_settings(gtk_widget_get_settings(btn), GTK_ICON_SIZE_MENU, &w, &h);
	gtk_widget_set_size_request(btn, w + 2, h + 2);
}


/* Returns page number of notebook page, or -1 on error
 *
 * Note: the widget added to the notebook is *not* shown by this function, so you have to call
 * something like `gtk_widget_show(document_get_notebook_child(doc))` when finished setting up the
 * document.  This is necessary because when the notebook tab is added, the document isn't ready
 * yet, and we  need the notebook to emit ::switch-page after it actually is.  Actually this
 * doesn't prevent the signal to me emitted straight when we insert the page (this looks like a
 * GTK bug), but it emits it again when showing the child, and it's all we need. */
gint notebook_new_tab(GeanyDocument *this)
{
	GtkWidget *hbox, *ebox, *vbox;
	gint tabnum;
	GtkWidget *page;
	gint cur_page;

	g_return_val_if_fail(this != NULL, -1);

	/* page is packed into a vbox so we can stack infobars above it */
	vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	page = GTK_WIDGET(this->editor->sci);
	gtk_box_pack_start(GTK_BOX(vbox), page, TRUE, TRUE, 0);

	this->priv->tab_label = gtk_label_new(NULL);

	/* get button press events for the tab label and the space between it and
	 * the close button, if any */
	ebox = gtk_event_box_new();
	gtk_widget_set_has_window(ebox, FALSE);
	g_signal_connect(ebox, "button-press-event", G_CALLBACK(notebook_tab_click), this);
	/* focus the current document after clicking on a tab */
	g_signal_connect_after(ebox, "button-release-event",
		G_CALLBACK(focus_sci), NULL);

    /* switch tab by scrolling - GTK2 behaviour for GTK3 */
	gtk_widget_add_events(GTK_WIDGET(ebox), GDK_SCROLL_MASK);
	gtk_widget_add_events(GTK_WIDGET(this->priv->tab_label), GDK_SCROLL_MASK);

	hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	gtk_box_pack_start(GTK_BOX(hbox), this->priv->tab_label, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(ebox), hbox);

	if (file_prefs.show_tab_cross)
	{
		GtkWidget *image, *btn, *align;

		btn = gtk_button_new();
		gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
		gtk_button_set_focus_on_click(GTK_BUTTON(btn), FALSE);
		gtk_widget_set_name(btn, "geany-close-tab-button");

		image = gtk_image_new_from_stock(GTK_STOCK_CLOSE, GTK_ICON_SIZE_MENU);
		gtk_container_add(GTK_CONTAINER(btn), image);

		align = gtk_alignment_new(1.0, 0.5, 0.0, 0.0);
		gtk_container_add(GTK_CONTAINER(align), btn);
		gtk_box_pack_start(GTK_BOX(hbox), align, TRUE, TRUE, 0);

		g_signal_connect(btn, "clicked", G_CALLBACK(notebook_tab_close_clicked_cb), this);
		/* button overrides event box, so make middle click on button also close tab */
		g_signal_connect(btn, "button-press-event", G_CALLBACK(notebook_tab_click), this);
		/* handle style modification to keep button small as possible even when theme change */
		g_signal_connect(btn, "style-set", G_CALLBACK(notebook_tab_close_button_style_set), NULL);
	}

	gtk_widget_show_all(ebox);

	document_update_tab_label(this);

	/* Open new tabs in the currently focused editor notebook */
	GtkNotebook *target_nb = notebook_get_focused_editor();

	if (main_status.opening_session_files)
		cur_page = -1; /* last page */
	else if (file_prefs.tab_order_beside)
	{
		cur_page = gtk_notebook_get_current_page(target_nb);
		if (file_prefs.tab_order_ltr)
			cur_page++;
	}
	else if (file_prefs.tab_order_ltr)
		cur_page = -1; /* last page */
	else
		cur_page = 0;

	/* used by document_get_from_notebook_child() */
	g_object_set_data(G_OBJECT(vbox), "geany_document", this);
	tabnum = gtk_notebook_insert_page_menu(target_nb, vbox, ebox, NULL, cur_page);

	tab_count_changed();

	/* enable tab DnD */
	gtk_notebook_set_tab_reorderable(target_nb, vbox, TRUE);
	gtk_notebook_set_tab_detachable(target_nb, vbox, TRUE);

	return tabnum;
}


static void
notebook_tab_close_clicked_cb(GtkButton *button, gpointer data)
{
	GeanyDocument *doc = (GeanyDocument *) data;

	document_close(doc);
}


/* Always use this instead of gtk_notebook_remove_page(). */
void notebook_remove_page(gint page_num)
{
	gint page = gtk_notebook_get_current_page(GTK_NOTEBOOK(main_widgets.notebook));

	if (page_num == page)
	{
		if (file_prefs.tab_order_ltr)
			page += 1;
		else if (page > 0) /* never go negative, it would select the last page */
			page -= 1;

		if (file_prefs.tab_close_switch_to_mru)
		{
			GeanyDocument *last_doc;

			last_doc = g_queue_peek_nth(mru_docs, 0);
			if (DOC_VALID(last_doc))
				page = document_get_notebook_page(last_doc);
		}

		gtk_notebook_set_current_page(GTK_NOTEBOOK(main_widgets.notebook), page);
	}

	/* now remove the page (so we don't temporarily switch to the previous page) */
	gtk_notebook_remove_page(GTK_NOTEBOOK(main_widgets.notebook), page_num);

	tab_count_changed();
}


static void
on_window_drag_data_received(GtkWidget *widget, GdkDragContext *drag_context,
		gint x, gint y, GtkSelectionData *data, guint target_type,
		guint event_time, gpointer user_data)
{
	gboolean success = FALSE;
	gint length = gtk_selection_data_get_length(data);

	if (length > 0 && gtk_selection_data_get_format(data) == 8)
	{
		document_open_file_list((const gchar *)gtk_selection_data_get_data(data), length);

		success = TRUE;
	}
	gtk_drag_finish(drag_context, success, FALSE, event_time);
}
