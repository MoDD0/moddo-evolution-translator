/* SPDX-License-Identifier: LGPL-2.1-or-later */
/**
 * translate-utils.c
 * Common utility functions used across the translate extension
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "translate-utils.h"

/* Cached GSettings instances */
static GSettings *settings_cache = NULL;
static GSettings *provider_settings_cache = NULL;

/**
 * translate_utils_get_settings:
 *
 * Gets the GSettings object for the translate extension.
 * This function caches the settings object internally to avoid
 * creating multiple instances.
 *
 * Returns: (transfer none): The GSettings object for "org.gnome.evolution.translate"
 */
GSettings *
translate_utils_get_settings (void)
{
    if (!settings_cache) {
        settings_cache = g_settings_new ("org.gnome.evolution.translate");
    }
    return settings_cache;
}

/**
 * translate_utils_get_target_language:
 *
 * Gets the target language setting from GSettings.
 * If no language is configured or the setting is empty,
 * returns "en" (English) as the default.
 *
 * Returns: (transfer full): A newly allocated string containing the target
 *          language code. Free with g_free() when done.
 */
gchar *
translate_utils_get_target_language (void)
{
    GSettings *settings = translate_utils_get_settings ();
    g_autofree gchar *target_lang = NULL;

    if (settings) {
        target_lang = g_settings_get_string (settings, "target-language");
    }

    /* Return configured language or default to "en" */
    if (target_lang && *target_lang) {
        return g_strdup (target_lang);
    }

    return g_strdup ("en");
}

/**
 * translate_utils_get_provider_settings:
 *
 * Gets the GSettings object for provider-specific settings.
 * This function caches the settings object internally to avoid
 * creating multiple instances.
 *
 * Returns: (transfer none): The GSettings object for "org.gnome.evolution.translate.provider"
 */
GSettings *
translate_utils_get_provider_settings (void)
{
    if (!provider_settings_cache) {
        provider_settings_cache = g_settings_new ("org.gnome.evolution.translate.provider");
    }
    return provider_settings_cache;
}

/**
 * translate_utils_get_install_on_demand:
 *
 * Gets the install-on-demand setting for automatic model downloads.
 * If not configured, returns TRUE as the default (auto-install is enabled by default).
 *
 * Returns: TRUE if automatic model installation is enabled, FALSE otherwise
 */
gboolean
translate_utils_get_install_on_demand (void)
{
    GSettings *provider_settings = translate_utils_get_provider_settings ();

    if (provider_settings) {
        return g_settings_get_boolean (provider_settings, "install-on-demand");
    }

    /* Default: enable install-on-demand */
    return TRUE;
}

/**
 * translate_utils_get_provider_id:
 *
 * Gets the provider ID setting from GSettings.
 * If no provider is configured or the setting is empty,
 * returns "google" as the default (free online provider).
 *
 * Returns: (transfer full): A newly allocated string containing the provider
 *          ID. Free with g_free() when done.
 */
gchar *
translate_utils_get_provider_id (void)
{
    GSettings *settings = translate_utils_get_settings ();
    g_autofree gchar *provider_id = NULL;

    if (settings) {
        provider_id = g_settings_get_string (settings, "provider-id");
    }

    /* Return configured provider or default to "google" */
    if (provider_id && *provider_id) {
        return g_strdup (provider_id);
    }

    return g_strdup ("google");
}

/* ============================================================================
 * Remote providers (LLM + DeepL)
 * ============================================================================ */

#include <libedataserver/libedataserver.h>

#ifndef TRANSLATE_HELPER_DIR
#define TRANSLATE_HELPER_DIR "/usr/share/evolution-translate/translate"
#endif

static const struct {
    const gchar *id;
    const gchar *name;
    gboolean llm;
} k_remote_providers[] = {
    { "deepl",      "DeepL",                     FALSE },
    { "anthropic",  "Anthropic (Claude)",        TRUE  },
    { "openai",     "OpenAI",                    TRUE  },
    { "openrouter", "OpenRouter",                TRUE  },
    { "custom",     "Custom (OpenAI-compatible)", TRUE  },
};

gboolean
translate_utils_provider_is_remote (const gchar *provider_id)
{
    for (guint i = 0; provider_id && i < G_N_ELEMENTS (k_remote_providers); i++)
        if (g_strcmp0 (provider_id, k_remote_providers[i].id) == 0)
            return TRUE;
    return FALSE;
}

gboolean
translate_utils_provider_is_llm (const gchar *provider_id)
{
    for (guint i = 0; provider_id && i < G_N_ELEMENTS (k_remote_providers); i++)
        if (g_strcmp0 (provider_id, k_remote_providers[i].id) == 0)
            return k_remote_providers[i].llm;
    return FALSE;
}

const gchar *
translate_utils_provider_display_name (const gchar *provider_id)
{
    for (guint i = 0; provider_id && i < G_N_ELEMENTS (k_remote_providers); i++)
        if (g_strcmp0 (provider_id, k_remote_providers[i].id) == 0)
            return k_remote_providers[i].name;
    return provider_id;
}

gchar *
translate_utils_find_helper (const gchar *script_name, GError **error)
{
    const gchar *env = g_getenv ("TRANSLATE_HELPER_PATH");
    if (env && *env) {
        /* TRANSLATE_HELPER_PATH may name the script itself or its directory */
        if (g_file_test (env, G_FILE_TEST_IS_DIR))
            return g_build_filename (env, script_name, NULL);
        return g_strdup (env);
    }

    g_autofree gchar *local = g_build_filename (g_get_home_dir (), ".local", "lib",
                                                "evolution-translate", "translate", NULL);
    const gchar *dirs[] = {
        TRANSLATE_HELPER_DIR,                       /* where `make install` put it */
        "/usr/share/evolution-translate/translate", /* distro packages */
        local,                                      /* developer copy */
    };
    for (guint i = 0; i < G_N_ELEMENTS (dirs); i++) {
        gchar *path = g_build_filename (dirs[i], script_name, NULL);
        if (g_file_test (path, G_FILE_TEST_EXISTS))
            return path;
        g_free (path);
    }

    g_set_error (error, G_SPAWN_ERROR, G_SPAWN_ERROR_FAILED,
                 "Translate helper %s not found. Set TRANSLATE_HELPER_PATH or reinstall the plugin.",
                 script_name);
    return NULL;
}

gchar *
translate_utils_find_python (GError **error)
{
    const gchar *env = g_getenv ("TRANSLATE_PYTHON_BIN");
    if (env && *env)
        return g_strdup (env);

    gchar *python = g_build_filename (g_get_home_dir (), ".local", "lib", "evolution-translate",
                                      "venv", "bin", "python", NULL);
    if (g_file_test (python, G_FILE_TEST_IS_EXECUTABLE))
        return python;
    g_free (python);

    g_set_error (error, G_SPAWN_ERROR, G_SPAWN_ERROR_FAILED,
                 "Python environment not found. Run 'evolution-translate-setup' or set TRANSLATE_PYTHON_BIN.");
    return NULL;
}

static gchar *
secret_uid (const gchar *provider_id)
{
    return g_strdup_printf ("evolution-translate-api-key-%s", provider_id);
}

gchar *
translate_utils_lookup_api_key (const gchar *provider_id, GCancellable *cancellable, GError **error)
{
    g_autofree gchar *uid = secret_uid (provider_id);
    gchar *secret = NULL;
    if (!e_secret_store_lookup_sync (uid, &secret, cancellable, error))
        return NULL;
    if (secret && !*secret) {
        g_free (secret);
        return NULL;
    }
    return secret;
}

gboolean
translate_utils_store_api_key (const gchar *provider_id, const gchar *api_key, GError **error)
{
    g_autofree gchar *uid = secret_uid (provider_id);

    if (!api_key || !*api_key) {
        g_autoptr(GError) local_error = NULL;
        /* Deleting a key that was never stored is not an error */
        if (!e_secret_store_delete_sync (uid, NULL, &local_error) &&
            !g_error_matches (local_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
            g_propagate_error (error, g_steal_pointer (&local_error));
            return FALSE;
        }
        return TRUE;
    }

    g_autofree gchar *label = g_strdup_printf ("Evolution Translate: %s API key",
                                               translate_utils_provider_display_name (provider_id));
    return e_secret_store_store_sync (uid, api_key, label, TRUE, NULL, error);
}

gchar *
translate_utils_model_key (const gchar *provider_id)
{
    return g_strdup_printf ("%s-model", provider_id);
}

GSubprocessLauncher *
translate_utils_remote_launcher_new (const gchar *provider_id,
                                     const gchar *api_key,
                                     const gchar *model,
                                     const gchar *base_url)
{
    GSettings *settings = translate_utils_get_settings ();
    GSubprocessLauncher *launcher = g_subprocess_launcher_new (
        G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);

    /* The key goes through the environment, not argv: argv is visible to every
     * user in `ps`, the environment only to the owner. */
    if (api_key && *api_key)
        g_subprocess_launcher_setenv (launcher, "TRANSLATE_API_KEY", api_key, TRUE);
    else
        g_subprocess_launcher_unsetenv (launcher, "TRANSLATE_API_KEY");

    if (translate_utils_provider_is_llm (provider_id)) {
        g_autofree gchar *model_key = translate_utils_model_key (provider_id);
        g_autofree gchar *saved_model = g_settings_get_string (settings, model_key);
        g_autofree gchar *saved_url = g_settings_get_string (settings, "custom-base-url");
        g_autofree gchar *prompt = g_settings_get_string (settings, "llm-system-prompt");

        g_subprocess_launcher_setenv (launcher, "TRANSLATE_MODEL", model ? model : saved_model, TRUE);
        g_subprocess_launcher_setenv (launcher, "TRANSLATE_BASE_URL", base_url ? base_url : saved_url, TRUE);
        g_subprocess_launcher_setenv (launcher, "TRANSLATE_SYSTEM_PROMPT", prompt, TRUE);
    }

    return launcher;
}
