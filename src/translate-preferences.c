/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Translate Preferences dialog implementation */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <glib/gi18n-lib.h>
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>

#include "translate-preferences.h"
#include "translate-utils.h"

#include <json-glib/json-glib.h>

typedef struct {
    const char *code;
    const char *name;
} Lang;

static const Lang k_langs[] = {
    {"en", N_("English")}, {"es", N_("Spanish")}, {"fr", N_("French")},
    {"de", N_("German")}, {"it", N_("Italian")}, {"pt", N_("Portuguese")},
    {"nl", N_("Dutch")}, {"sv", N_("Swedish")}, {"da", N_("Danish")},
    {"no", N_("Norwegian")}, {"fi", N_("Finnish")}, {"pl", N_("Polish")},
    {"ru", N_("Russian")}, {"uk", N_("Ukrainian")}, {"cs", N_("Czech")},
    {"sk", N_("Slovak")}, {"hu", N_("Hungarian")}, {"ro", N_("Romanian")},
    {"bg", N_("Bulgarian")}, {"el", N_("Greek")}, {"tr", N_("Turkish")},
    {"ar", N_("Arabic")}, {"he", N_("Hebrew")}, {"hi", N_("Hindi")},
    {"ja", N_("Japanese")}, {"ko", N_("Korean")}, {"zh", N_("Chinese")},
};

/* ============================================================================
 * Shortcut capture button
 * ============================================================================ */

typedef struct {
    gchar    *accel;         /* current accelerator string, owned */
    gboolean  capturing;
    gulong    key_handler_id;
    GtkWidget *dialog;
} ShortcutButtonData;

static void
shortcut_button_data_free (gpointer ptr)
{
    ShortcutButtonData *data = ptr;
    g_free (data->accel);
    g_free (data);
}

static gboolean
shortcut_key_press_cb (GtkWidget   *widget,
                       GdkEventKey *event,
                       gpointer     user_data)
{
    GtkButton *button = GTK_BUTTON (user_data);
    ShortcutButtonData *data = g_object_get_data (G_OBJECT (button), "shortcut-data");

    if (!data || !data->capturing)
        return FALSE;

    /* Ignore standalone modifier key presses */
    if (event->is_modifier)
        return TRUE;

    data->capturing = FALSE;
    g_signal_handler_disconnect (data->dialog, data->key_handler_id);
    data->key_handler_id = 0;

    if (event->keyval == GDK_KEY_Escape) {
        /* Restore previous label */
        guint kval = 0;
        GdkModifierType mods = 0;
        if (data->accel && *data->accel)
            gtk_accelerator_parse (data->accel, &kval, &mods);
        gchar *label = kval ? gtk_accelerator_get_label (kval, mods)
                            : g_strdup (data->accel && *data->accel ? data->accel : _("(none)"));
        gtk_button_set_label (button, label);
        g_free (label);
    } else {
        GdkModifierType mods = event->state & gtk_accelerator_get_default_mod_mask ();
        g_free (data->accel);
        data->accel = gtk_accelerator_name (event->keyval, mods);
        gchar *label = gtk_accelerator_get_label (event->keyval, mods);
        gtk_button_set_label (button, label);
        g_free (label);
    }

    return TRUE;
}

static void
shortcut_button_clicked_cb (GtkButton *button,
                             gpointer   user_data)
{
    ShortcutButtonData *data = g_object_get_data (G_OBJECT (button), "shortcut-data");

    if (!data || data->capturing)
        return;

    data->capturing = TRUE;
    gtk_button_set_label (button, _("Press shortcut\xe2\x80\xa6"));
    data->key_handler_id = g_signal_connect (data->dialog, "key-press-event",
                                              G_CALLBACK (shortcut_key_press_cb), button);
}

static GtkWidget *
create_shortcut_button (const gchar *accel,
                         GtkWidget   *dialog)
{
    ShortcutButtonData *data = g_new0 (ShortcutButtonData, 1);
    data->accel = g_strdup (accel ? accel : "");
    data->capturing = FALSE;
    data->key_handler_id = 0;
    data->dialog = dialog;

    guint kval = 0;
    GdkModifierType mods = 0;
    if (accel && *accel)
        gtk_accelerator_parse (accel, &kval, &mods);
    gchar *label = kval ? gtk_accelerator_get_label (kval, mods)
                        : g_strdup (accel && *accel ? accel : _("(none)"));
    GtkWidget *button = gtk_button_new_with_label (label);
    g_free (label);

    g_object_set_data_full (G_OBJECT (button), "shortcut-data", data,
                            shortcut_button_data_free);
    g_signal_connect (button, "clicked", G_CALLBACK (shortcut_button_clicked_cb), NULL);

    return button;
}

/* ============================================================================
 * Remote provider section (LLMs + DeepL)
 * ============================================================================ */

typedef struct {
    GSettings   *settings;
    GtkWidget   *provider_combo;
    GtkWidget   *argos_widgets[3];
    GtkWidget   *remote_grid;
    GtkWidget   *key_entry;
    GtkWidget   *key_hint;
    GtkWidget   *url_label;
    GtkWidget   *url_entry;
    GtkWidget   *model_label;
    GtkWidget   *model_box;
    GtkWidget   *model_combo;
    GtkWidget   *model_status;
    GtkWidget   *prompt_label;
    GtkWidget   *prompt_box;
    GtkTextBuffer *prompt_buffer;
    gchar       *current;        /* provider shown in the remote section */
    GHashTable  *keys_loaded;    /* provider -> key as found in the keyring */
    GHashTable  *keys_edit;      /* provider -> key as typed */
    GHashTable  *models;         /* provider -> model as typed */
    guint        models_generation;
    GCancellable *cancellable;
} PrefsState;

static PrefsState *
prefs_state_ref (PrefsState *state)
{
    return g_rc_box_acquire (state);
}

static void
prefs_state_clear (gpointer ptr)
{
    PrefsState *state = ptr;
    g_clear_object (&state->settings);
    g_clear_object (&state->cancellable);
    g_free (state->current);
    g_hash_table_unref (state->keys_loaded);
    g_hash_table_unref (state->keys_edit);
    g_hash_table_unref (state->models);
}

static void
prefs_state_unref (PrefsState *state)
{
    g_rc_box_release_full (state, prefs_state_clear);
}

static const gchar *
key_hint_for (const gchar *provider_id)
{
    if (g_strcmp0 (provider_id, "anthropic") == 0)
        return _("Stored in the system keyring. If empty, ANTHROPIC_API_KEY or an `ant auth login` sign-in is used.");
    if (g_strcmp0 (provider_id, "custom") == 0)
        return _("Stored in the system keyring. Local servers (LM Studio, Ollama) usually need no key.");
    if (g_strcmp0 (provider_id, "deepl") == 0)
        return _("Stored in the system keyring. Free-plan keys end in “:fx”.");
    return _("Stored in the system keyring.");
}

/* Copies what is typed in the remote section into the per-provider tables */
static void
remote_stash (PrefsState *state)
{
    if (!state->current)
        return;
    g_hash_table_replace (state->keys_edit, g_strdup (state->current),
                          g_strdup (gtk_entry_get_text (GTK_ENTRY (state->key_entry))));
    if (translate_utils_provider_is_llm (state->current)) {
        GtkWidget *entry = gtk_bin_get_child (GTK_BIN (state->model_combo));
        g_hash_table_replace (state->models, g_strdup (state->current),
                              g_strdup (gtk_entry_get_text (GTK_ENTRY (entry))));
    }
}

/* ---- Model list, loaded from the provider's API in a thread ------------- */

typedef struct {
    PrefsState *state;
    guint generation;
    gchar *provider_id;
    gchar *api_key;
    gchar *base_url;
} ModelsJob;

static void
models_job_free (gpointer ptr)
{
    ModelsJob *job = ptr;
    prefs_state_unref (job->state);
    g_free (job->provider_id);
    g_free (job->api_key);
    g_free (job->base_url);
    g_free (job);
}

static void
models_thread (GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable)
{
    (void)source;
    ModelsJob *job = task_data;
    GError *error = NULL;

    g_autofree gchar *helper = translate_utils_find_helper ("translate_runner_online.py", &error);
    g_autofree gchar *python = helper ? translate_utils_find_python (&error) : NULL;
    if (!helper || !python) {
        g_task_return_error (task, error);
        return;
    }

    g_autoptr(GSubprocessLauncher) launcher =
        translate_utils_remote_launcher_new (job->provider_id, job->api_key, "", job->base_url);
    g_autoptr(GSubprocess) proc = g_subprocess_launcher_spawn (
        launcher, &error, python, helper, "--provider", job->provider_id, "--list-models", NULL);
    g_autofree gchar *out = NULL;
    if (!proc || !g_subprocess_communicate_utf8 (proc, NULL, cancellable, &out, NULL, &error)) {
        g_task_return_error (task, error);
        return;
    }

    g_autoptr(JsonParser) parser = json_parser_new ();
    if (!out || !json_parser_load_from_data (parser, out, -1, NULL) ||
        !JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser))) {
        g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s",
                                 _("The model list could not be read."));
        return;
    }
    JsonObject *obj = json_node_get_object (json_parser_get_root (parser));
    const gchar *err = json_object_get_string_member_with_default (obj, "error", NULL);
    if (err) {
        g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", err);
        return;
    }
    JsonArray *arr = json_object_get_array_member (obj, "models");
    GPtrArray *ids = g_ptr_array_new_with_free_func (g_free);
    for (guint i = 0; arr && i < json_array_get_length (arr); i++)
        g_ptr_array_add (ids, g_strdup (json_array_get_string_element (arr, i)));
    g_task_return_pointer (task, ids, (GDestroyNotify)g_ptr_array_unref);
}

static void
models_done (GObject *source, GAsyncResult *res, gpointer user_data)
{
    (void)source; (void)user_data;
    ModelsJob *job = g_task_get_task_data (G_TASK (res));
    PrefsState *state = job->state;
    g_autoptr(GError) error = NULL;
    g_autoptr(GPtrArray) ids = g_task_propagate_pointer (G_TASK (res), &error);

    /* Ignore results for a provider that is no longer shown or a closed dialog */
    if (g_cancellable_is_cancelled (state->cancellable) ||
        job->generation != state->models_generation)
        return;

    if (!ids) {
        gtk_label_set_text (GTK_LABEL (state->model_status), error ? error->message : "");
        return;
    }

    GtkWidget *entry = gtk_bin_get_child (GTK_BIN (state->model_combo));
    g_autofree gchar *typed = g_strdup (gtk_entry_get_text (GTK_ENTRY (entry)));
    gtk_combo_box_text_remove_all (GTK_COMBO_BOX_TEXT (state->model_combo));
    for (guint i = 0; i < ids->len; i++)
        gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (state->model_combo),
                                   g_ptr_array_index (ids, i), g_ptr_array_index (ids, i));
    gtk_entry_set_text (GTK_ENTRY (entry), typed);

    g_autofree gchar *msg = g_strdup_printf (
        g_dngettext (NULL, "%u model available", "%u models available", ids->len), ids->len);
    gtk_label_set_text (GTK_LABEL (state->model_status), msg);
}

static void
models_load (PrefsState *state)
{
    if (!state->current || !translate_utils_provider_is_llm (state->current))
        return;

    ModelsJob *job = g_new0 (ModelsJob, 1);
    job->state = prefs_state_ref (state);
    job->generation = ++state->models_generation;
    job->provider_id = g_strdup (state->current);
    job->api_key = g_strdup (gtk_entry_get_text (GTK_ENTRY (state->key_entry)));
    job->base_url = g_strdup (gtk_entry_get_text (GTK_ENTRY (state->url_entry)));

    gtk_label_set_text (GTK_LABEL (state->model_status), _("Loading models…"));

    g_autoptr(GTask) task = g_task_new (NULL, state->cancellable, models_done, NULL);
    g_task_set_task_data (task, job, models_job_free);
    g_task_run_in_thread (task, models_thread);
}

static void
models_refresh_clicked_cb (GtkButton *button, gpointer user_data)
{
    (void)button;
    models_load (user_data);
}

/* ---- Showing the section for the selected provider --------------------- */

static void
remote_show (PrefsState *state, const gchar *provider_id)
{
    gboolean remote = translate_utils_provider_is_remote (provider_id);
    gboolean llm = translate_utils_provider_is_llm (provider_id);
    gboolean custom = g_strcmp0 (provider_id, "custom") == 0;
    gboolean argos = g_strcmp0 (provider_id, "argos") == 0;

    for (guint i = 0; i < G_N_ELEMENTS (state->argos_widgets); i++)
        gtk_widget_set_visible (state->argos_widgets[i], argos);
    gtk_widget_set_visible (state->remote_grid, remote);
    if (!remote) {
        g_free (state->current);
        state->current = NULL;
        return;
    }

    g_free (state->current);
    state->current = g_strdup (provider_id);
    state->models_generation++;

    /* API key: typed earlier in this dialog, else from the keyring */
    const gchar *key = g_hash_table_lookup (state->keys_edit, provider_id);
    if (!key) {
        g_autoptr(GError) error = NULL;
        g_autofree gchar *stored = translate_utils_lookup_api_key (provider_id, NULL, &error);
        if (error)
            g_warning ("[prefs] Keyring lookup for %s failed: %s", provider_id, error->message);
        g_hash_table_replace (state->keys_loaded, g_strdup (provider_id), g_strdup (stored ? stored : ""));
        g_hash_table_replace (state->keys_edit, g_strdup (provider_id), g_strdup (stored ? stored : ""));
        key = g_hash_table_lookup (state->keys_edit, provider_id);
    }
    gtk_entry_set_text (GTK_ENTRY (state->key_entry), key);
    gtk_label_set_text (GTK_LABEL (state->key_hint), key_hint_for (provider_id));

    gtk_widget_set_visible (state->url_label, custom);
    gtk_widget_set_visible (state->url_entry, custom);
    gtk_widget_set_visible (state->model_label, llm);
    gtk_widget_set_visible (state->model_box, llm);
    gtk_widget_set_visible (state->model_status, llm);
    gtk_widget_set_visible (state->prompt_label, llm);
    gtk_widget_set_visible (state->prompt_box, llm);

    if (llm) {
        const gchar *model = g_hash_table_lookup (state->models, provider_id);
        g_autofree gchar *saved = NULL;
        if (!model) {
            g_autofree gchar *model_key = translate_utils_model_key (provider_id);
            saved = g_settings_get_string (state->settings, model_key);
            model = saved;
        }
        gtk_combo_box_text_remove_all (GTK_COMBO_BOX_TEXT (state->model_combo));
        gtk_entry_set_text (GTK_ENTRY (gtk_bin_get_child (GTK_BIN (state->model_combo))), model);
        gtk_label_set_text (GTK_LABEL (state->model_status), "");
        models_load (state);
    }
}

static void
provider_changed_cb (GtkComboBox *combo, gpointer user_data)
{
    PrefsState *state = user_data;
    remote_stash (state);
    remote_show (state, gtk_combo_box_get_active_id (combo));
}

static void
prompt_reset_clicked_cb (GtkButton *button, gpointer user_data)
{
    (void)button;
    PrefsState *state = user_data;
    g_autoptr(GVariant) def = g_settings_get_default_value (state->settings, "llm-system-prompt");
    gtk_text_buffer_set_text (state->prompt_buffer, g_variant_get_string (def, NULL), -1);
}

static GtkWidget *
dim_label (const gchar *text)
{
    GtkWidget *label = gtk_label_new (text);
    gtk_widget_set_halign (label, GTK_ALIGN_START);
    gtk_label_set_xalign (GTK_LABEL (label), 0.0);
    gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
    gtk_label_set_max_width_chars (GTK_LABEL (label), 60);
    gtk_style_context_add_class (gtk_widget_get_style_context (label), "dim-label");
    return label;
}

static GtkWidget *
start_label (const gchar *text)
{
    GtkWidget *label = gtk_label_new (text);
    gtk_widget_set_halign (label, GTK_ALIGN_START);
    gtk_widget_set_valign (label, GTK_ALIGN_START);
    return label;
}

static GtkWidget *
remote_section_new (PrefsState *state)
{
    GtkWidget *grid = gtk_grid_new ();
    gtk_grid_set_row_spacing (GTK_GRID (grid), 6);
    gtk_grid_set_column_spacing (GTK_GRID (grid), 12);

    state->key_entry = gtk_entry_new ();
    gtk_entry_set_visibility (GTK_ENTRY (state->key_entry), FALSE);
    gtk_entry_set_input_purpose (GTK_ENTRY (state->key_entry), GTK_INPUT_PURPOSE_PASSWORD);
    gtk_widget_set_hexpand (state->key_entry, TRUE);
    state->key_hint = dim_label ("");

    state->url_label = start_label (_("Endpoint URL:"));
    state->url_entry = gtk_entry_new ();
    g_autofree gchar *url = g_settings_get_string (state->settings, "custom-base-url");
    gtk_entry_set_text (GTK_ENTRY (state->url_entry), url);
    gtk_entry_set_placeholder_text (GTK_ENTRY (state->url_entry), "http://localhost:1234/v1");

    state->model_label = start_label (_("Model:"));
    state->model_combo = gtk_combo_box_text_new_with_entry ();
    gtk_widget_set_hexpand (state->model_combo, TRUE);
    GtkWidget *refresh = gtk_button_new_from_icon_name ("view-refresh-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text (refresh, _("Load the model list again (uses the key typed above)"));
    g_signal_connect (refresh, "clicked", G_CALLBACK (models_refresh_clicked_cb), state);
    state->model_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start (GTK_BOX (state->model_box), state->model_combo, TRUE, TRUE, 0);
    gtk_box_pack_start (GTK_BOX (state->model_box), refresh, FALSE, FALSE, 0);
    state->model_status = dim_label ("");

    state->prompt_label = start_label (_("System prompt:"));
    GtkWidget *view = gtk_text_view_new ();
    gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin (GTK_TEXT_VIEW (view), 6);
    gtk_text_view_set_right_margin (GTK_TEXT_VIEW (view), 6);
    state->prompt_buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (view));
    g_autofree gchar *prompt = g_settings_get_string (state->settings, "llm-system-prompt");
    gtk_text_buffer_set_text (state->prompt_buffer, prompt, -1);
    GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_shadow_type (GTK_SCROLLED_WINDOW (scroll), GTK_SHADOW_IN);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request (scroll, 460, 180);
    gtk_container_add (GTK_CONTAINER (scroll), view);
    GtkWidget *reset = gtk_button_new_with_label (_("Reset to default"));
    g_signal_connect (reset, "clicked", G_CALLBACK (prompt_reset_clicked_cb), state);
    GtkWidget *prompt_footer = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_pack_start (GTK_BOX (prompt_footer),
                        dim_label (_("{target} is replaced with the target language. Shared by all LLM providers.")),
                        TRUE, TRUE, 0);
    gtk_box_pack_end (GTK_BOX (prompt_footer), reset, FALSE, FALSE, 0);
    state->prompt_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_pack_start (GTK_BOX (state->prompt_box), scroll, TRUE, TRUE, 0);
    gtk_box_pack_start (GTK_BOX (state->prompt_box), prompt_footer, FALSE, FALSE, 0);

    gtk_grid_attach (GTK_GRID (grid), start_label (_("API key:")), 0, 0, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->key_entry, 1, 0, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->key_hint, 1, 1, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->url_label, 0, 2, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->url_entry, 1, 2, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->model_label, 0, 3, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->model_box, 1, 3, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->model_status, 1, 4, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->prompt_label, 0, 5, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), state->prompt_box, 1, 5, 1, 1);

    /* Shown or hidden per provider by remote_show(); keep show_all away */
    gtk_widget_show_all (grid);
    gtk_widget_set_no_show_all (grid, TRUE);
    return grid;
}

/* Saves keys, models, URL and prompt. Returns FALSE if a key could not be stored. */
static gboolean
remote_save (PrefsState *state, GtkWindow *parent)
{
    remote_stash (state);
    gboolean ok = TRUE;

    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init (&iter, state->keys_edit);
    while (g_hash_table_iter_next (&iter, &k, &v)) {
        const gchar *before = g_hash_table_lookup (state->keys_loaded, k);
        if (g_strcmp0 (before ? before : "", v) == 0)
            continue;
        g_autoptr(GError) error = NULL;
        if (!translate_utils_store_api_key (k, v, &error)) {
            ok = FALSE;
            GtkWidget *msg = gtk_message_dialog_new (parent, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR,
                GTK_BUTTONS_CLOSE, _("The %s API key could not be saved to the system keyring."),
                translate_utils_provider_display_name (k));
            gtk_message_dialog_format_secondary_text (GTK_MESSAGE_DIALOG (msg), "%s",
                error ? error->message : _("Unknown error"));
            gtk_dialog_run (GTK_DIALOG (msg));
            gtk_widget_destroy (msg);
        }
    }

    g_hash_table_iter_init (&iter, state->models);
    while (g_hash_table_iter_next (&iter, &k, &v)) {
        g_autofree gchar *model_key = translate_utils_model_key (k);
        g_settings_set_string (state->settings, model_key, g_strstrip ((gchar *)v));
    }

    g_settings_set_string (state->settings, "custom-base-url",
                           gtk_entry_get_text (GTK_ENTRY (state->url_entry)));

    GtkTextIter start, end;
    gtk_text_buffer_get_bounds (state->prompt_buffer, &start, &end);
    g_autofree gchar *prompt = gtk_text_buffer_get_text (state->prompt_buffer, &start, &end, FALSE);
    g_settings_set_string (state->settings, "llm-system-prompt", prompt);

    return ok;
}

/* ============================================================================
 * Preferences dialog
 * ============================================================================ */

void
translate_preferences_show (GtkWindow *parent)
{
    GSettings *provider_settings = translate_utils_get_provider_settings ();

    PrefsState *state = g_rc_box_new0 (PrefsState);
    state->settings = g_settings_new ("org.gnome.evolution.translate");
    state->keys_loaded = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    state->keys_edit = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    state->models = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    state->cancellable = g_cancellable_new ();
    GSettings *settings = state->settings;

    GtkWidget *dlg = gtk_dialog_new_with_buttons (_("Translate Settings"), parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_USE_HEADER_BAR,
        _("Cancel"), GTK_RESPONSE_CANCEL,
        _("Save"), GTK_RESPONSE_OK,
        NULL);

    GtkWidget *area = gtk_dialog_get_content_area (GTK_DIALOG (dlg));
    GtkWidget *grid = gtk_grid_new ();
    gtk_grid_set_row_spacing (GTK_GRID (grid), 6);
    gtk_grid_set_column_spacing (GTK_GRID (grid), 12);
    gtk_container_set_border_width (GTK_CONTAINER (grid), 12);
    gtk_container_add (GTK_CONTAINER (area), grid);

    GtkWidget *lbl_lang = gtk_label_new (_("Target language:"));
    gtk_widget_set_halign (lbl_lang, GTK_ALIGN_START);
    GtkWidget *combo = gtk_combo_box_text_new ();
    for (guint i = 0; i < G_N_ELEMENTS (k_langs); i++)
        gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (combo), k_langs[i].code, k_langs[i].name);
    g_autofree gchar *cur = g_settings_get_string (settings, "target-language");
    gtk_combo_box_set_active_id (GTK_COMBO_BOX (combo), cur && *cur ? cur : "en");

    GtkWidget *lbl_provider = gtk_label_new (_("Provider:"));
    gtk_widget_set_halign (lbl_provider, GTK_ALIGN_START);
    GtkWidget *provider_combo = gtk_combo_box_text_new ();
    state->provider_combo = provider_combo;
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (provider_combo), "argos", _("Argos Translate (offline, privacy-focused)"));
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (provider_combo), "google", _("Google Translate (online, free)"));
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (provider_combo), "deepl", _("DeepL (online, API key)"));
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (provider_combo), "anthropic", _("Anthropic Claude (LLM, API key)"));
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (provider_combo), "openai", _("OpenAI (LLM, API key)"));
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (provider_combo), "openrouter", _("OpenRouter (LLM aggregator, API key)"));
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (provider_combo), "custom", _("Custom OpenAI-compatible (LM Studio, Ollama …)"));
    g_autofree gchar *cur_provider = g_settings_get_string (settings, "provider-id");

    GtkWidget *lbl_venv = gtk_label_new (_("Argos venv path (optional):"));
    gtk_widget_set_halign (lbl_venv, GTK_ALIGN_START);
    GtkWidget *venv_entry = gtk_entry_new ();

    GtkWidget *install_on_demand = gtk_check_button_new_with_label (_("Install models on demand"));
    /* Load current install-on-demand setting */
    gboolean current_install_on_demand = g_settings_get_boolean (provider_settings, "install-on-demand");
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (install_on_demand), current_install_on_demand);
    state->argos_widgets[0] = lbl_venv;
    state->argos_widgets[1] = venv_entry;
    state->argos_widgets[2] = install_on_demand;

    GtkWidget *remote_grid = remote_section_new (state);
    state->remote_grid = remote_grid;

    /* Load current shortcut */
    g_autofree gchar *cur_translate_shortcut = g_settings_get_string (settings, "translate-shortcut");

    GtkWidget *lbl_translate_shortcut = gtk_label_new (_("Translate shortcut:"));
    gtk_widget_set_halign (lbl_translate_shortcut, GTK_ALIGN_START);
    GtkWidget *translate_shortcut_btn = create_shortcut_button (cur_translate_shortcut, dlg);

    gtk_grid_attach (GTK_GRID (grid), lbl_lang, 0, 0, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), combo, 1, 0, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), lbl_provider, 0, 1, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), provider_combo, 1, 1, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), lbl_venv, 0, 2, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), venv_entry, 1, 2, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), install_on_demand, 1, 3, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), remote_grid, 0, 4, 2, 1);
    GtkWidget *lbl_shortcut_hint = gtk_label_new (_("Takes effect after restarting Evolution."));
    gtk_widget_set_halign (lbl_shortcut_hint, GTK_ALIGN_START);
    gtk_style_context_add_class (gtk_widget_get_style_context (lbl_shortcut_hint), "dim-label");

    gtk_grid_attach (GTK_GRID (grid), lbl_translate_shortcut, 0, 5, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), translate_shortcut_btn, 1, 5, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), lbl_shortcut_hint, 1, 6, 1, 1);

    gtk_widget_show_all (dlg);

    g_signal_connect (provider_combo, "changed", G_CALLBACK (provider_changed_cb), state);
    if (!gtk_combo_box_set_active_id (GTK_COMBO_BOX (provider_combo),
                                      cur_provider && *cur_provider ? cur_provider : "google"))
        gtk_combo_box_set_active_id (GTK_COMBO_BOX (provider_combo), "google");
    /* "changed" does not fire if the combo already showed that item */
    remote_show (state, gtk_combo_box_get_active_id (GTK_COMBO_BOX (provider_combo)));

    if (gtk_dialog_run (GTK_DIALOG (dlg)) == GTK_RESPONSE_OK) {
        /* Save target language setting */
        const gchar *sel = gtk_combo_box_get_active_id (GTK_COMBO_BOX (combo));
        if (sel && *sel)
            g_settings_set_string (settings, "target-language", sel);

        /* Save provider selection */
        const gchar *sel_provider = gtk_combo_box_get_active_id (GTK_COMBO_BOX (provider_combo));
        if (sel_provider && *sel_provider)
            g_settings_set_string (settings, "provider-id", sel_provider);

        /* Save install-on-demand setting */
        gboolean install_enabled = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (install_on_demand));
        g_settings_set_boolean (provider_settings, "install-on-demand", install_enabled);

        /* Save shortcut */
        ShortcutButtonData *ts_data = g_object_get_data (G_OBJECT (translate_shortcut_btn), "shortcut-data");
        if (ts_data && ts_data->accel)
            g_settings_set_string (settings, "translate-shortcut", ts_data->accel);

        /* Keys (keyring), models, endpoint and system prompt */
        remote_save (state, GTK_WINDOW (dlg));

        /* venv_entry not yet implemented */
        (void)venv_entry;
    }

    g_cancellable_cancel (state->cancellable);
    gtk_widget_destroy (dlg);
    prefs_state_unref (state);
}
