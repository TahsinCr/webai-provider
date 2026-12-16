from __future__ import annotations

from dataclasses import dataclass
from urllib.parse import urlsplit

from .._native_bridge import _core


@dataclass(frozen=True, slots=True)
class CookiePolicy:
    origin: str
    required: str
    names: frozenset[str]
    browser_domain: str | None = None
    allow_chunks: bool = False
    alternatives: tuple[str, ...] = ()
    secure_names: frozenset[str] = frozenset()
    critical_names: tuple[str, ...] = ()

    @property
    def host(self) -> str:
        return urlsplit(self.origin).netloc

    def authentication_names(self, required: str | None = None) -> tuple[str, ...]:
        if required and required != self.required:
            return (required,)
        return (self.required, *self.alternatives)

    def matches_name(self, name: str) -> bool:
        return name in self.names or (
            self.allow_chunks
            and any(is_cookie_chunk(name, base) for base in self.authentication_names())
        )

    def accepted(self, cookies: dict[str, str], required: str | None = None) -> bool:
        if required is None and _core is not None:
            for provider_name, rule in PROVIDER_COOKIE_POLICIES.items():
                if rule is self:
                    plain = {
                        str(k): str(v)
                        for k, v in cookies.items()
                        if isinstance(k, str) and isinstance(v, str)
                    }
                    if len(plain) != len(cookies):
                        return False
                    return bool(_core.cookie_policy_validate(provider_name, plain))
        for name in self.authentication_names(required):
            if cookies.get(name):
                return True
            if self.allow_chunks:
                count = sum(is_cookie_chunk(key, name) for key in cookies)
                if count and all(cookies.get(f"{name}.{i}") for i in range(count)):
                    return True
        return False


def is_cookie_chunk(key: str, name: str) -> bool:
    prefix = name + "."
    if not key.startswith(prefix):
        return False
    suffix = key[len(prefix) :]
    return bool(suffix) and suffix.isascii() and suffix.isdecimal()


def _policy_info(
    provider: str, origin: str, required: str, browser_domain: str | None, allow_chunks: bool
) -> tuple[str, str, str | None, bool]:
    if _core is not None:
        info = _core.cookie_policy_info(provider)
        return (
            info.get("origin") or origin,
            info.get("required_cookie") or required,
            info.get("browser_domain") or browser_domain,
            bool(info.get("allow_chunks", allow_chunks)),
        )
    return origin, required, browser_domain, allow_chunks


_CG_ORIGIN, _CG_REQ, _CG_DOM, _CG_CHUNKS = _policy_info(
    "chatgpt", "https://chatgpt.com", "__Secure-next-auth.session-token", None, True
)
_CL_ORIGIN, _CL_REQ, _CL_DOM, _CL_CHUNKS = _policy_info(
    "claude", "https://claude.ai", "sessionKey", None, True
)
_GM_ORIGIN, _GM_REQ, _GM_DOM, _GM_CHUNKS = _policy_info(
    "gemini", "https://gemini.google.com", "__Secure-1PSID", "google.com", False
)
_GR_ORIGIN, _GR_REQ, _GR_DOM, _GR_CHUNKS = _policy_info(
    "grok", "https://grok.com", "sso", None, False
)

PROVIDER_COOKIE_POLICIES = {
    "chatgpt": CookiePolicy(
        origin=_CG_ORIGIN,
        required=_CG_REQ,
        names=frozenset(
            {
                "__Host-next-auth.csrf-token",
                "__Secure-next-auth.session-token",
                "__Secure-authjs.session-token",
                "__cf_bm",
                "cf_clearance",
                "oai-did",
            }
        ),
        browser_domain=_CG_DOM,
        allow_chunks=_CG_CHUNKS,
        alternatives=("__Secure-authjs.session-token",),
        critical_names=("__cf_bm", "cf_clearance"),
    ),
    "claude": CookiePolicy(
        origin=_CL_ORIGIN,
        required=_CL_REQ,
        names=frozenset(
            {"__cf_bm", "anthropic-device-id", "cf_clearance", "lastActiveOrg", "sessionKey"}
        ),
        browser_domain=_CL_DOM,
        allow_chunks=_CL_CHUNKS,
        critical_names=("__cf_bm", "cf_clearance"),
    ),
    "gemini": CookiePolicy(
        origin=_GM_ORIGIN,
        required=_GM_REQ,
        names=frozenset(
            {
                "APISID",
                "HSID",
                "OSID",
                "SAPISID",
                "SID",
                "SIDCC",
                "SSID",
                "__Secure-1PAPISID",
                "__Secure-1PSID",
                "__Secure-1PSIDCC",
                "__Secure-1PSIDTS",
                "__Secure-3PAPISID",
                "__Secure-3PSID",
                "__Secure-3PSIDCC",
                "__Secure-3PSIDTS",
                "__Secure-OSID",
            }
        ),
        browser_domain=_GM_DOM,
        allow_chunks=_GM_CHUNKS,
    ),
    "grok": CookiePolicy(
        origin=_GR_ORIGIN,
        required=_GR_REQ,
        names=frozenset({"sso", "sso-rw"}),
        browser_domain=_GR_DOM,
        allow_chunks=_GR_CHUNKS,
        secure_names=frozenset({"sso", "sso-rw"}),
        alternatives=("sso-rw",),
        critical_names=("sso-rw", "__cf_bm", "cf_clearance"),
    ),
}
COOKIE_POLICIES_BY_ORIGIN = {rule.origin: rule for rule in PROVIDER_COOKIE_POLICIES.values()}
REQUIRED_PROVIDER_COOKIES = {
    origin: rule.required for origin, rule in COOKIE_POLICIES_BY_ORIGIN.items()
}
ALLOWED_PROVIDER_ORIGINS = tuple(COOKIE_POLICIES_BY_ORIGIN)
