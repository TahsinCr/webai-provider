from __future__ import annotations

import re
from typing import Any, ClassVar

from ...errors import AccountPaused, WebAIProviderError
from ...resources.model.model import (
    EffortOption,
    EffortRef,
    EffortSet,
    Model,
    ModelRef,
)
from ...resources.model.types import StaticModelCatalog, effort_ref
from .errors import GeminiCompatibilityError, GeminiError


def rpc_value(value: Any, *indices: int, default: Any = None) -> Any:
    current = value
    for idx in indices:
        if not isinstance(current, list) or idx < 0 or idx >= len(current):
            return default
        current = current[idx]
    return current


def rpc_parts(rpc_response: Any, rpc_id: str) -> list[Any]:
    if not isinstance(rpc_response, list):
        return []
    out: list[Any] = []
    for item in rpc_response:
        if (
            isinstance(item, list)
            and len(item) >= 3
            and item[0] == "wrb.fr"
            and item[1] == rpc_id
            and item[2] is not None
        ):
            out.append(item[2])
    return out


_THINKING_LEVELS_BY_CODE = {
    0: "THINKING_LEVEL_STANDARD",
    1: "THINKING_LEVEL_STANDARD",
    2: "THINKING_LEVEL_EXTENDED",
    3: "THINKING_LEVEL_DEEP_THINK",
    4: "THINKING_LEVEL_MEDIUM",
}
_MODE_CATEGORIES = {
    0: "MODE_CATEGORY_UNSPECIFIED",
    1: "MODE_CATEGORY_FAST",
    2: "MODE_CATEGORY_THINKING",
    3: "MODE_CATEGORY_PRO",
    4: "MODE_CATEGORY_AUTO",
    5: "MODE_CATEGORY_FAST_DYNAMIC_THINKING",
    6: "MODE_CATEGORY_FLASH_LITE",
    7: "MODE_CATEGORY_FLASH_PLUS",
    8: "MODE_CATEGORY_ULTRA",
}
THINKING_VALUES = {
    "THINKING_LEVEL_STANDARD": 1,
    "THINKING_LEVEL_EXTENDED": 2,
    "THINKING_LEVEL_DEEP_THINK": 3,
    "THINKING_LEVEL_MEDIUM": 4,
}
_EFFORT_ORDER = {
    "standard": 0,
    "medium": 1,
    "extended": 2,
    "deep_think": 3,
}
_LEADING_VERSION_RE = re.compile(r"^\d+(?:\.\d+)?\s+")
_REMOTE_MODEL_SLUGS = {
    "8c46e95b1a07cecc": "auto",
    "e6fa609c3fa255c0": "neon",
    "95a4c0abcba24364": "carbon",
}
_LOCALIZED_MODEL_SLUGS = {
    "otomatik": "auto",
    "hidrojen": "hydrogen",
    "karbon": "carbon",
}


def _canonical_model_slug(remote: str, category: str, variant_tokens: set[str]) -> str:
    if remote in _REMOTE_MODEL_SLUGS:
        return _REMOTE_MODEL_SLUGS[remote]
    if remote == "56fdd199312815e2" and "flash" not in variant_tokens:
        return "hydrogen"
    raw_slug = _LEADING_VERSION_RE.sub("", str(category).strip()).lower().replace(" ", "-") or str(
        category
    ).lower().replace(" ", "-")
    return _LOCALIZED_MODEL_SLUGS.get(raw_slug, raw_slug)


class GeminiHydrogenEfforts(EffortSet):
    STANDARD: ClassVar[EffortRef] = effort_ref("gemini", "gemini-hydrogen", "standard")
    MEDIUM: ClassVar[EffortRef] = effort_ref("gemini", "gemini-hydrogen", "medium")
    EXTENDED: ClassVar[EffortRef] = effort_ref("gemini", "gemini-hydrogen", "extended")


class GeminiNeonEfforts(EffortSet):
    STANDARD: ClassVar[EffortRef] = effort_ref("gemini", "gemini-neon", "standard")
    MEDIUM: ClassVar[EffortRef] = effort_ref("gemini", "gemini-neon", "medium")
    EXTENDED: ClassVar[EffortRef] = effort_ref("gemini", "gemini-neon", "extended")


class GeminiCarbonEfforts(EffortSet):
    STANDARD: ClassVar[EffortRef] = effort_ref("gemini", "gemini-carbon", "standard")
    MEDIUM: ClassVar[EffortRef] = effort_ref("gemini", "gemini-carbon", "medium")
    EXTENDED: ClassVar[EffortRef] = effort_ref("gemini", "gemini-carbon", "extended")


class GeminiModels(StaticModelCatalog):
    provider = "gemini"

    HYDROGEN: ClassVar[ModelRef[GeminiHydrogenEfforts]] = ModelRef(
        "gemini", "gemini-hydrogen", "Gemini 4 Hydrogen", efforts=GeminiHydrogenEfforts
    )
    NEON: ClassVar[ModelRef[GeminiNeonEfforts]] = ModelRef(
        "gemini", "gemini-neon", "Gemini 4 Neon", efforts=GeminiNeonEfforts
    )
    CARBON: ClassVar[ModelRef[GeminiCarbonEfforts]] = ModelRef(
        "gemini", "gemini-carbon", "Gemini 4 Carbon", efforts=GeminiCarbonEfforts
    )


def _mode_category_name(value: Any) -> str:
    if isinstance(value, str):
        return value
    if isinstance(value, int):
        return _MODE_CATEGORIES.get(value, f"MODE_CATEGORY_{value}")
    return "MODE_CATEGORY_UNSPECIFIED"


def _thinking_level_name(value: Any) -> str:
    if isinstance(value, str):
        return value
    if isinstance(value, int):
        return _THINKING_LEVELS_BY_CODE.get(value, f"THINKING_LEVEL_{value}")
    return ""


def _extract_rpc_policy_status(body: Any) -> dict[str, Any] | None:
    """Build a normalized policy dict from otAQ7b field 25 (mode policy) when present."""
    policy_container = rpc_value(body, 24)
    raw_configs = rpc_value(policy_container, 1)
    rows = rpc_value(body, 15)
    if not isinstance(raw_configs, list) or not isinstance(rows, list):
        return None

    native: list[dict[str, str]] = []
    for row in rows:
        remote = rpc_value(row, 0)
        category_code = rpc_value(row, 17)
        if isinstance(remote, str) and remote and category_code is not None:
            native.append(
                {
                    "id": remote,
                    "modeCategory": _mode_category_name(category_code),
                }
            )

    configs: list[dict[str, Any]] = []
    for entry in raw_configs:
        if not isinstance(entry, list):
            continue
        mode = rpc_value(entry, 0)
        if not isinstance(mode, list):
            continue
        hosts_raw = rpc_value(entry, 3) or []
        hosts = []
        if isinstance(hosts_raw, list):
            for host in hosts_raw:
                if host == 1 or host == "MODE_PICKER_HOST_CHAT":
                    hosts.append("MODE_PICKER_HOST_CHAT")
                elif host is not None:
                    hosts.append(str(host))

        options = []
        for opt in rpc_value(entry, 1) or []:
            if not isinstance(opt, list):
                continue
            level_code = rpc_value(opt, 0)
            if level_code is None:
                continue
            options.append(
                {
                    "thinkingLevel": _thinking_level_name(level_code),
                    "title": rpc_value(opt, 1),
                    "description": rpc_value(opt, 2),
                }
            )

        implicit_code = rpc_value(entry, 2)
        implicit_level = (
            _thinking_level_name(implicit_code)
            if isinstance(implicit_code, int) and implicit_code != 0
            else None
        )

        mode_id = rpc_value(mode, 0)
        category = _mode_category_name(rpc_value(mode, 1))
        variant_id = rpc_value(mode, 3)
        picker_title = rpc_value(mode, 4)
        card_title = rpc_value(mode, 12)
        upsell = rpc_value(mode, 14)

        configs.append(
            {
                "hosts": hosts,
                "modeConfig": {
                    "id": mode_id or "",
                    "modeCategory": category,
                    "modeVariantId": variant_id or "",
                    "titleForPicker": picker_title or card_title or "",
                    "title": card_title or picker_title or "",
                    "upsellConfig": upsell
                    if upsell
                    else ({"locked": True} if upsell is not None else None),
                },
                "thinkingLevelConfigs": options,
                "implicitThinkingLevel": implicit_level,
            }
        )

    return {
        "bardModeConfigs": native,
        "geminiModePolicy": {"configs": configs},
    }


def has_embedded_model_policy(rpc_response) -> bool:
    """Return True when otAQ7b already carries the mode policy payload (Dec 2026+)."""
    parts = list(rpc_parts(rpc_response, "otAQ7b"))
    if len(parts) != 1 or rpc_value(parts[0], 14) == 1016:
        return False
    return _extract_rpc_policy_status(parts[0]) is not None


def parse_model_catalog(status, rpc_response) -> tuple[Model, ...]:
    parts = list(rpc_parts(rpc_response, "otAQ7b"))
    if len(parts) != 1 or rpc_value(parts[0], 14) == 1016:
        raise AccountPaused("Gemini account could not be verified; guest mode was not used")
    body = parts[0]
    if not isinstance(status, dict) or "geminiModePolicy" not in status:
        embedded = _extract_rpc_policy_status(body)
        if embedded is not None:
            status = embedded
    if not isinstance(status, dict):
        raise WebAIProviderError("Gemini model policy could not be retrieved")
    rows = rpc_value(body, 15)
    tiers, flags = rpc_value(body, 16, default=[]), rpc_value(body, 17, default=[])
    native = {item["modeCategory"]: item["id"] for item in status.get("bardModeConfigs") or []}
    policy = status.get("geminiModePolicy")
    if not isinstance(policy, dict) or not isinstance(policy.get("configs"), list):
        raise GeminiCompatibilityError("Gemini reasoning options contract has changed")
    policies = {}
    for item in policy["configs"]:
        config = item.get("modeConfig") or {}
        hosts = item.get("hosts") or []
        if (
            hosts
            and "MODE_PICKER_HOST_CHAT" not in hosts
            or config.get("isDisabled")
            or config.get("upsellConfig")
        ):
            continue
        remote = (
            config.get("modeVariantId")
            or config.get("id")
            or native.get(config.get("modeCategory"))
        )
        if remote:
            policies[remote] = item

    if not isinstance(rows, list):
        raise GeminiCompatibilityError("Gemini model catalog contract has changed")
    capacity, slot = (
        (1, 13)
        if 21 in tiers
        else (2, 13)
        if 22 in tiers
        else (4, 12)
        if 115 in flags
        else (3, 12)
        if 16 in tiers or 106 in flags
        else (2, 12)
        if 8 in tiers or 19 in flags
        else (1, 12)
    )
    models = []
    for row in rows:
        remote = rpc_value(row, 0)
        if not isinstance(remote, str) or remote not in policies:
            continue
        item = policies[remote]
        config = item["modeConfig"]
        efforts, values = [], {}
        for option in item.get("thinkingLevelConfigs") or []:
            if option.get("isDisabled"):
                continue
            level = option.get("thinkingLevel")
            if level == "THINKING_LEVEL_UNSPECIFIED":
                continue
            if level not in THINKING_VALUES:
                raise GeminiCompatibilityError("Gemini returned an unknown thinking protocol.")
            identifier = level.removeprefix("THINKING_LEVEL_").lower()
            if identifier not in values:
                efforts.append(EffortOption(identifier, identifier))
                values[identifier] = THINKING_VALUES[level]
        efforts.sort(key=lambda option: _EFFORT_ORDER.get(option.id, 99))
        implicit = item.get("implicitThinkingLevel") or ""
        default = implicit.removeprefix("THINKING_LEVEL_").lower()
        if default not in values:
            default = None
        category = rpc_value(row, 1) or rpc_value(row, 10) or remote
        title = config.get("titleForPicker") or config.get("title") or category
        number = rpc_value(row, 17)
        if not isinstance(number, int):
            number = rpc_value(row, 9, default=1)
        mode_category = str(config.get("modeCategory") or "").strip().upper()
        category_name = str(category).strip().lower()
        variant_name = f"{category_name} {str(title).strip().lower()}".replace("-", " ").replace(
            "_", " "
        )
        variant_tokens = set(variant_name.split())
        is_fast = mode_category in {"FAST", "MODE_CATEGORY_FAST"} and "lite" not in variant_tokens
        category_slug = _canonical_model_slug(remote, str(category), variant_tokens)
        models.append(
            Model(
                "gemini-" + category_slug,
                str(title),
                tuple(efforts),
                default_effort=default,
                metadata={
                    "model_id": remote,
                    "selector_id": None if is_fast else remote,
                    "capacity": capacity,
                    "capacity_slot": slot,
                    "number": None if is_fast else number,
                    "effort_values": values,
                    "description": rpc_value(row, 12) or rpc_value(row, 2),
                },
            )
        )
    if not models:
        raise GeminiError("Gemini returned no available models")
    return tuple(models)
