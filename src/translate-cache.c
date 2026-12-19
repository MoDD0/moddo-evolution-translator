/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Translate cache - translations kept on disk between sessions (#9).
 * See translate-cache.h for what is stored and when it goes. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <string.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>

#include "translate-cache.h"
#include "translate-utils.h"

#ifndef CACHE_MAX_AGE_DAYS
#define CACHE_MAX_AGE_DAYS   30
#endif
#ifndef CACHE_MAX_BYTES
#define CACHE_MAX_BYTES      (100 * 1024 * 1024)
#endif
#define CACHE_FILE_SUFFIX    ".json"
#define WATCHED_FOLDER_KEY   "translate-cache-watched"

/* Serialises every read-modify-write of the cache files: the folder "changed"
 * handler and the pruning thread touch them too. */
static GMutex s_lock;
static gint s_prune_running;

static const gchar *
cache_dir (void)
{
    static gchar *dir = NULL;

    if (g_once_init_enter (&dir)) {
        gchar *path = g_build_filename (g_get_user_cache_dir (), "evolution-translate", NULL);
        g_once_init_leave (&dir, path);
    }
    return dir;
}

/* Creates the directory 0700; tightens it if it already existed looser. */
static gboolean
ensure_cache_dir (void)
{
    const gchar *dir = cache_dir ();

    if (g_mkdir_with_parents (dir, 0700) != 0) {
        g_warning ("[translate] Cannot create cache directory %s: %s", dir, g_strerror (errno));
        return FALSE;
    }
    g_chmod (dir, 0700);
    return TRUE;
}

static gchar *
entry_path (const gchar *message_key)
{
    g_autofree gchar *hash = g_compute_checksum_for_string (G_CHECKSUM_SHA256, message_key, -1);
    g_autofree gchar *name = g_strconcat (hash, CACHE_FILE_SUFFIX, NULL);
    return g_build_filename (cache_dir (), name, NULL);
}

/* ---- pruning --------------------------------------------------------------- */

typedef struct {
    gchar *path;
    gint64 mtime;
    goffset size;
} PruneEntry;

static void
prune_entry_free (gpointer data)
{
    PruneEntry *e = data;
    g_free (e->path);
    g_free (e);
}

static gint
prune_entry_older_first (gconstpointer a, gconstpointer b)
{
    const PruneEntry *ea = *(const PruneEntry * const *) a;
    const PruneEntry *eb = *(const PruneEntry * const *) b;
    return (ea->mtime > eb->mtime) - (ea->mtime < eb->mtime);
}

/* Deletes entries older than CACHE_MAX_AGE_DAYS (since their last write), then
 * the oldest ones while the cache is over CACHE_MAX_BYTES. */
static gpointer
prune_thread (gpointer data)
{
    g_autoptr(GDir) dir = g_dir_open (cache_dir (), 0, NULL);
    g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func (prune_entry_free);
    gint64 cutoff = g_get_real_time () / G_USEC_PER_SEC - (gint64) CACHE_MAX_AGE_DAYS * 24 * 3600;
    guint64 total = 0;
    guint removed = 0;
    const gchar *name;

    g_mutex_lock (&s_lock);

    while (dir && (name = g_dir_read_name (dir))) {
        if (!g_str_has_suffix (name, CACHE_FILE_SUFFIX))
            continue;

        g_autofree gchar *path = g_build_filename (cache_dir (), name, NULL);
        GStatBuf st;
        if (g_stat (path, &st) != 0 || !S_ISREG (st.st_mode))
            continue;

        if ((gint64) st.st_mtime < cutoff) {
            if (g_unlink (path) == 0)
                removed++;
            continue;
        }

        PruneEntry *e = g_new0 (PruneEntry, 1);
        e->path = g_steal_pointer (&path);
        e->mtime = st.st_mtime;
        e->size = st.st_size;
        total += st.st_size;
        g_ptr_array_add (entries, e);
    }

    if (total > CACHE_MAX_BYTES) {
        g_ptr_array_sort (entries, prune_entry_older_first);
        for (guint i = 0; i < entries->len && total > CACHE_MAX_BYTES; i++) {
            PruneEntry *e = g_ptr_array_index (entries, i);
            if (g_unlink (e->path) == 0) {
                total -= e->size;
                removed++;
            }
        }
    }

    g_mutex_unlock (&s_lock);

    if (removed)
        g_message ("[translate] Cache cleanup removed %u old translation(s)", removed);

    g_atomic_int_set (&s_prune_running, 0);
    return NULL;
}

static void
schedule_prune (void)
{
    if (!g_atomic_int_compare_and_exchange (&s_prune_running, 0, 1))
        return;

    GThread *thread = g_thread_try_new ("translate-cache-prune", prune_thread, NULL, NULL);
    if (thread)
        g_thread_unref (thread);
    else
        g_atomic_int_set (&s_prune_running, 0);
}

/* First use in a session prunes what expired while Evolution was closed. */
static void
ensure_pruned_once (void)
{
    static gsize done = 0;

    if (g_once_init_enter (&done)) {
        schedule_prune ();
        g_once_init_leave (&done, 1);
    }
}

/* ---- entry files ----------------------------------------------------------- */

/* Caller holds s_lock. Returns: (transfer full) or NULL when missing/unreadable. */
static JsonObject *
read_entry (const gchar *path)
{
    g_autofree gchar *contents = NULL;
    gsize length = 0;

    if (!g_file_get_contents (path, &contents, &length, NULL))
        return NULL;

    g_autoptr(JsonParser) parser = json_parser_new ();
    if (!json_parser_load_from_data (parser, contents, (gssize) length, NULL))
        return NULL;

    JsonNode *root = json_parser_get_root (parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT (root))
        return NULL;

    return json_object_ref (json_node_get_object (root));
}

/* Caller holds s_lock. Written atomically, readable only by the user. */
static gboolean
write_entry (const gchar *path, JsonObject *entry)
{
    g_autoptr(JsonNode) root = json_node_new (JSON_NODE_OBJECT);
    json_node_set_object (root, entry);

    g_autoptr(JsonGenerator) gen = json_generator_new ();
    json_generator_set_root (gen, root);
    gsize length = 0;
    g_autofree gchar *data = json_generator_to_data (gen, &length);

    g_autoptr(GError) error = NULL;
    if (!g_file_set_contents_full (path, data, (gssize) length,
                                   G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error)) {
        g_warning ("[translate] Cannot write translation cache: %s", error->message);
        return FALSE;
    }
    return TRUE;
}

/* ---- public API ------------------------------------------------------------ */

gchar *
translate_cache_message_key (CamelFolder *folder, const gchar *message_uid)
{
    if (!CAMEL_IS_FOLDER (folder) || !message_uid || !*message_uid)
        return NULL;

    CamelStore *store = camel_folder_get_parent_store (folder);
    const gchar *store_uid = store ? camel_service_get_uid (CAMEL_SERVICE (store)) : NULL;
    const gchar *full_name = camel_folder_get_full_name (folder);

    if (!store_uid || !full_name)
        return NULL;

    return g_strjoin ("\n", store_uid, full_name, message_uid, NULL);
}

gchar *
translate_cache_current_variant (void)
{
    g_autofree gchar *provider = translate_utils_get_provider_id ();
    g_autofree gchar *target = translate_utils_get_target_language ();
    g_autofree gchar *model = NULL;

    if (translate_utils_provider_is_llm (provider)) {
        GSettings *settings = translate_utils_get_settings ();
        g_autofree gchar *model_key = translate_utils_model_key (provider);
        if (settings)
            model = g_settings_get_string (settings, model_key);
    }

    return g_strdup_printf ("%s|%s|%s", provider, model ? model : "", target);
}

void
translate_cache_store (const gchar *message_key,
                       const gchar *variant,
                       const gchar *html)
{
    g_return_if_fail (message_key && variant && html);

    ensure_pruned_once ();
    if (!ensure_cache_dir ())
        return;

    g_autofree gchar *path = entry_path (message_key);
    g_auto(GStrv) parts = g_strsplit (message_key, "\n", 3);

    g_mutex_lock (&s_lock);

    JsonObject *entry = read_entry (path);
    if (!entry)
        entry = json_object_new ();

    json_object_set_int_member (entry, "version", 1);
    json_object_set_string_member (entry, "store", parts[0] ? parts[0] : "");
    json_object_set_string_member (entry, "folder", parts[0] && parts[1] ? parts[1] : "");
    json_object_set_string_member (entry, "uid", parts[0] && parts[1] && parts[2] ? parts[2] : "");

    JsonObject *translations = json_object_has_member (entry, "translations")
        ? json_object_get_object_member (entry, "translations") : NULL;
    if (!translations) {
        translations = json_object_new ();
        json_object_set_object_member (entry, "translations", translations); /* takes ownership */
    }
    json_object_set_string_member (translations, variant, html);
    json_object_set_string_member (entry, "last", variant);
    json_object_set_boolean_member (entry, "shown", TRUE);

    write_entry (path, entry);
    json_object_unref (entry);

    g_mutex_unlock (&s_lock);

    schedule_prune ();
}

gchar *
translate_cache_lookup (const gchar *message_key,
                        const gchar *variant,
                        gboolean only_if_shown)
{
    if (!message_key)
        return NULL;

    ensure_pruned_once ();

    g_autofree gchar *path = entry_path (message_key);
    gchar *result = NULL;

    g_mutex_lock (&s_lock);

    JsonObject *entry = read_entry (path);
    if (entry) {
        gboolean shown = json_object_get_boolean_member_with_default (entry, "shown", FALSE);
        const gchar *wanted = variant ? variant
            : json_object_get_string_member_with_default (entry, "last", NULL);
        JsonObject *translations = json_object_has_member (entry, "translations")
            ? json_object_get_object_member (entry, "translations") : NULL;

        if ((!only_if_shown || shown) && wanted && translations) {
            const gchar *html = json_object_get_string_member_with_default (translations, wanted, NULL);
            if (html)
                result = g_strdup (html);
        }
        json_object_unref (entry);
    }

    g_mutex_unlock (&s_lock);

    return result;
}

void
translate_cache_set_shown (const gchar *message_key,
                           const gchar *variant,
                           gboolean shown)
{
    if (!message_key)
        return;

    g_autofree gchar *path = entry_path (message_key);

    g_mutex_lock (&s_lock);

    JsonObject *entry = read_entry (path);
    if (entry) {
        gboolean was_shown = json_object_get_boolean_member_with_default (entry, "shown", FALSE);
        const gchar *last = json_object_get_string_member_with_default (entry, "last", NULL);

        if (was_shown != shown || (variant && g_strcmp0 (variant, last) != 0)) {
            json_object_set_boolean_member (entry, "shown", shown);
            if (variant)
                json_object_set_string_member (entry, "last", variant);
            write_entry (path, entry);
        }
        json_object_unref (entry);
    }

    g_mutex_unlock (&s_lock);
}

static void
on_folder_changed (CamelFolder *folder,
                   CamelFolderChangeInfo *changes,
                   gpointer user_data)
{
    GPtrArray *removed = changes ? camel_folder_change_info_get_removed_uids (changes) : NULL;
    guint deleted = 0;

    if (!removed || removed->len == 0)
        return;

    g_mutex_lock (&s_lock);

    for (guint i = 0; i < removed->len; i++) {
        g_autofree gchar *key = translate_cache_message_key (folder, g_ptr_array_index (removed, i));
        if (!key)
            continue;

        g_autofree gchar *path = entry_path (key);
        if (g_unlink (path) == 0)
            deleted++;
    }

    g_mutex_unlock (&s_lock);

    if (deleted)
        g_message ("[translate] Deleted %u cached translation(s) of messages removed from %s",
                   deleted, camel_folder_get_full_name (folder));
}

void
translate_cache_watch_folder (CamelFolder *folder)
{
    if (!CAMEL_IS_FOLDER (folder))
        return;

    if (g_object_get_data (G_OBJECT (folder), WATCHED_FOLDER_KEY))
        return;

    g_object_set_data (G_OBJECT (folder), WATCHED_FOLDER_KEY, GINT_TO_POINTER (1));
    g_signal_connect (folder, "changed", G_CALLBACK (on_folder_changed), NULL);
}
