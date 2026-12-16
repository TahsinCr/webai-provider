from __future__ import annotations

import hashlib
import json
import threading
import time
from collections.abc import Mapping
from dataclasses import dataclass, field
from pathlib import Path
from typing import TYPE_CHECKING, Any

from .._native_bridge import native_session_fingerprint
from ..base import Capability, WebAIProviderType
from .credentials import CredentialStore, FileCredentialStore, MemoryCredentialStore

if TYPE_CHECKING:
    from .profiles import BrowserProfile


_AUTH_COOKIE_KEYS: dict[str, tuple[str, ...]] = {
    "chatgpt": (
        "__Secure-next-auth.session-token",
        "__Secure-next-auth.session-token.0",
        "__Secure-next-auth.session-token.1",
    ),
    "claude": ("sessionKey",),
    "gemini": ("__Secure-1PSID", "__Secure-3PSID", "SID"),
    "grok": ("sso", "sso-rw"),
}

_NOISE_COOKIE_KEYS: frozenset[str] = frozenset(
    {"__cf_bm", "cf_clearance", "_ga", "_gid", "_gat", "oai-did"}
)


def extract_cookie_map(data: Any) -> dict[str, str]:
    """Extract normalized cookie name/value pairs from a credential payload."""
    if not isinstance(data, Mapping):
        return {}
    cookies: dict[str, str] = {}
    headers = data.get("headers")
    if isinstance(headers, Mapping):
        cookie_header = headers.get("Cookie") or headers.get("cookie")
        if isinstance(cookie_header, str) and cookie_header.strip():
            for part in cookie_header.split(";"):
                if "=" not in part:
                    continue
                ck_name, ck_val = part.split("=", 1)
                ck_name = ck_name.strip()
                ck_val = ck_val.strip()
                if ck_name and ck_val:
                    cookies[ck_name] = ck_val
    for key, value in data.items():
        if key in {"headers", "url", "version"}:
            continue
        if isinstance(value, (str, int, float)) and str(value):
            cookies[str(key)] = str(value)
    return cookies


def session_fingerprint(provider: WebAIProviderType | str, data: Any) -> str | None:
    """Return a deterministic SHA-256 fingerprint of a provider's persistent session cookies."""
    try:
        provider_name = WebAIProviderType.parse(provider).value
    except ValueError:
        provider_name = str(provider).strip().lower()
    cookie_map = extract_cookie_map(data)
    if not cookie_map:
        return None
    if (native_fp := native_session_fingerprint(provider_name, cookie_map)) is not None:
        return native_fp
    auth_keys = _AUTH_COOKIE_KEYS.get(provider_name, ())
    selected = {k: cookie_map[k] for k in auth_keys if k in cookie_map and cookie_map[k]}
    if not selected:
        selected = {
            k: v
            for k, v in cookie_map.items()
            if k not in _NOISE_COOKIE_KEYS and v not in (None, "")
        }
    if not selected:
        return None
    return credential_fingerprint(selected)


def credential_fingerprint(data: Any) -> str | None:
    """Return a non-reversible SHA-256 digest of a credential mapping."""
    if not isinstance(data, Mapping):
        return None
    try:
        encoded = json.dumps(data, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    except (TypeError, ValueError):
        return None
    return hashlib.sha256(encoded.encode("utf-8")).hexdigest()


@dataclass(frozen=True)
class WebAIAccount:
    id: str
    provider: str
    credentials: CredentialStore | Path | str | dict[str, Any]
    capabilities: tuple[Capability, ...] = ()
    metadata: dict[str, Any] = field(default_factory=dict, repr=False)
    name: str | None = None
    is_active: bool = True
    _memory_store: MemoryCredentialStore | None = field(
        default=None, init=False, repr=False, compare=False
    )
    _session_lock: threading.Lock = field(init=False, repr=False, compare=False)
    _verified_session: tuple[str, float, Any] | None = field(
        default=None, init=False, repr=False, compare=False
    )

    def __post_init__(self) -> None:
        object.__setattr__(self, "provider", WebAIProviderType.parse(self.provider).value)
        object.__setattr__(self, "_session_lock", threading.Lock())
        if isinstance(self.credentials, dict):
            object.__setattr__(self, "_memory_store", MemoryCredentialStore(self.credentials))

    def _get_verified_session(self, fingerprint: str | None, *, ttl: float) -> Any | None:
        if not fingerprint:
            return None
        with self._session_lock:
            entry = self._verified_session
            if entry is None:
                return None
            stored_fp, verified_at, payload = entry
            if stored_fp != fingerprint or time.monotonic() - verified_at >= ttl:
                object.__setattr__(self, "_verified_session", None)
                return None
            return payload

    def _set_verified_session(self, fingerprint: str | None, payload: Any) -> None:
        if not fingerprint:
            return
        with self._session_lock:
            object.__setattr__(self, "_verified_session", (fingerprint, time.monotonic(), payload))

    def _clear_verified_session(self) -> None:
        with self._session_lock:
            object.__setattr__(self, "_verified_session", None)

    def store(self) -> CredentialStore:
        if isinstance(self.credentials, CredentialStore):
            return self.credentials
        if self._memory_store is not None:
            return self._memory_store
        return FileCredentialStore(self.credentials)

    @classmethod
    def from_cookies(
        cls,
        provider: WebAIProviderType | str,
        cookies: dict[str, Any] | Path | str,
        *,
        id: str | None = None,
        name: str | None = None,
    ) -> WebAIAccount:
        import uuid

        account_id = id or str(uuid.uuid4())
        provider_type = WebAIProviderType.parse(provider)
        return cls(
            id=account_id,
            provider=provider_type.value,
            credentials=cookies,
            name=name or f"{provider_type.value.capitalize()} Account",
        )

    @classmethod
    def from_browser(
        cls,
        provider: WebAIProviderType | str,
        *,
        browser: str | None = None,
        profile: BrowserProfile | str | None = None,
        id: str | None = None,
        name: str | None = None,
    ) -> WebAIAccount:
        from .importer import import_cookies

        provider_type = WebAIProviderType.parse(provider)
        if profile is None:
            _, cookies = import_cookies(provider_type.value, browser=browser)
        else:
            _, cookies = import_cookies(provider_type.value, browser=browser, profile=profile)
        return cls.from_cookies(provider, cookies, id=id, name=name)

    @classmethod
    def from_login(
        cls,
        provider: WebAIProviderType | str,
        *,
        browser: str | None = None,
        timeout: float = 300.0,
        id: str | None = None,
        name: str | None = None,
    ) -> WebAIAccount:
        from .importer import login_browser_session

        provider_type = WebAIProviderType.parse(provider)
        cookies = login_browser_session(
            provider_type.value,
            browser=browser,
            timeout=timeout,
        )
        return cls.from_cookies(provider_type, cookies, id=id, name=name)

    @classmethod
    def from_cdp(
        cls,
        provider: WebAIProviderType | str,
        cdp_url: str,
        *,
        timeout: float = 10.0,
        id: str | None = None,
        name: str | None = None,
    ) -> WebAIAccount:
        """Create an account by extracting cookies from a local Chromium CDP endpoint."""
        from .importer import cdp_extract_cookies

        provider_type = WebAIProviderType.parse(provider)
        cookies = cdp_extract_cookies(provider_type.value, cdp_url, timeout=timeout)
        return cls.from_cookies(provider_type, cookies, id=id, name=name)

    @classmethod
    def from_store(
        cls,
        provider: WebAIProviderType | str,
        store: CredentialStore | Path | str,
        *,
        id: str | None = None,
        name: str | None = None,
    ) -> WebAIAccount:
        """Create an account backed by an existing credential store or session file path."""
        import uuid

        provider_type = WebAIProviderType.parse(provider)
        resolved: CredentialStore = (
            store if isinstance(store, CredentialStore) else FileCredentialStore(store)
        )
        return cls(
            id=id or str(uuid.uuid4()),
            provider=provider_type.value,
            credentials=resolved,
            name=name or f"{provider_type.value.capitalize()} Account",
        )

    @staticmethod
    def default_browser() -> str | None:
        """Return the canonical name of the OS default browser, or None if unknown."""
        from .importer import default_browser

        return default_browser()

    @staticmethod
    def list_profiles(browser: str | None = None) -> list[BrowserProfile]:
        """List detected local browser profiles via the optional ``browser-auth`` add-on."""
        from .importer import list_profiles

        return list_profiles(browser)

    @staticmethod
    def fingerprint_for(provider: WebAIProviderType | str, data: Any) -> str | None:
        """Compute the persistent session fingerprint for raw credential data."""
        return session_fingerprint(provider, data)

    def session_fingerprint(self) -> str | None:
        """Return the persistent session fingerprint for this account's stored credentials."""
        from ..errors import AccountPaused

        if isinstance(self.credentials, Mapping):
            data: Any = self.credentials
        else:
            try:
                data = self.store().load()
            except AccountPaused:
                return None
        return session_fingerprint(self.provider, data)

    def same_session(self, other: WebAIAccount | Mapping[str, Any]) -> bool:
        """Return True when both accounts/payloads represent the same underlying session."""
        fp = self.session_fingerprint()
        if fp is None:
            return False
        if isinstance(other, WebAIAccount):
            if self.provider != other.provider:
                return False
            other_fp = other.session_fingerprint()
        else:
            other_fp = session_fingerprint(self.provider, other)
        return other_fp is not None and fp == other_fp
