# Changelog

## 1.3.0 — LLM providers and DeepL
- **New providers**: DeepL, Anthropic (Claude), OpenAI, OpenRouter, and any
  OpenAI-compatible endpoint (LM Studio, Ollama, vLLM, LiteLLM …).
  All text of a message is sent in one request and put back into the
  original HTML, so the layout is preserved.
- **Settings dialog**: per-provider API key, endpoint URL (custom provider),
  model picker loaded from the provider's API (custom model IDs allowed), and
  an editable system prompt shared by all LLM providers, with
  "Reset to default". `{target}` is replaced with the target language.
- **API keys in the desktop keyring**: stored through the same Secret
  Service store Evolution uses for account passwords (GNOME Keyring,
  KWallet, KeePassXC …), never in GSettings.
- **OpenRouter cost and credit**: after each translation an info bar shows
  what the translation cost (the credits OpenRouter actually charged) and how
  much credit is left on the account, or on the key's own budget when that
  runs out first. Other providers do not offer this: DeepL counts characters,
  and Anthropic and OpenAI have no balance endpoint for regular API keys.
- **Translations are remembered**: translations are kept on disk
  (`~/.cache/evolution-translate/`, directory 0700, files 0600), one entry per
  message with one translation per provider, model and target language.
  A message left translated opens translated again, also after a restart,
  without a new request. Toggling back to the original no longer throws the
  translation away; the message then opens in the original until you press
  Translate again, which shows the stored translation instantly. Another
  provider or model translates anew. Deleting a message (or moving it to
  another folder) deletes its translations; entries go after 30 days, the
  oldest ones above 100 MB.
- **Fix**: a translation that finished after you had already moved to another
  message was shown in (and attributed to) that other message. It is now
  stored under the message it was made for and shown only there.
- **Visible errors**: a failed translation (invalid key, unknown model,
  unreachable endpoint) now shows an error bar in Evolution instead of
  failing silently.
- **Reliable long mails**: every text segment carries an id and answers are
  matched by id. If a model merges or drops segments, the missing ones are
  asked for again in a second request; anything still missing stays in the
  original language instead of failing the whole translation.
- **Evolution 3.62.1 / 3.62.2**: builds without changes; a rebuild is needed
  after the `libcamel`/`libedataserver` soname bump.
- **Fix**: the module now carries a RUNPATH to Evolution's private library
  directory (`/usr/lib/evolution`). Before, it loaded only when another module
  had pulled those libraries in first, so an Evolution upgrade that changed the
  load order left the plugin unloaded.
- **Fix**: translated mail could turn dark (and unreadable when the mail pins a
  dark text colour) under dark desktop themes. Evolution gives the message
  view its theme colours and some newsletters ship their own dark-mode CSS;
  the translation view now keeps a light background in both cases. Mails that
  are dark by design (inline styles) keep their look.
- **Fix**: the plugin now runs the helper scripts from the prefix it was
  installed to; older copies in `/usr/share` could shadow a newer
  `make install` into `/usr/local`. `make install` also compiles the
  GSettings schemas in its prefix.
- New Python dependencies: `anthropic`, `openai`, `deepl`
  (`evolution-translate-setup` installs them).

## 1.2.2 — Translated mail readable under dark desktop themes
- **Dark-mode readability fix**: On systems running a dark GTK theme
  (KDE Breeze Dark, GNOME's dark preference, etc.), translated mails used
  to switch to a dark background while the original mail stayed light —
  hurting readability. The translator output is now wrapped in a minimal
  HTML document with an explicit `color-scheme: light` and a white
  background before being loaded into the message view, so the rendered
  translation no longer falls through to WebKit's dark user-agent
  stylesheet. Mails whose own design carries explicit styling
  (e.g. dark-themed newsletters) keep their look — only mails with no
  color hints of their own are affected. This was a long-standing
  readability issue inherited from the upstream project; it was never
  fixed there.

## 1.2.1 — Evolution 3.60 verified, optional CPU quantization
- **Evolution 3.60.1 verified**: builds and runs unchanged against the
  3.60 series on Manjaro. No EUI / EUIManager API changes were needed
  on top of the 3.56 baseline.
- **Optional `ARGOS_COMPUTE_TYPE` env var**: users can now opt into
  ctranslate2 quantization (e.g. `int8`, `int8_float32`) for noticeably
  faster CPU translation. Default behavior is unchanged (argos picks
  `auto`). Invalid values are rejected with a warning and fall back to
  the argos default — they no longer crash deep inside ctranslate2.
  Set in your shell or in Evolution's launcher, e.g.
  `ARGOS_COMPUTE_TYPE=int8 evolution`.

## 1.2.0 — first release as Moddo Evolution Translator
- **Toolbar button**: Translate action now appears directly in the mail toolbar
  with a `translate-symbolic` icon, next to Reply/Forward buttons.
- **Custom keyboard shortcut**: Shortcut for the Translate action is now
  configurable via the Translate Settings dialog. Change takes effect after
  restarting Evolution.
- **Project renamed** to Moddo Evolution Translator — forked from
  [costantinoai/evolution-mail-translate](https://github.com/costantinoai/evolution-mail-translate)
  and maintained independently. The rename was prompted by the upstream project
  independently tagging their own v1.2.0 with different content, making a
  distinct identity necessary to avoid confusion.
- **Evolution ≥ 3.56 compatibility**: Full support for the new EUIManager /
  EUIAction API that replaced GtkUIManager in Evolution 3.56. Plugin now works
  on both legacy (< 3.56) and modern Evolution builds.
- **Bug fixes**: Resolved issues #4, #5, #6 and merged upstream PR #3
  (translation status messages, stale state handling, and other stability fixes).
- **Manjaro / Arch installation guide** added to README.
- **ArgosTranslate on Python 3.14**: Fixed crash caused by spacy/pydantic
  import error; uninstalling spacy from the venv resolves the issue.

## 1.0.0
- Initial public release of Evolution Translation Extension.
- ArgosTranslate offline translation with HTML preservation.
- Per-user Python environment via `evolution-translate-setup`.
- Debian packaging and build scripts.
