/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Remote providers: LLMs (Anthropic, OpenAI, OpenRouter, custom) and DeepL.
 *
 * One GType serves every remote provider ID; the ID is a construct property.
 * The work runs in a thread: the API key lookup in the keyring is a blocking
 * D-Bus call (and may show an unlock prompt), the helper is a Python process
 * (tools/translate/translate_runner_online.py -> remote_providers.py). */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <glib.h>
#include <glib-object.h>
#include <json-glib/json-glib.h>

#include "translate-provider-remote.h"
#include "translate-provider.h"
#include "../translate-utils.h"

struct _TranslateProviderRemote {
    GObject parent_instance;
    gchar *provider_id;
    gchar *last_notice; /* set by translate_finish, see get_notice */
};

enum {
    PROP_0,
    PROP_PROVIDER_ID,
};

static void translate_provider_iface_init (TranslateProviderInterface *iface);

G_DEFINE_DYNAMIC_TYPE_EXTENDED (
    TranslateProviderRemote,
    translate_provider_remote,
    G_TYPE_OBJECT,
    0,
    G_IMPLEMENT_INTERFACE (TRANSLATE_TYPE_PROVIDER, translate_provider_iface_init)
)

typedef struct {
    gchar *provider_id;
    gchar *input;
    gchar *target;
    gboolean is_html;
} RemoteJob;

typedef struct {
    gchar *translated;
    gchar *notice; /* nullable */
} RemoteResult;

static void
remote_result_free (gpointer ptr)
{
    RemoteResult *result = ptr;
    g_free (result->translated);
    g_free (result->notice);
    g_free (result);
}

static void
remote_job_free (gpointer ptr)
{
    RemoteJob *job = ptr;
    g_free (job->provider_id);
    g_free (job->input);
    g_free (job->target);
    g_free (job);
}

static const gchar *
tp_remote_get_id (gpointer self)
{
    return TRANSLATE_PROVIDER_REMOTE (self)->provider_id;
}

static const gchar *
tp_remote_get_name (gpointer self)
{
    return translate_utils_provider_display_name (TRANSLATE_PROVIDER_REMOTE (self)->provider_id);
}

/* Parses {"translated": ..., "notice": ...} or {"error": ...}.
 * Returns (transfer full) or NULL with @error. */
static RemoteResult *
parse_helper_output (const gchar *provider_id, const gchar *json, GError **error)
{
    g_autoptr(JsonParser) parser = json_parser_new ();
    g_autoptr(GError) parse_error = NULL;

    if (!json || !*json || !json_parser_load_from_data (parser, json, -1, &parse_error)) {
        g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                     "%s: the translate helper returned no usable output (%s)",
                     translate_utils_provider_display_name (provider_id),
                     parse_error ? parse_error->message : "empty");
        return NULL;
    }

    JsonNode *root = json_parser_get_root (parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT (root)) {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                             "The translate helper returned malformed JSON");
        return NULL;
    }

    JsonObject *obj = json_node_get_object (root);
    const gchar *err = json_object_get_string_member_with_default (obj, "error", NULL);
    if (err && *err) {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, err);
        return NULL;
    }

    const gchar *translated = json_object_get_string_member_with_default (obj, "translated", NULL);
    if (!translated) {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                             "The translate helper returned no translation");
        return NULL;
    }
    RemoteResult *result = g_new0 (RemoteResult, 1);
    result->translated = g_strdup (translated);
    const gchar *notice = json_object_get_string_member_with_default (obj, "notice", NULL);
    result->notice = notice && *notice ? g_strdup (notice) : NULL;
    return result;
}

static void
remote_translate_thread (GTask        *task,
                         gpointer      source_object,
                         gpointer      task_data,
                         GCancellable *cancellable)
{
    (void)source_object;
    RemoteJob *job = task_data;
    GError *error = NULL;

    g_autofree gchar *helper = translate_utils_find_helper ("translate_runner_online.py", &error);
    g_autofree gchar *python = helper ? translate_utils_find_python (&error) : NULL;
    if (!helper || !python) {
        g_task_return_error (task, error);
        return;
    }

    /* A keyring failure is not fatal: Anthropic and OpenAI also accept a key
     * from their own environment variables (or `ant auth login`). */
    g_autoptr(GError) key_error = NULL;
    g_autofree gchar *api_key = translate_utils_lookup_api_key (job->provider_id, cancellable, &key_error);
    if (key_error)
        g_warning ("[remote] Keyring lookup for %s failed: %s", job->provider_id, key_error->message);

    g_autoptr(GSubprocessLauncher) launcher =
        translate_utils_remote_launcher_new (job->provider_id, api_key, NULL, NULL);

    g_debug ("[remote] Running %s %s --provider %s --target %s %s", python, helper,
             job->provider_id, job->target, job->is_html ? "--html" : "--text");

    g_autoptr(GSubprocess) proc = g_subprocess_launcher_spawn (
        launcher, &error, python, helper,
        "--provider", job->provider_id,
        "--target", job->target,
        job->is_html ? "--html" : "--text",
        NULL);
    if (!proc) {
        g_task_return_error (task, error);
        return;
    }

    g_autofree gchar *out = NULL;
    g_autofree gchar *err_out = NULL;
    if (!g_subprocess_communicate_utf8 (proc, job->input, cancellable, &out, &err_out, &error)) {
        g_task_return_error (task, error);
        return;
    }
    if (err_out && *err_out)
        g_warning ("[remote] Python helper stderr: %s", err_out);

    if (!g_subprocess_get_successful (proc)) {
        g_task_return_new_error (task, G_SPAWN_ERROR, G_SPAWN_ERROR_FAILED,
                                 "Translate helper failed: %s",
                                 err_out && *err_out ? err_out : "unknown error");
        return;
    }

    RemoteResult *result = parse_helper_output (job->provider_id, out, &error);
    if (!result) {
        g_task_return_error (task, error);
        return;
    }
    g_task_return_pointer (task, result, remote_result_free);
}

static void
tp_remote_translate_async (gpointer              self,
                           const gchar          *input,
                           gboolean              is_html,
                           const gchar          *source_lang_opt,
                           const gchar          *target_lang,
                           GCancellable         *cancellable,
                           GAsyncReadyCallback   callback,
                           gpointer              user_data)
{
    (void)source_lang_opt;
    g_return_if_fail (input != NULL);

    RemoteJob *job = g_new0 (RemoteJob, 1);
    job->provider_id = g_strdup (TRANSLATE_PROVIDER_REMOTE (self)->provider_id);
    job->input = g_strdup (input);
    job->target = g_strdup (target_lang && *target_lang ? target_lang : "en");
    job->is_html = is_html;

    g_autoptr(GTask) task = g_task_new (self, cancellable, callback, user_data);
    g_task_set_task_data (task, job, remote_job_free);
    g_task_run_in_thread (task, remote_translate_thread);
}

static gboolean
tp_remote_translate_finish (gpointer       self,
                            GAsyncResult  *res,
                            gchar        **out_translated_html,
                            GError       **error)
{
    g_return_val_if_fail (g_task_is_valid (res, self), FALSE);
    TranslateProviderRemote *provider = TRANSLATE_PROVIDER_REMOTE (self);
    g_clear_pointer (&provider->last_notice, g_free);

    RemoteResult *result = g_task_propagate_pointer (G_TASK (res), error);
    if (!result)
        return FALSE;

    provider->last_notice = g_steal_pointer (&result->notice);
    if (out_translated_html)
        *out_translated_html = g_steal_pointer (&result->translated);
    remote_result_free (result);
    return TRUE;
}

static const gchar *
tp_remote_get_notice (gpointer self)
{
    return TRANSLATE_PROVIDER_REMOTE (self)->last_notice;
}

static void
translate_provider_iface_init (TranslateProviderInterface *iface)
{
    iface->translate_async = tp_remote_translate_async;
    iface->translate_finish = tp_remote_translate_finish;
    iface->get_id = tp_remote_get_id;
    iface->get_name = tp_remote_get_name;
    iface->get_notice = tp_remote_get_notice;
}

static void
tp_remote_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
    TranslateProviderRemote *self = TRANSLATE_PROVIDER_REMOTE (object);
    switch (prop_id) {
    case PROP_PROVIDER_ID:
        g_free (self->provider_id);
        self->provider_id = g_value_dup_string (value);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
tp_remote_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
    TranslateProviderRemote *self = TRANSLATE_PROVIDER_REMOTE (object);
    switch (prop_id) {
    case PROP_PROVIDER_ID:
        g_value_set_string (value, self->provider_id);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
tp_remote_finalize (GObject *object)
{
    g_free (TRANSLATE_PROVIDER_REMOTE (object)->provider_id);
    g_free (TRANSLATE_PROVIDER_REMOTE (object)->last_notice);
    G_OBJECT_CLASS (translate_provider_remote_parent_class)->finalize (object);
}

static void
translate_provider_remote_class_init (TranslateProviderRemoteClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    object_class->set_property = tp_remote_set_property;
    object_class->get_property = tp_remote_get_property;
    object_class->finalize = tp_remote_finalize;

    g_object_class_install_property (object_class, PROP_PROVIDER_ID,
        g_param_spec_string ("provider-id", "Provider ID", "Remote provider ID",
                             "anthropic",
                             G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS));
}

static void
translate_provider_remote_class_finalize (TranslateProviderRemoteClass *klass)
{
    (void)klass;
}

static void
translate_provider_remote_init (TranslateProviderRemote *self)
{
    (void)self;
}

void
translate_provider_remote_type_register (GTypeModule *type_module)
{
    translate_provider_remote_register_type (type_module);
}

void
translate_provider_remote_register_all (void)
{
    static const gchar *ids[] = { "deepl", "anthropic", "openai", "openrouter", "custom" };
    for (guint i = 0; i < G_N_ELEMENTS (ids); i++)
        translate_provider_register_with_id (TRANSLATE_TYPE_PROVIDER_REMOTE, ids[i]);
}
