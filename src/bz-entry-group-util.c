/* bz-entry-group-util.c
 *
 * Copyright 2025 Adam Masciola, Alexander Vanhee
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <adwaita.h>
#include <glib/gi18n.h>

#include "bz-entry-group-util.h"
#include "error.h"
#include "env.h"
#include "io.h"

BzEntry *
bz_entry_group_find_entry (BzEntryGroup *group,
                           gboolean (*test) (BzEntry *entry),
                           GtkWidget *window,
                           GError   **error)
{
  g_autoptr (GListModel) model     = NULL;
  guint n_items                    = 0;
  g_autoptr (GPtrArray) candidates = NULL;

  g_return_val_if_fail (BZ_IS_ENTRY_GROUP (group), NULL);

  model = dex_await_object (bz_entry_group_dup_all_into_store (group), error);
  if (model == NULL)
    return NULL;
  n_items = g_list_model_get_n_items (model);

  candidates = g_ptr_array_new_with_free_func (g_object_unref);
  for (guint i = 0; i < n_items; i++)
    {
      g_autoptr (BzEntry) entry = NULL;

      entry = g_list_model_get_item (model, i);

      if (bz_entry_is_installed (entry) &&
          (test == NULL || test (entry)))
        g_ptr_array_add (candidates, g_steal_pointer (&entry));
    }

  if (candidates->len == 0)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_UNKNOWN,
                   "BUG: No entry candidates satisfied this test condition");
      return NULL;
    }
  else if (candidates->len == 1)
    return g_ptr_array_steal_index_fast (candidates, 0);
  else if (window != NULL)
    {
      AdwDialog       *alert    = NULL;
      g_autofree char *response = NULL;

      alert = adw_alert_dialog_new (NULL, NULL);
      adw_alert_dialog_set_prefer_wide_layout (ADW_ALERT_DIALOG (alert), TRUE);
      adw_alert_dialog_format_heading (
          ADW_ALERT_DIALOG (alert),
          _ ("Choose an Installation"));
      adw_alert_dialog_format_body (
          ADW_ALERT_DIALOG (alert),
          _ ("You have multiple versions of this app installed. Which "
             "one would you like to proceed with?"));
      adw_alert_dialog_add_responses (
          ADW_ALERT_DIALOG (alert),
          "cancel", _ ("Cancel"),
          NULL);
      adw_alert_dialog_set_close_response (ADW_ALERT_DIALOG (alert), "cancel");
      adw_alert_dialog_set_response_appearance (
          ADW_ALERT_DIALOG (alert), "cancel", ADW_RESPONSE_DESTRUCTIVE);

      for (guint i = 0; i < candidates->len; i++)
        {
          BzEntry    *entry     = NULL;
          const char *unique_id = NULL;

          entry     = g_ptr_array_index (candidates, i);
          unique_id = bz_entry_get_unique_id (entry);

          adw_alert_dialog_add_responses (
              ADW_ALERT_DIALOG (alert),
              unique_id, unique_id,
              NULL);
          if (i == 0)
            adw_alert_dialog_set_default_response (ADW_ALERT_DIALOG (alert), unique_id);
        }

      adw_dialog_present (alert, GTK_WIDGET (window));
      response = dex_await_string (
          bz_make_alert_dialog_future (ADW_ALERT_DIALOG (alert)),
          NULL);

      if (response != NULL)
        {
          for (guint i = 0; i < candidates->len; i++)
            {
              BzEntry    *entry     = NULL;
              const char *unique_id = NULL;

              entry     = g_ptr_array_index (candidates, i);
              unique_id = bz_entry_get_unique_id (entry);

              if (g_strcmp0 (unique_id, response) == 0)
                return g_object_ref (entry);
            }
        }
    }

  return NULL;
}

typedef struct
{
  GtkWidget    *widget;
  BzEntryGroup *group;
  char         *app_id;
} RemoveUserDataData;

static void
remove_user_data_data_free (RemoveUserDataData *data)
{
  g_clear_object (&data->widget);
  g_clear_object (&data->group);
  g_clear_pointer (&data->app_id, g_free);
  g_free (data);
}

static DexFuture *
remove_user_data_fiber (RemoveUserDataData *data)
{
  g_autoptr (GError) trash_error  = NULL;
  g_autoptr (GError) delete_error = NULL;
  g_autofree char *path           = NULL;
  g_autofree char *reason         = NULL;
  g_autofree char *response       = NULL;
  GtkWidget       *window         = NULL;
  AdwDialog       *alert          = NULL;

  if (dex_await (data->group != NULL
                     ? bz_entry_group_reap_user_data (data->group)
                     : bz_reap_user_data_dex (data->app_id),
                 &trash_error))
    return dex_future_new_true ();

  path = bz_dup_user_data_path (data->app_id);
  g_warning ("failed to move '%s' to the trash: %s", path, trash_error->message);

  if (data->widget != NULL)
    window = GTK_WIDGET (gtk_widget_get_root (data->widget));
  if (window == NULL)
    window = GTK_WIDGET (gtk_application_get_active_window (
        GTK_APPLICATION (g_application_get_default ())));
  if (window == NULL)
    return dex_future_new_false ();

  /* The Trash portal answers only "failed", never why (it logs the reason
   * at debug level), so GLib's message is all we get. Say what usually
   * causes it. */
  if (g_error_matches (trash_error, G_IO_ERROR, G_IO_ERROR_FAILED) &&
      strstr (trash_error->message, "Trash portal failed") != NULL)
    reason = g_strdup_printf (
        "%s\n\n%s", trash_error->message,
        _ ("The Trash portal doesn't say why. A common cause is a Trash "
           "folder that other users can read: ~/.local/share/Trash, and its "
           "files and info folders, must be private (chmod 700)."));
  else
    reason = g_strdup (trash_error->message);

  alert = adw_alert_dialog_new (NULL, NULL);
  adw_alert_dialog_set_prefer_wide_layout (ADW_ALERT_DIALOG (alert), TRUE);
  adw_alert_dialog_format_heading (
      ADW_ALERT_DIALOG (alert), _ ("Couldn't Move Data to the Trash"));
  adw_alert_dialog_format_body (
      ADW_ALERT_DIALOG (alert),
      _ ("The data of %s, in %s, couldn't be moved to the Trash:\n\n%s\n\n"
         "You can delete it permanently instead. It can't be recovered "
         "afterwards."),
      data->app_id, path, reason);
  adw_alert_dialog_add_responses (
      ADW_ALERT_DIALOG (alert),
      "keep", _ ("Keep Data"),
      "delete", _ ("Delete Permanently"),
      NULL);
  adw_alert_dialog_set_response_appearance (
      ADW_ALERT_DIALOG (alert), "delete", ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response (ADW_ALERT_DIALOG (alert), "keep");
  adw_alert_dialog_set_close_response (ADW_ALERT_DIALOG (alert), "keep");

  adw_dialog_present (alert, window);
  response = dex_await_string (
      bz_make_alert_dialog_future (ADW_ALERT_DIALOG (alert)), NULL);
  if (g_strcmp0 (response, "delete") != 0)
    return dex_future_new_false ();

  if (!dex_await (data->group != NULL
                      ? bz_entry_group_delete_user_data (data->group)
                      : bz_delete_user_data_dex (data->app_id),
                  &delete_error))
    {
      bz_show_error_for_widget (window, _ ("Failed to Remove User Data"),
                                delete_error->message);
      return dex_future_new_false ();
    }

  return dex_future_new_true ();
}

/* Removes an app's data: moves it to the Trash, or, if that fails, shows why
 * and offers to delete it permanently. Shows its own dialogs; resolves TRUE
 * if the data is gone, FALSE if it's kept. widget (for the dialog's window)
 * and group may be NULL; app_id may be NULL if group isn't. */
DexFuture *
bz_remove_user_data_interactive (GtkWidget    *widget,
                                 BzEntryGroup *group,
                                 const char   *app_id)
{
  RemoveUserDataData *data = NULL;

  dex_return_error_if_fail (group != NULL || app_id != NULL);

  data         = g_new0 (RemoveUserDataData, 1);
  data->widget = widget != NULL ? g_object_ref (widget) : NULL;
  data->group  = group != NULL ? g_object_ref (group) : NULL;
  data->app_id = g_strdup (app_id != NULL ? app_id : bz_entry_group_get_id (group));

  return dex_scheduler_spawn (
      dex_scheduler_get_default (),
      bz_get_dex_stack_size (),
      (DexFiberFunc) remove_user_data_fiber,
      data, (GDestroyNotify) remove_user_data_data_free);
}
