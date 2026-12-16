"""Thin browser-auth addon facade for desktop cookie extraction and interactive login."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Any
from urllib.parse import urlsplit

from ..errors import ProfileDependencyError, ProfileError
from .cookie_policy import PROVIDER_COOKIE_POLICIES
from .credentials import CredentialStore, save_session
from .filters import ProviderCookieFilter

_ORIGIN_TO_PROVIDER = {rule.origin: name for name, rule in PROVIDER_COOKIE_POLICIES.items()}


@dataclass(frozen=True, slots=True)
class BrowserProfile:
    browser: str
    family: str
    name: str
    path: Path
    profile_dir: str = ""
    key_file: Path | None = None
    id: str = ""

    @property
    def label(self) -> str:
        return self.browser if not self.name else f"{self.browser} ({self.name})"


def _require_browser_auth() -> Any:
    try:
        import webaiprovider_browser_auth as ba
    except ImportError:
        raise ProfileDependencyError(
            "Install 'webai-provider[browser-auth]' (or build webai-provider-browser-auth) for browser authentication."
        ) from None
    if not ba.has_native_addon():
        raise ProfileDependencyError(
            "webaiprovider_browser_auth native addon is missing; rebuild webai-provider-browser-auth."
        )
    return ba


def _to_profile(raw: Any) -> BrowserProfile:
    cookies_path = Path(raw.cookies_path) if getattr(raw, "cookies_path", "") else Path(".")
    key_path = Path(raw.key_file_path) if getattr(raw, "key_file_path", "") else None
    return BrowserProfile(
        browser=str(raw.browser),
        family=str(raw.family),
        name=str(raw.name),
        path=cookies_path,
        profile_dir=cookies_path.parent.name if cookies_path.name else "",
        key_file=key_path,
        id=str(raw.id),
    )


def default_browser() -> str | None:
    profiles = list_profiles()
    return profiles[0].browser if profiles else None


def list_profiles(browser: str | None = None) -> list[BrowserProfile]:
    ba = _require_browser_auth()
    return [_to_profile(p) for p in ba.list_profiles(browser or "")]


def list_all_profiles() -> list[BrowserProfile]:
    return list_profiles()


def default_profile(browser: str | None = None) -> BrowserProfile | None:
    profiles = list_profiles(browser)
    return profiles[0] if profiles else None


def import_cookies(
    provider: str,
    *,
    browser: str | None = None,
    profile: BrowserProfile | str | None = None,
) -> tuple[str, dict[str, str]]:
    ba = _require_browser_auth()
    prov = CookieReader.provider_for_origin(provider)
    selector = browser or ""
    profile_id = ""
    if isinstance(profile, BrowserProfile):
        profile_id = profile.id or profile.name
        if not selector:
            selector = profile.browser
    elif isinstance(profile, str):
        profile_id = profile
    extracted = ba.extract_cookies(prov, selector, profile_id)
    cookies = {c.name: c.value for c in extracted if c.value}
    family = profile.family if isinstance(profile, BrowserProfile) else (selector or "chromium")
    return family, cookies


def login_browser_session(
    provider: str,
    *,
    browser: str | None = None,
    profile_id: str | None = None,
    timeout: float = 300.0,
    headless: bool = False,
) -> dict[str, str]:
    ba = _require_browser_auth()
    prov = CookieReader.provider_for_origin(provider)
    timeout_ms = max(1000, int(timeout * 1000))
    extracted = ba.login_interactive(
        prov,
        browser or "",
        profile_id or "",
        timeout_ms,
        headless=headless,
    )
    return {c.name: c.value for c in extracted if c.value}


def cdp_extract_cookies(
    provider: str,
    cdp_http_url: str,
    *,
    timeout: float = 10.0,
) -> dict[str, str]:
    ba = _require_browser_auth()
    prov = CookieReader.provider_for_origin(provider)
    timeout_ms = max(1000, int(timeout * 1000))
    extracted = ba.cdp_extract_cookies(prov, cdp_http_url, timeout_ms=timeout_ms)
    return {c.name: c.value for c in extracted if c.value}


class CookieReader:
    @staticmethod
    def default_profile(browser: str | None = None) -> BrowserProfile | None:
        return default_profile(browser)

    @staticmethod
    def provider_for_origin(origin_or_provider: str) -> str:
        if origin_or_provider in _ORIGIN_TO_PROVIDER:
            return _ORIGIN_TO_PROVIDER[origin_or_provider]
        parsed = urlsplit(origin_or_provider)
        if parsed.scheme and parsed.netloc:
            origin = f"{parsed.scheme}://{parsed.netloc}"
            if origin in _ORIGIN_TO_PROVIDER:
                return _ORIGIN_TO_PROVIDER[origin]
            raise ValueError(f"unsupported session origin: {origin_or_provider}")
        provider = origin_or_provider.strip().lower()
        if provider not in PROVIDER_COOKIE_POLICIES:
            raise ValueError(f"unsupported provider: {origin_or_provider}")
        return provider

    @classmethod
    def read_provider_cookies(
        cls,
        origin_or_provider: str,
        profile: BrowserProfile | None = None,
    ) -> dict[str, str]:
        provider = cls.provider_for_origin(origin_or_provider)
        _family, values = import_cookies(provider, profile=profile)
        return values


def import_browser_session(
    origin: str,
    target: CredentialStore | Path | str | None = None,
    profile: BrowserProfile | None = None,
    required_cookie: str | None = None,
) -> dict[str, str]:
    ProviderCookieFilter.validate_origin(origin)
    cookies = CookieReader.read_provider_cookies(origin, profile=profile)
    validated = ProviderCookieFilter.filter_cookies(
        origin, cookies, required_cookie=required_cookie
    )
    if target is not None:
        save_session(target, validated)
    return validated


__all__ = [
    "BrowserProfile",
    "CookieReader",
    "ProfileError",
    "cdp_extract_cookies",
    "default_browser",
    "default_profile",
    "import_browser_session",
    "import_cookies",
    "list_all_profiles",
    "list_profiles",
    "login_browser_session",
]
