/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Translate DOM helpers - Manages DOM state during translation
 *
 * This module handles:
 * - Storing original message state before translation
 * - Applying translated HTML to the display
 * - Restoring original messages
 * - Detecting message changes to clear stale translations
 * - Keeping translations in the disk cache (translate-cache.c) and showing
 *   them again when the user returns to a message left translated
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <glib.h>
#include <gtk/gtk.h>
#include <mail/e-mail-reader.h>
#include <mail/e-mail-view.h>
#include <mail/e-mail-paned-view.h>
#include <mail/e-mail-display.h>
#include <e-util/e-util.h>

#include "translate-dom.h"
#include "translate-cache.h"

/* Internal state structure to track original message */
typedef struct {
    EMailPartList *original_part_list;
    CamelMimeMessage *original_message;
    gchar *original_message_uid;
    gchar *message_key;        /* translate-cache key, NULL without a folder */
} DomState;

/* Global state table: EMailDisplay* → DomState* */
static GHashTable *s_states;

/* Free a DomState structure */
static void
free_dom_state (gpointer data)
{
    DomState *st = data;
    if (st) {
        g_clear_object (&st->original_part_list);
        g_clear_object (&st->original_message);
        g_free (st->original_message_uid);
        g_free (st->message_key);
        g_free (st);
    }
}

static void
ensure_state_table (void)
{
    if (!s_states) {
        s_states = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL, free_dom_state);
    }
}

/* Extract EMailDisplay from EShellView */
static EMailDisplay *
get_display_from_shell_view (EShellView *shell_view)
{
    EShellContent *shell_content;
    EMailView *mail_view = NULL;
    shell_content = e_shell_view_get_shell_content (shell_view);
    g_object_get (shell_content, "mail-view", &mail_view, NULL);
    if (!mail_view)
        return NULL;
    EMailDisplay *display = e_mail_reader_get_mail_display (E_MAIL_READER (mail_view));
    g_object_unref (mail_view);
    return display;
}

/* Extract EMailDisplay from EMailReader */
static EMailDisplay *
get_display_from_reader (EMailReader *reader)
{
    return e_mail_reader_get_mail_display (reader);
}

/* Get the current message UID from a display's part list */
static const gchar *
get_current_uid (EMailDisplay *display)
{
    EMailPartList *pl = e_mail_display_get_part_list (display);
    return pl ? e_mail_part_list_get_message_uid (pl) : NULL;
}

/* translate-cache key of the message in the display, NULL when it has none */
static gchar *
get_current_message_key (EMailDisplay *display)
{
    EMailPartList *pl = display ? e_mail_display_get_part_list (display) : NULL;
    if (!pl)
        return NULL;
    return translate_cache_message_key (e_mail_part_list_get_folder (pl),
                                        e_mail_part_list_get_message_uid (pl));
}

/* ============================================================================
 * INTERNAL HELPER FUNCTIONS
 * ============================================================================ */

/* Wraps translator output in a minimal HTML document with explicit
 * color-scheme so the rendered translation stays readable. Without this,
 * e_web_view_load_string() loads the content raw and WebKit applies its
 * user-agent stylesheet — which under a dark desktop theme picks a dark
 * background, turning white emails black after translation. Evolution's
 * regular formatter pipeline applies webview.css separately; load_string
 * bypasses it. */
static gchar *
wrap_translated_for_webview (const gchar *html)
{
    /* Many newsletters carry their own dark-mode CSS: @media (prefers-color-scheme:
     * dark) rules or `color-scheme: light dark`. Those rules come after our <style>
     * and won, so under a dark desktop theme the translation switched to the mail's
     * dark variant (unreadable when the mail also pins a dark text colour, B006).
     * Disable the dark media queries (an unknown value never matches) and force the
     * light scheme with !important. Mails that are dark by design (inline styles)
     * keep their look. */
    static GRegex *dark_query = NULL;
    if (g_once_init_enter (&dark_query)) {
        GRegex *re = g_regex_new ("prefers-color-scheme\\s*:\\s*dark",
                                  G_REGEX_CASELESS | G_REGEX_OPTIMIZE, 0, NULL);
        g_once_init_leave (&dark_query, re);
    }
    g_autofree gchar *light_only = html && dark_query
        ? g_regex_replace_literal (dark_query, html, -1, 0,
                                   "prefers-color-scheme: no-dark-in-translation", 0, NULL)
        : NULL;

    return g_strdup_printf (
        "<!DOCTYPE html>\n"
        "<html>\n"
        "<head>\n"
        "<meta charset=\"utf-8\">\n"
        "<meta name=\"color-scheme\" content=\"only light\">\n"
        "<style>\n"
        ":root { color-scheme: only light !important; }\n"
        "html, body { background: #ffffff; color: #000000; }\n"
        /* e-web-view.js gives a top-level <body> without a class attribute
         * the theme classes below, whose rules carry the desktop theme
         * colours (dark under a dark theme) and beat the plain `body` rule
         * on specificity (B006). Win them back with body.<class>; a mail's
         * own inline body style still wins over this. */
        "body.-e-web-view-background-color { background-color: #ffffff; color-scheme: only light; }\n"
        "body.-e-web-view-text-color { color: #000000; }\n"
        "body { padding: 8px; }\n"
        "</style>\n"
        "</head>\n"
        "<body>%s</body>\n"
        "</html>",
        light_only ? light_only : (html ? html : ""));
}

/**
 * show_translation_internal:
 *
 * Shows translated HTML in a display and records the translated state.
 * Uses e_web_view_load_string() which fully replaces the web view content.
 * Storing the translation is the caller's business (translate-cache).
 */
static void
show_translation_internal (EMailDisplay *display,
                           const gchar *translated_html,
                           gboolean verbose_logging)
{
    ensure_state_table ();
    if (!display) return;

    EMailPartList *current_part_list = e_mail_display_get_part_list (display);
    const gchar *current_uid = get_current_uid (display);

    DomState *existing_state = g_hash_table_lookup (s_states, display);

    /* If state exists but it's for a different message, clear it first */
    if (existing_state) {
        gboolean is_same_message = FALSE;
        if (current_uid && existing_state->original_message_uid) {
            is_same_message = (g_strcmp0 (current_uid, existing_state->original_message_uid) == 0);
        }

        if (!is_same_message) {
            g_message ("[translate] Clearing old translation state for different message");
            g_hash_table_remove (s_states, display);
            existing_state = NULL;
        }
    }

    /* Create new state if needed */
    if (!existing_state) {
        DomState *st = g_new0 (DomState, 1);
        st->original_part_list = current_part_list;
        if (st->original_part_list) {
            g_object_ref (st->original_part_list);
            if (current_uid) {
                st->original_message_uid = g_strdup (current_uid);
            }
        }
        st->message_key = get_current_message_key (display);
        g_hash_table_insert (s_states, display, st);

        if (verbose_logging) {
            g_message ("[translate] Created new translation state for message UID: %s",
                       current_uid ? current_uid : "(none)");
        }
    }

    /* Wrap the raw translation in a minimal HTML document with explicit
     * color-scheme: light so a dark desktop theme doesn't repaint the
     * mail dark via WebKit's UA stylesheet (see wrap_translated_for_webview).
     * The cache stores the unwrapped translation. */
    g_autofree gchar *wrapped = wrap_translated_for_webview (translated_html);
    e_web_view_load_string (E_WEB_VIEW (display), wrapped);

    if (verbose_logging) {
        g_message ("[translate] Applied translated content (%zu bytes raw, %zu bytes wrapped) to preview",
                   translated_html ? strlen (translated_html) : 0UL,
                   wrapped ? strlen (wrapped) : 0UL);
    }
}

/**
 * restore_original_internal:
 *
 * Restores the original message. The translation stays in the cache, marked
 * as not shown, so the message opens in the original next time and pressing
 * Translate again shows it without a new request (#9).
 */
static void
restore_original_internal (EMailDisplay *display,
                           EMailReader *reader,
                           EShellView *shell_view)
{
    ensure_state_table ();
    if (!display) return;

    DomState *st = g_hash_table_lookup (s_states, display);
    if (!st) return;

    translate_cache_set_shown (st->message_key, NULL, FALSE);

    /* Force reload of the original message */
    if (st->original_part_list) {
        e_mail_display_set_part_list (display, st->original_part_list);
        e_mail_display_load (display, NULL);

        if (reader) {
            e_mail_reader_reload (reader);
        } else if (shell_view) {
            EShellContent *shell_content = e_shell_view_get_shell_content (shell_view);
            EMailView *mail_view = NULL;
            g_object_get (shell_content, "mail-view", &mail_view, NULL);
            if (mail_view && E_IS_MAIL_READER (mail_view)) {
                e_mail_reader_reload (E_MAIL_READER (mail_view));
            }
            if (mail_view)
                g_object_unref (mail_view);
        }
    }

    g_hash_table_remove (s_states, display);
    g_message ("[translate] Restored original content");
}

static gboolean
is_translated_internal (EMailDisplay *display)
{
    ensure_state_table ();
    if (!display) return FALSE;
    return g_hash_table_contains (s_states, display);
}

/* ============================================================================
 * SHOWING A TRANSLATION AGAIN WHEN THE USER RETURNS TO A MESSAGE (#9)
 * ============================================================================ */

#define WATCHED_DISPLAY_KEY "translate-dom-watched"
#define PENDING_IDLE_KEY    "translate-dom-pending-idle"

/* Runs once Evolution has started loading the newly selected message: when
 * the message was left translated, show the stored translation instead (no
 * request, no cost). Also starts watching the message's folder, so deleting
 * the message deletes its translations. */
static gboolean
auto_apply_idle_cb (gpointer user_data)
{
    GWeakRef *ref = user_data;
    g_autoptr(GObject) display_obj = g_weak_ref_get (ref);
    EMailDisplay *display = display_obj ? E_MAIL_DISPLAY (display_obj) : NULL;

    if (!display)
        return G_SOURCE_REMOVE;

    g_object_set_data (G_OBJECT (display), PENDING_IDLE_KEY, NULL);

    EMailPartList *pl = e_mail_display_get_part_list (display);
    if (!pl)
        return G_SOURCE_REMOVE;

    translate_cache_watch_folder (e_mail_part_list_get_folder (pl));

    /* A new part list means Evolution is loading the original: any translated
     * state of this display is stale now. */
    ensure_state_table ();
    g_hash_table_remove (s_states, display);

    g_autofree gchar *key = get_current_message_key (display);
    g_autofree gchar *html = translate_cache_lookup (key, NULL, TRUE);
    if (html) {
        g_message ("[translate] Showing stored translation of UID %s",
                   e_mail_part_list_get_message_uid (pl));
        show_translation_internal (display, html, FALSE);
    }

    return G_SOURCE_REMOVE;
}

static void
weak_ref_free (gpointer data)
{
    g_weak_ref_clear (data);
    g_free (data);
}

/* Evolution sets the part list and starts loading it right away; the idle runs
 * after that, so our load replaces Evolution's. */
static void
schedule_auto_apply (EMailDisplay *display)
{
    if (g_object_get_data (G_OBJECT (display), PENDING_IDLE_KEY))
        return;

    GWeakRef *ref = g_new0 (GWeakRef, 1);
    g_weak_ref_init (ref, display);
    g_object_set_data (G_OBJECT (display), PENDING_IDLE_KEY, GINT_TO_POINTER (1));
    g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, auto_apply_idle_cb, ref, weak_ref_free);
}

static void
on_part_list_notify (GObject *object, GParamSpec *pspec, gpointer user_data)
{
    schedule_auto_apply (E_MAIL_DISPLAY (object));
}

static void
watch_display (EMailDisplay *display)
{
    if (!display || g_object_get_data (G_OBJECT (display), WATCHED_DISPLAY_KEY))
        return;

    g_object_set_data (G_OBJECT (display), WATCHED_DISPLAY_KEY, GINT_TO_POINTER (1));
    g_signal_connect (display, "notify::part-list", G_CALLBACK (on_part_list_notify), NULL);

    /* The message shown right now was loaded before we started watching. */
    if (e_mail_display_get_part_list (display))
        schedule_auto_apply (display);
}

/**
 * clear_if_message_changed_internal:
 *
 * Clears stale translation state when the displayed message changes.
 */
static void
clear_if_message_changed_internal (EMailDisplay *display)
{
    ensure_state_table ();
    if (!display) return;

    watch_display (display);

    DomState *existing_state = g_hash_table_lookup (s_states, display);
    if (!existing_state) return;

    const gchar *current_uid = get_current_uid (display);

    gboolean is_same_message = FALSE;
    if (current_uid && existing_state->original_message_uid) {
        is_same_message = (g_strcmp0 (current_uid, existing_state->original_message_uid) == 0);
    }

    if (!is_same_message) {
        g_message ("[translate] Message changed (stored: %s, current: %s) - clearing stale state",
                   existing_state->original_message_uid ? existing_state->original_message_uid : "(none)",
                   current_uid ? current_uid : "(none)");
        g_hash_table_remove (s_states, display);
    }
}

/**
 * has_cached_translation_internal:
 *
 * Checks if the current message has a stored translation made with the
 * current provider, model and target language. If so, shows it instantly
 * and returns TRUE. A different provider translates anew.
 */
static gboolean
has_cached_translation_internal (EMailDisplay *display)
{
    if (!display) return FALSE;

    g_autofree gchar *key = get_current_message_key (display);
    if (!key) return FALSE;

    g_autofree gchar *variant = translate_cache_current_variant ();
    g_autofree gchar *cached = translate_cache_lookup (key, variant, FALSE);
    if (!cached) return FALSE;

    g_message ("[translate] Applying cached translation for UID: %s", get_current_uid (display));
    translate_cache_set_shown (key, variant, TRUE);
    show_translation_internal (display, cached, FALSE);
    return TRUE;
}

/* ============================================================================
 * TRANSLATION REQUESTS
 * ============================================================================ */

struct _TranslateDomRequest {
    GWeakRef display;
    gchar *message_uid;
    gchar *message_key;
    gchar *variant;
};

static TranslateDomRequest *
request_new (EMailDisplay *display)
{
    TranslateDomRequest *req = g_new0 (TranslateDomRequest, 1);

    g_weak_ref_init (&req->display, display);
    if (display) {
        watch_display (display);
        req->message_uid = g_strdup (get_current_uid (display));
        req->message_key = get_current_message_key (display);
    }
    req->variant = translate_cache_current_variant ();
    return req;
}

void
translate_dom_request_finish (TranslateDomRequest *req,
                              const gchar *translated_html)
{
    g_return_if_fail (req != NULL);

    if (!translated_html)
        return;

    /* Stored under the message the request came from, even when the user
     * has moved on: coming back shows it without paying again. */
    if (req->message_key)
        translate_cache_store (req->message_key, req->variant, translated_html);

    g_autoptr(GObject) display_obj = g_weak_ref_get (&req->display);
    EMailDisplay *display = display_obj ? E_MAIL_DISPLAY (display_obj) : NULL;
    if (!display)
        return;

    if (g_strcmp0 (get_current_uid (display), req->message_uid) != 0) {
        g_message ("[translate] Translation of UID %s finished after the message was left; stored, not shown",
                   req->message_uid ? req->message_uid : "(none)");
        return;
    }

    show_translation_internal (display, translated_html, TRUE);
}

void
translate_dom_request_free (TranslateDomRequest *req)
{
    if (!req)
        return;
    g_weak_ref_clear (&req->display);
    g_free (req->message_uid);
    g_free (req->message_key);
    g_free (req->variant);
    g_free (req);
}

/* ============================================================================
 * PUBLIC API - SHELL VIEW VARIANTS
 * ============================================================================ */

TranslateDomRequest *
translate_dom_request_new (EShellView *shell_view)
{
    return request_new (get_display_from_shell_view (shell_view));
}

void
translate_dom_restore_original (EShellView *shell_view)
{
    EMailDisplay *display = get_display_from_shell_view (shell_view);
    restore_original_internal (display, NULL, shell_view);
}

gboolean
translate_dom_is_translated (EShellView *shell_view)
{
    EMailDisplay *display = get_display_from_shell_view (shell_view);
    return is_translated_internal (display);
}

void
translate_dom_clear_if_message_changed (EShellView *shell_view)
{
    EMailDisplay *display = get_display_from_shell_view (shell_view);
    clear_if_message_changed_internal (display);
}

gboolean
translate_dom_apply_cached (EShellView *shell_view)
{
    EMailDisplay *display = get_display_from_shell_view (shell_view);
    return has_cached_translation_internal (display);
}

/* ============================================================================
 * PUBLIC API - READER VARIANTS
 * ============================================================================ */

TranslateDomRequest *
translate_dom_request_new_reader (EMailReader *reader)
{
    return request_new (get_display_from_reader (reader));
}

void
translate_dom_restore_original_reader (EMailReader *reader)
{
    EMailDisplay *display = get_display_from_reader (reader);
    restore_original_internal (display, reader, NULL);
}

gboolean
translate_dom_is_translated_reader (EMailReader *reader)
{
    EMailDisplay *display = get_display_from_reader (reader);
    return is_translated_internal (display);
}

void
translate_dom_clear_if_message_changed_reader (EMailReader *reader)
{
    EMailDisplay *display = get_display_from_reader (reader);
    clear_if_message_changed_internal (display);
}

gboolean
translate_dom_apply_cached_reader (EMailReader *reader)
{
    EMailDisplay *display = get_display_from_reader (reader);
    return has_cached_translation_internal (display);
}
