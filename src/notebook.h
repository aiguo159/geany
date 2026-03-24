/*
 *      notebook.h - this file is part of Geany, a fast and lightweight IDE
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

#ifndef GEANY_NOTEBOOK_H
#define GEANY_NOTEBOOK_H 1

#include "document.h"

#include <glib.h>
#include <gtk/gtk.h>

G_BEGIN_DECLS

void notebook_init(void);

void notebook_free(void);

/* Returns page number of notebook page, or -1 on error */
gint notebook_new_tab(GeanyDocument *doc);

/* Always use this instead of gtk_notebook_remove_page(). */
void notebook_remove_page(gint page_num);

/* Remove a page from any editor notebook (not necessarily the primary one). */
void notebook_remove_page_in(GtkNotebook *nb, gint page_num);

/* Switch notebook to the last used tab. Can be called repeatedly to get to the
 * previous tabs. */
void notebook_switch_tablastused(void);

/* Returns TRUE when MRU tab switch is in progress (i.e. not at the final
 * document yet). */
gboolean notebook_switch_in_progress(void);


#ifdef GEANY_PRIVATE

/* Multi-panel editor notebook support */

/* Register/unregister an editor notebook (called when panels are created/destroyed). */
void notebook_register_editor_notebook(GtkNotebook *nb);
void notebook_unregister_editor_notebook(GtkNotebook *nb);

/* Returns the currently focused editor notebook (never NULL). */
GtkNotebook *notebook_get_focused_editor(void);

/* Returns the last document that was active in any editor panel.
 * Falls back to document_get_current() if no tracking has occurred yet.
 * Use this for non-editor widgets that need the most recently focused editor doc. */
GeanyDocument *notebook_get_last_active_document(void);

/* Find the editor notebook that contains doc; returns NULL if not found. */
GtkNotebook *notebook_find_for_doc(GeanyDocument *doc);

/* Total page count across all editor notebooks. */
gint notebook_get_total_editor_pages(void);

/* Move an editor tab from src notebook (at page_num) to dst notebook (at pos, -1 = end). */
void notebook_move_editor_tab(GtkNotebook *src, gint page_num, GtkNotebook *dst, gint pos);

/* Returns TRUE if any page in nb contains a GeanyDocument. */
gboolean notebook_has_editor_tabs(GtkNotebook *nb);

/* Move doc's tab to the panel named panel_name (no-op if panel not found). */
void notebook_move_doc_to_panel(GeanyDocument *doc, const gchar *panel_name);

#endif /* GEANY_PRIVATE */

G_END_DECLS

#endif /* GEANY_NOTEBOOK_H */
