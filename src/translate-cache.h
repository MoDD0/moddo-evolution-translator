/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Translate cache - translations kept on disk between sessions (#9)
 *
 * One JSON file per message in ~/.cache/evolution-translate/ (directory 0700,
 * files 0600). A message is identified by its account (store uid), folder
 * (full name) and message UID; the file holds one translation per variant
 * (provider|model|target language) plus whether the message was left
 * translated. Entries untouched for 30 days go, and the oldest ones when the
 * cache grows over 100 MB. When a message disappears from a folder Evolution
 * watches, its translations are deleted with it. */

#ifndef TRANSLATE_CACHE_H
#define TRANSLATE_CACHE_H

#include <glib.h>
#include <camel/camel.h>

G_BEGIN_DECLS

/* Key of a message: "store uid\nfolder full name\nmessage uid".
 * Returns: (transfer full) or NULL when the message has no folder or store
 * (e.g. an .eml file opened from disk). */
gchar *translate_cache_message_key (CamelFolder *folder, const gchar *message_uid);

/* Variant of a translation made with the current settings:
 * "provider|model|target" (model empty for providers without one).
 * Returns: (transfer full) */
gchar *translate_cache_current_variant (void);

/* Stores @html as the @variant translation of the message and marks the
 * message as shown translated. */
void translate_cache_store (const gchar *message_key,
                            const gchar *variant,
                            const gchar *html);

/* Translation of the message: the @variant one, or with @variant NULL the one
 * shown last. With @only_if_shown, NULL unless the message was left
 * translated. Returns: (transfer full) or NULL. */
gchar *translate_cache_lookup (const gchar *message_key,
                               const gchar *variant,
                               gboolean only_if_shown);

/* Remembers whether the message is shown translated (TRUE) or in the original;
 * with @variant non-NULL it also becomes the one shown last. No-op when the
 * message has no stored translation. */
void translate_cache_set_shown (const gchar *message_key,
                                const gchar *variant,
                                gboolean shown);

/* Deletes every translation of messages removed from @folder from now on
 * (watching it once is enough, repeated calls do nothing). */
void translate_cache_watch_folder (CamelFolder *folder);

G_END_DECLS

#endif /* TRANSLATE_CACHE_H */
