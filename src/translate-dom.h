/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Translate DOM helpers - apply translated HTML to preview and manage state */

#ifndef TRANSLATE_DOM_H
#define TRANSLATE_DOM_H

#include <shell/e-shell-view.h>
#include <mail/e-mail-reader.h>

G_BEGIN_DECLS

/* A translation request: remembers which message it was made for and with
 * which provider/model/target, so the result is stored under that message and
 * shown only if the user is still on it. */
typedef struct _TranslateDomRequest TranslateDomRequest;

TranslateDomRequest *translate_dom_request_new        (EShellView *shell_view);
TranslateDomRequest *translate_dom_request_new_reader (EMailReader *reader);
void                 translate_dom_request_finish     (TranslateDomRequest *req,
                                                       const gchar *translated_html);
void                 translate_dom_request_free       (TranslateDomRequest *req);

/* Toggle back to original content; the translation stays stored. */
void translate_dom_restore_original (EShellView *shell_view);

/* Returns TRUE if the current preview is showing a translated version. */
gboolean translate_dom_is_translated (EShellView *shell_view);

/* Reader variants for browser windows */
void     translate_dom_restore_original_reader (EMailReader *reader);
gboolean translate_dom_is_translated_reader (EMailReader *reader);

/* Clear translation state if the displayed message has changed. Also starts
 * watching the display, so a message left translated shows its stored
 * translation when the user comes back to it. */
void     translate_dom_clear_if_message_changed (EShellView *shell_view);
void     translate_dom_clear_if_message_changed_reader (EMailReader *reader);

/* Check cache and apply instantly if a previous translation exists.
 * Returns TRUE if a cached translation was applied. */
gboolean translate_dom_apply_cached (EShellView *shell_view);
gboolean translate_dom_apply_cached_reader (EMailReader *reader);

G_END_DECLS

#endif /* TRANSLATE_DOM_H */
