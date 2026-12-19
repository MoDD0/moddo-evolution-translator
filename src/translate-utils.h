/* SPDX-License-Identifier: LGPL-2.1-or-later */
/**
 * translate-utils.h
 * Common utility functions used across the translate extension
 */

#ifndef TRANSLATE_UTILS_H
#define TRANSLATE_UTILS_H

#include <glib.h>
#include <gio/gio.h>

G_BEGIN_DECLS

/**
 * translate_utils_get_target_language:
 *
 * Gets the target language setting from GSettings.
 * Returns the configured target language code, or "en" as default.
 *
 * Returns: (transfer full): A newly allocated string containing the target
 *          language code. Free with g_free().
 */
gchar *translate_utils_get_target_language (void);

/**
 * translate_utils_get_settings:
 *
 * Gets the GSettings object for the translate extension.
 * This function caches the settings object internally.
 *
 * Returns: (transfer none): The GSettings object for "org.gnome.evolution.translate"
 */
GSettings *translate_utils_get_settings (void);

/**
 * translate_utils_get_provider_settings:
 *
 * Gets the GSettings object for provider-specific settings.
 * This function caches the settings object internally.
 *
 * Returns: (transfer none): The GSettings object for "org.gnome.evolution.translate.provider"
 */
GSettings *translate_utils_get_provider_settings (void);

/**
 * translate_utils_get_install_on_demand:
 *
 * Gets the install-on-demand setting for automatic model downloads.
 * If not configured, returns TRUE as the default.
 *
 * Returns: TRUE if automatic model installation is enabled, FALSE otherwise
 */
gboolean translate_utils_get_install_on_demand (void);

/**
 * translate_utils_get_provider_id:
 *
 * Gets the provider ID setting from GSettings.
 * Returns the configured provider ID, or "argos" as default.
 *
 * Returns: (transfer full): A newly allocated string containing the provider
 *          ID. Free with g_free().
 */
gchar *translate_utils_get_provider_id (void);

/* ---- Remote providers (LLM + DeepL) -------------------------------------- */

/* TRUE for anthropic, openai, openrouter, custom */
gboolean translate_utils_provider_is_llm (const gchar *provider_id);

/* TRUE for the LLM providers and deepl (they run through remote_providers.py) */
gboolean translate_utils_provider_is_remote (const gchar *provider_id);

/* Human-readable provider name, e.g. "Anthropic (Claude)" */
const gchar *translate_utils_provider_display_name (const gchar *provider_id);

/* Full path of a helper script (e.g. "translate_runner_online.py"):
 * TRANSLATE_HELPER_PATH, the install prefix, /usr/share, then ~/.local/lib.
 * Returns: (transfer full) or NULL with @error set. */
gchar *translate_utils_find_helper (const gchar *script_name, GError **error);

/* Python of the plugin venv: TRANSLATE_PYTHON_BIN, then ~/.local/lib/evolution-translate/venv.
 * Returns: (transfer full) or NULL with @error set. */
gchar *translate_utils_find_python (GError **error);

/* API keys live in the desktop keyring (Secret Service: GNOME Keyring, KWallet,
 * KeePassXC ...), through the same store Evolution uses for account passwords.
 * Lookup returns (transfer full) key, or NULL when none is stored. */
gchar *translate_utils_lookup_api_key (const gchar *provider_id, GCancellable *cancellable, GError **error);

/* Stores @api_key; an empty or NULL key deletes the stored one. */
gboolean translate_utils_store_api_key (const gchar *provider_id, const gchar *api_key, GError **error);

/* GSettings key holding the model of @provider_id, e.g. "anthropic-model".
 * Returns: (transfer full) */
gchar *translate_utils_model_key (const gchar *provider_id);

/* Launcher with the environment remote_providers.py reads (TRANSLATE_API_KEY,
 * TRANSLATE_MODEL, TRANSLATE_BASE_URL, TRANSLATE_SYSTEM_PROMPT). NULL @model /
 * @base_url mean "use the saved settings". Returns: (transfer full) */
GSubprocessLauncher *translate_utils_remote_launcher_new (const gchar *provider_id,
                                                          const gchar *api_key,
                                                          const gchar *model,
                                                          const gchar *base_url);

G_END_DECLS

#endif /* TRANSLATE_UTILS_H */
