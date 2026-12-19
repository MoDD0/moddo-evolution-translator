#!/usr/bin/env python3
"""
remote_providers.py
Translation through remote APIs that accept many text segments per request:
LLM providers (Anthropic, OpenAI, OpenRouter, any OpenAI-compatible endpoint)
and DeepL.

The message is split into text segments (HTML text nodes, or lines of plain
text). All segments go to the provider in as few requests as possible and the
translations are put back in place, so the HTML structure is never touched.

With OpenRouter the result also carries a "notice": the cost of the
translation and the credit left, shown by the plugin as an info bar.

Configuration comes from environment variables set by the Evolution plugin:
  TRANSLATE_API_KEY        API key (empty: the SDK's own lookup, e.g.
                           ANTHROPIC_API_KEY or an `ant auth login` profile)
  TRANSLATE_MODEL          model ID (LLM providers)
  TRANSLATE_BASE_URL       endpoint URL (custom OpenAI-compatible provider)
  TRANSLATE_SYSTEM_PROMPT  system prompt; "{target}" becomes the language name
"""

import json
import os
import re
import urllib.request
from typing import Callable, List, Optional, Tuple

LLM_PROVIDERS = ("anthropic", "openai", "openrouter", "custom")
REMOTE_PROVIDERS = LLM_PROVIDERS + ("deepl",)

DEFAULT_MODELS = {
    "anthropic": "claude-haiku-5-5",
    "openai": "gpt-5.6-luna",
    "openrouter": "anthropic/claude-haiku-5.5",
    "custom": "",
}

DEFAULT_CUSTOM_BASE_URL = "http://localhost:1234/v1"
OPENROUTER_BASE_URL = "https://openrouter.ai/api/v1"
APP_NAME = "Moddo Evolution Translator"

# Used only when the plugin passes no prompt (e.g. running the runner by hand).
FALLBACK_SYSTEM_PROMPT = (
    "You are a professional translator of e-mail messages. "
    "Translate the text into {target}. Keep the meaning, tone and register. "
    "Do not translate URLs, e-mail addresses, code, file names or product names."
)

# Appended by the code, not editable: the plugin relies on this exchange format.
PROTOCOL_INSTRUCTIONS = (
    "\n\nInput format: a JSON object whose \"segments\" list holds the text "
    "segments of one e-mail in reading order, each as {\"id\": number, \"text\": string}. "
    "Segments may be fragments of one sentence split by formatting (links, bold text).\n"
    "Output format: a JSON object {\"translations\": [{\"id\": number, \"text\": string}, ...]} "
    "with exactly one entry for every input id. Never merge or split segments: when a "
    "sentence spans several segments, translate each fragment in place so that the "
    "fragments read correctly when joined back together. A segment with nothing to "
    "translate is returned unchanged. Output only the JSON object."
)

LANGUAGE_NAMES = {
    "en": "English", "es": "Spanish", "fr": "French", "de": "German",
    "it": "Italian", "pt": "Portuguese", "nl": "Dutch", "sv": "Swedish",
    "da": "Danish", "no": "Norwegian", "fi": "Finnish", "pl": "Polish",
    "ru": "Russian", "uk": "Ukrainian", "cs": "Czech", "sk": "Slovak",
    "hu": "Hungarian", "ro": "Romanian", "bg": "Bulgarian", "el": "Greek",
    "tr": "Turkish", "ar": "Arabic", "he": "Hebrew", "hi": "Hindi",
    "ja": "Japanese", "ko": "Korean", "zh": "Chinese",
}

# DeepL wants a regional variant for these targets.
DEEPL_TARGETS = {"en": "EN-US", "pt": "PT-PT", "zh": "ZH-HANS", "no": "NB"}

# Tags whose text content must never be translated
SKIP_TAGS = frozenset({
    "style", "script", "code", "pre", "kbd", "samp", "var",
    "svg", "math", "textarea", "noscript",
})

# Limits per request, so long messages are split into several requests
CHUNK_MAX_CHARS = 12000
CHUNK_MAX_SEGMENTS = 200


class TranslationError(Exception):
    """A user-facing error: the message is shown in Evolution."""


def language_name(code: str) -> str:
    name = LANGUAGE_NAMES.get(code)
    return f"{name} ({code})" if name else code


def _worth_translating(text: str) -> bool:
    cleaned = text.strip()
    if len(cleaned) < 2:
        return False
    if re.match(r"^[\d\s\W]+$", cleaned):
        return False
    lowered = cleaned.lower()
    if " " not in cleaned and any(x in lowered for x in ("http://", "https://", "mailto:", "@", "www.")):
        return False
    return True


def _chunks(items: List[str]) -> List[List[int]]:
    """Group segment indices into chunks within the per-request limits."""
    chunks, current, size = [], [], 0
    for i, text in enumerate(items):
        if current and (size + len(text) > CHUNK_MAX_CHARS or len(current) >= CHUNK_MAX_SEGMENTS):
            chunks.append(current)
            current, size = [], 0
        current.append(i)
        size += len(text)
    if current:
        chunks.append(current)
    return chunks


def translate_segments(text: str, is_html: bool,
                       translate_batch: Callable[[List[str]], List[str]],
                       log: Callable[[str], None] = lambda _m: None) -> str:
    """Split the message into segments, translate them in batches, put them back."""
    if is_html:
        from bs4 import BeautifulSoup
        from bs4.element import NavigableString, Comment, Doctype

        soup = BeautifulSoup(text, "html.parser")
        nodes = []

        def walk(element):
            if isinstance(element, NavigableString):
                if isinstance(element, (Comment, Doctype)):
                    return
                if element.parent is not None and element.parent.name in SKIP_TAGS:
                    return
                if _worth_translating(str(element)):
                    nodes.append(element)
            elif hasattr(element, "children"):
                for child in list(element.children):
                    walk(child)

        walk(soup)
        originals = [str(n) for n in nodes]
    else:
        lines = text.split("\n")
        line_idx = [i for i, line in enumerate(lines) if _worth_translating(line)]
        originals = [lines[i] for i in line_idx]

    if not originals:
        return text

    stripped = [s.strip() for s in originals]
    translated = list(stripped)
    for chunk in _chunks(stripped):
        batch = [stripped[i] for i in chunk]
        log(f"Translating chunk of {len(batch)} segments ({sum(map(len, batch))} chars)")
        result = translate_batch(batch)
        for i, value in zip(chunk, result):
            translated[i] = value

    def with_whitespace(orig: str, new: str) -> str:
        lead = orig[:len(orig) - len(orig.lstrip())]
        trail = orig[len(orig.rstrip()):]
        return lead + new.strip() + trail

    if is_html:
        from bs4.element import NavigableString
        for node, orig, new in zip(nodes, originals, translated):
            node.replace_with(NavigableString(with_whitespace(orig, new)))
        return str(soup)

    for i, orig, new in zip(line_idx, originals, translated):
        lines[i] = with_whitespace(orig, new)
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# LLM providers
# ---------------------------------------------------------------------------

def _system_prompt(target: str) -> str:
    prompt = os.environ.get("TRANSLATE_SYSTEM_PROMPT", "").strip() or FALLBACK_SYSTEM_PROMPT
    return prompt.replace("{target}", language_name(target)) + PROTOCOL_INSTRUCTIONS


def _parse_translations(content: str) -> dict:
    """Return {id: text} from the model's answer."""
    content = content.strip()
    # Some models wrap the JSON in a Markdown code fence despite the instructions
    fence = re.match(r"^```(?:json)?\s*(.*?)\s*```$", content, re.DOTALL)
    if fence:
        content = fence.group(1)
    start, end = content.find("{"), content.rfind("}")
    if start == -1 or end == -1:
        raise ValueError("response contains no JSON object")
    items = json.loads(content[start:end + 1]).get("translations")
    if not isinstance(items, list):
        raise ValueError("response has no 'translations' list")
    result = {}
    for item in items:
        if isinstance(item, dict) and isinstance(item.get("text"), str):
            try:
                result[int(item.get("id"))] = item["text"]
            except (TypeError, ValueError):
                continue
    return result


def _api_key(env_fallback: Optional[str] = None) -> Optional[str]:
    key = os.environ.get("TRANSLATE_API_KEY", "").strip()
    if key:
        return key
    if env_fallback:
        return os.environ.get(env_fallback, "").strip() or None
    return None


def _model(provider: str) -> str:
    model = os.environ.get("TRANSLATE_MODEL", "").strip() or DEFAULT_MODELS.get(provider, "")
    if not model:
        raise TranslationError("No model selected. Choose a model in Translate Settings.")
    return model


def _anthropic_client():
    import anthropic
    key = _api_key()
    # Without a key the SDK resolves ANTHROPIC_API_KEY or an `ant auth login` profile
    return anthropic.Anthropic(api_key=key, timeout=120.0) if key else anthropic.Anthropic(timeout=120.0)


def _openai_client(provider: str):
    import openai
    if provider == "openai":
        key = _api_key("OPENAI_API_KEY")
        if not key:
            raise TranslationError("OpenAI API key is missing. Enter it in Translate Settings.")
        return openai.OpenAI(api_key=key, timeout=120.0)
    if provider == "openrouter":
        key = _api_key("OPENROUTER_API_KEY")
        if not key:
            raise TranslationError("OpenRouter API key is missing. Enter it in Translate Settings.")
        return openai.OpenAI(api_key=key, base_url=OPENROUTER_BASE_URL, timeout=120.0,
                             default_headers={"X-Title": APP_NAME})
    base_url = os.environ.get("TRANSLATE_BASE_URL", "").strip() or DEFAULT_CUSTOM_BASE_URL
    # Local servers (LM Studio, Ollama) usually need no key, but the SDK requires one
    return openai.OpenAI(api_key=_api_key() or "not-needed", base_url=base_url, timeout=300.0)


TRANSLATIONS_SCHEMA = {
    "type": "object",
    "properties": {
        "translations": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {"id": {"type": "integer"}, "text": {"type": "string"}},
                "required": ["id", "text"],
                "additionalProperties": False,
            },
        },
    },
    "required": ["translations"],
    "additionalProperties": False,
}


# Each _ask_* returns (response text, cost in USD or None when the API does not report it)

def _ask_anthropic(client, model: str, system: str, user: str) -> Tuple[str, Optional[float]]:
    with client.messages.stream(
        model=model,
        max_tokens=64000,
        system=system,
        output_config={
            "effort": "low",
            "format": {"type": "json_schema", "schema": TRANSLATIONS_SCHEMA},
        },
        messages=[{"role": "user", "content": user}],
    ) as stream:
        response = stream.get_final_message()
    if response.stop_reason == "refusal":
        raise TranslationError("The model declined to translate this message.")
    if response.stop_reason == "max_tokens":
        raise ValueError("response was cut off (max_tokens)")
    return next((b.text for b in response.content if b.type == "text"), ""), None


def _ask_openai(client, model: str, system: str, user: str,
                extra_body: Optional[dict] = None) -> Tuple[str, Optional[float]]:
    import openai
    messages = [{"role": "system", "content": system}, {"role": "user", "content": user}]
    try:
        response = client.chat.completions.create(
            model=model, messages=messages, response_format={"type": "json_object"},
            extra_body=extra_body)
    except openai.BadRequestError:
        # Some OpenAI-compatible servers do not support response_format
        response = client.chat.completions.create(model=model, messages=messages,
                                                  extra_body=extra_body)
    choice = response.choices[0]
    if choice.finish_reason == "length":
        raise ValueError("response was cut off (length limit)")
    # OpenRouter puts the credits actually charged into usage.cost
    billed = getattr(response.usage, "model_extra", None) or {}
    cost = billed.get("cost")
    return choice.message.content or "", float(cost) if cost is not None else None


def _ask_openrouter(client, model: str, system: str, user: str) -> Tuple[str, Optional[float]]:
    return _ask_openai(client, model, system, user, extra_body={"usage": {"include": True}})


# ---------------------------------------------------------------------------
# OpenRouter: cost of the translation and credit left
# ---------------------------------------------------------------------------

def _openrouter_get(path: str, key: str) -> dict:
    request = urllib.request.Request(OPENROUTER_BASE_URL + path, headers={
        "Authorization": f"Bearer {key}", "X-Title": APP_NAME})
    with urllib.request.urlopen(request, timeout=5) as response:
        return json.load(response).get("data") or {}


def _openrouter_credit_left(log: Callable[[str], None]) -> Tuple[Optional[float], Optional[float]]:
    """Return (account credit left, key budget left) in USD; None where unknown."""
    key = _api_key("OPENROUTER_API_KEY")
    if not key:
        return None, None
    account = key_left = None
    try:
        data = _openrouter_get("/credits", key)
        account = float(data["total_credits"]) - float(data["total_usage"])
    except Exception as e:
        # Organization keys may not read the account balance (403)
        log(f"OpenRouter /credits: {e}")
    try:
        data = _openrouter_get("/key", key)
        budget = data.get("effective_budget") or {}
        left = budget.get("remaining_usd")
        if left is None:
            left = data.get("limit_remaining")
        key_left = float(left) if left is not None else None
    except Exception as e:
        log(f"OpenRouter /key: {e}")
    return account, key_left


def _usd(value: float) -> str:
    return f"${value:.4f}" if abs(value) < 0.01 else f"${value:.2f}"


def _openrouter_notice(cost: Optional[float], log: Callable[[str], None]) -> Optional[str]:
    account, key_left = _openrouter_credit_left(log)
    parts = []
    if cost is not None:
        parts.append(f"this translation cost {_usd(cost)}")
    if account is not None:
        parts.append(f"credit left {_usd(account)}")
    # Show the key's own budget only when it runs out before the account does
    if key_left is not None and (account is None or key_left < account):
        parts.append(f"key budget left {_usd(key_left)}")
    return "OpenRouter: " + ", ".join(parts) + "." if parts else None


def _friendly_error(provider: str, exc: Exception) -> TranslationError:
    """Turn SDK exceptions into a short message for the user."""
    names = {"anthropic": "Anthropic", "openai": "OpenAI", "openrouter": "OpenRouter",
             "custom": "the custom endpoint", "deepl": "DeepL"}
    who = names.get(provider, provider)
    kind = type(exc).__name__
    if "Could not resolve authentication method" in str(exc):
        return TranslationError(f"{who} API key is missing. Enter it in Translate Settings.")
    if kind in ("AuthenticationError", "PermissionDeniedError", "AuthorizationException"):
        return TranslationError(f"{who} rejected the API key. Check it in Translate Settings.")
    if kind == "NotFoundError":
        return TranslationError(f"{who}: model not found. Choose another model in Translate Settings.")
    if kind in ("RateLimitError", "TooManyRequestsException"):
        return TranslationError(f"{who}: rate limit reached. Try again in a moment.")
    if kind == "QuotaExceededException":
        return TranslationError("DeepL: monthly character quota exceeded.")
    if kind in ("APIConnectionError", "APITimeoutError", "ConnectionException"):
        return TranslationError(f"Cannot reach {who}. Check the network or the endpoint URL.")
    message = getattr(exc, "message", None) or str(exc)
    return TranslationError(f"{who}: {message}")


def make_llm_batch_translator(provider: str, target: str, log: Callable[[str], None],
                              spent: Optional[dict] = None) -> Callable[[List[str]], List[str]]:
    """@spent, when given, collects {"cost": USD} over all requests the API reports a cost for."""
    model = _model(provider)
    system = _system_prompt(target)
    client = _anthropic_client() if provider == "anthropic" else _openai_client(provider)
    ask = {"anthropic": _ask_anthropic, "openrouter": _ask_openrouter}.get(provider, _ask_openai)
    log(f"LLM provider {provider}, model {model}")

    def ask_ids(segments: List[str], ids: List[int]) -> dict:
        user = json.dumps({"target_language": language_name(target),
                           "segments": [{"id": i, "text": segments[i]} for i in ids]},
                          ensure_ascii=False)
        try:
            content, cost = ask(client, model, system, user)
            if cost is not None and spent is not None:
                spent["cost"] = spent.get("cost", 0.0) + cost
            return _parse_translations(content)
        except (ValueError, json.JSONDecodeError) as e:
            log(f"Unusable response: {e}")
            return {}
        except TranslationError:
            raise
        except Exception as e:
            raise _friendly_error(provider, e) from e

    def translate_batch(segments: List[str]) -> List[str]:
        result = dict.fromkeys(range(len(segments)))
        missing = list(range(len(segments)))
        for attempt in range(2):
            for i, text in ask_ids(segments, missing).items():
                if i in result:
                    result[i] = text
            missing = [i for i in missing if result[i] is None]
            if not missing:
                break
            log(f"Attempt {attempt + 1}: {len(missing)} of {len(segments)} segments missing")
        if len(missing) == len(segments):
            raise TranslationError("The model returned no usable translation. Try again or choose another model.")
        # Whatever the model still skipped stays in the original language
        return [segments[i] if result[i] is None else result[i] for i in range(len(segments))]

    return translate_batch


# ---------------------------------------------------------------------------
# DeepL
# ---------------------------------------------------------------------------

def make_deepl_batch_translator(target: str, log: Callable[[str], None]):
    import deepl
    key = _api_key("DEEPL_AUTH_KEY")
    if not key:
        raise TranslationError("DeepL API key is missing. Enter it in Translate Settings.")
    # Free-tier keys end in ":fx"; the SDK picks the right server from the key
    translator = deepl.Translator(key, app_info=deepl.AppInfo(APP_NAME, "1"))
    target_code = DEEPL_TARGETS.get(target, target.upper())
    log(f"DeepL target {target_code}")

    def translate_batch(segments: List[str]) -> List[str]:
        try:
            results = translator.translate_text(segments, target_lang=target_code)
        except Exception as e:
            raise _friendly_error("deepl", e) from e
        return [r.text for r in results]

    return translate_batch


# ---------------------------------------------------------------------------
# Entry points used by translate_runner_online.py
# ---------------------------------------------------------------------------

def translate_remote(text: str, target: str, provider: str, is_html: bool,
                     log: Callable[[str], None] = lambda _m: None) -> dict:
    try:
        spent: dict = {}
        if provider == "deepl":
            batch = make_deepl_batch_translator(target, log)
        else:
            batch = make_llm_batch_translator(provider, target, log, spent)
        result = {"translated": translate_segments(text, is_html, batch, log)}
        if provider == "openrouter":
            notice = _openrouter_notice(spent.get("cost"), log)
            if notice:
                result["notice"] = notice
        return result
    except TranslationError as e:
        return {"error": str(e), "translated": text}
    except Exception as e:
        return {"error": f"Translation failed: {type(e).__name__}: {e}", "translated": text}


_OPENAI_CHAT_PREFIXES = ("gpt-", "chatgpt-", "o1", "o3", "o4", "o5")
_OPENAI_EXCLUDE = ("audio", "realtime", "tts", "transcribe", "image", "search",
                   "embedding", "moderation", "codex", "instruct")


def list_models(provider: str) -> dict:
    """Return {"models": [ids]} or {"error": message}."""
    try:
        if provider == "anthropic":
            ids = [m.id for m in _anthropic_client().models.list()]
        elif provider in ("openai", "openrouter", "custom"):
            ids = [m.id for m in _openai_client(provider).models.list()]
            if provider == "openai":
                ids = [i for i in ids if i.startswith(_OPENAI_CHAT_PREFIXES)
                       and not any(x in i for x in _OPENAI_EXCLUDE)]
            ids.sort()
        else:
            return {"error": f"Provider {provider} has no model list"}
        return {"models": ids}
    except TranslationError as e:
        return {"error": str(e)}
    except Exception as e:
        return {"error": str(_friendly_error(provider, e))}
