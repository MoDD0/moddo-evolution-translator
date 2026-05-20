# Changelog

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
