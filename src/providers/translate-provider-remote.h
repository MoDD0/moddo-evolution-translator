/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Remote providers: LLMs (Anthropic, OpenAI, OpenRouter, custom) and DeepL */
#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define TRANSLATE_TYPE_PROVIDER_REMOTE (translate_provider_remote_get_type ())
G_DECLARE_FINAL_TYPE (TranslateProviderRemote, translate_provider_remote,
                      TRANSLATE, PROVIDER_REMOTE, GObject)

void translate_provider_remote_type_register (GTypeModule *type_module);

/* Registers one provider ID per remote service, all served by this type */
void translate_provider_remote_register_all (void);

G_END_DECLS
