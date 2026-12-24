"""Shared C ABI mappers and client lifecycle helper over ``webaiprovider._core``."""

from __future__ import annotations

import contextlib
import json
import threading
import time
from collections.abc import AsyncIterator, Callable, Iterator, Mapping, Sequence
from pathlib import Path
from typing import Any

from ._native_bridge import _core, default_runtime, translate_core_error
from .accounts.account import extract_cookie_map
from .accounts.credentials import delete_session, session_exists
from .accounts.status import SessionState, SessionStatus
from .base import WebAIProviderType
from .collections import Page
from .core.timing import current_send_timing
from .errors import AccountPaused, ConfigurationError, RemoteNotFound
from .resources.audio.types import (
    AudioFormat,
    AudioLimits,
    TranscriptionEvent,
    TranscriptionEventType,
    TranscriptionResult,
)
from .resources.chat.types import DEFAULT_CHAT_TITLE, Conversation
from .resources.message.attachment import Attachment
from .resources.message.protocol import (
    ConversationBound,
    MessageMetadata,
    PartClosed,
    ProviderRequest,
    ProviderStreamEvent,
    ProviderToolEvent,
    ResearchPlanReceived,
    ResearchProgress,
    ResponseComplete,
    ResponseVerifying,
    TextDelta,
    TextReplacement,
    ThoughtDelta,
)
from .resources.message.types import Content, MessageAction, MessageData
from .resources.model.model import EffortOption, Model, ModelCatalog
from .resources.model.types import ModelCatalogState
from .resources.project.types import ProjectData, ProjectOptions
from .resources.response.research import (
    ResearchPlan,
    ResearchState,
    ResearchStatus,
    build_research_response,
    with_research_status,
)
from .resources.tools.types import DeepResearchTool, ImageGenerationTool, Tool, WebSearchTool

_RESEARCH_STATUS_MAP: dict[int, ResearchStatus] = {
    0: ResearchStatus.PLANNING,
    1: ResearchStatus.WAITING_FOR_APPROVAL,
    2: ResearchStatus.RUNNING,
    3: ResearchStatus.PAUSED,
    4: ResearchStatus.COMPLETED,
    5: ResearchStatus.CANCELLED,
    6: ResearchStatus.FAILED,
}

_TRANSCRIBE_KIND_MAP: dict[int, TranscriptionEventType] = {
    1: "session_started",
    2: "speech_started",
    3: "speech_stopped",
    4: "partial",
    5: "final",
    6: "done",
    7: "warning",
    8: "error",
    9: "server_stop_requested",
    10: "session_expired",
    11: "disconnected",
}


def _make_limits(
    provider: str,
    formats: tuple[AudioFormat, ...],
    sample_rate: int = 16000,
    max_duration: float | None = None,
    *,
    max_bytes: int | None = None,
    max_utterance: float | None = None,
    lang_hint: bool = False,
    live: bool = True,
    context: bool = False,
) -> AudioLimits:
    return AudioLimits(
        provider=provider,
        supported_formats=frozenset(formats),
        default_sample_rate=sample_rate,
        default_channels=1,
        max_duration_seconds=max_duration,
        max_bytes=max_bytes,
        max_utterance_seconds=max_utterance,
        supports_language_hint=lang_hint,
        supports_live_stream=live,
        supports_conversation_context=context,
    )


_AUDIO_LIMITS_DEFAULTS: dict[str, AudioLimits] = {
    "chatgpt": _make_limits(
        "chatgpt",
        (AudioFormat.PCM16, AudioFormat.WAV, AudioFormat.WEBM_OPUS, AudioFormat.MP4_AAC),
        24000,
        300.0,
        max_bytes=25 * 1024 * 1024,
        max_utterance=30.0,
        lang_hint=True,
        context=True,
    ),
    "claude": _make_limits(
        "claude",
        (AudioFormat.PCM16, AudioFormat.WAV, AudioFormat.OPUS),
        16000,
        600.0,
        lang_hint=True,
        context=True,
    ),
    "gemini": _make_limits(
        "gemini",
        (
            AudioFormat.PCM16,
            AudioFormat.WAV,
            AudioFormat.WEBM_OPUS,
            AudioFormat.OGG_VORBIS,
            AudioFormat.MP4_AAC,
        ),
        16000,
        60.0,
        lang_hint=True,
    ),
    "grok": _make_limits("grok", (AudioFormat.PCM16, AudioFormat.WAV), 16000),
}


def require_core() -> Any:
    if _core is None:
        raise ConfigurationError(
            "Native extension webaiprovider._core is required; rebuild libwebaiprovider bindings"
        )
    return _core


def call_native(fn: Callable[..., Any], *args: Any, **kwargs: Any) -> Any:
    try:
        return fn(*args, **kwargs)
    except Exception as exc:
        if _core and isinstance(exc, _core.CoreError):
            raise translate_core_error(exc) from None
        raise


def default_audio_limits(provider: str) -> AudioLimits:
    return _AUDIO_LIMITS_DEFAULTS.get(
        provider,
        AudioLimits(
            provider=provider,
            supported_formats=frozenset({AudioFormat.PCM16, AudioFormat.WAV}),
            default_sample_rate=16000,
            default_channels=1,
        ),
    )


def _loads_json(raw: str) -> Any:
    return json.loads(raw) if raw and raw.strip() else {}


def _to_tool_code(tool: Tool | None) -> int:
    core = require_core()
    if isinstance(tool, WebSearchTool):
        return int(core.WP_TOOL_WEB_SEARCH)
    if isinstance(tool, ImageGenerationTool):
        return int(core.WP_TOOL_IMAGE_GENERATION)
    if isinstance(tool, DeepResearchTool):
        return int(core.WP_TOOL_DEEP_RESEARCH)
    return int(core.WP_TOOL_NONE)


def _to_action_code(action: MessageAction | None) -> int:
    core = require_core()
    if action is MessageAction.EDIT:
        return int(core.WP_ACTION_EDIT)
    if action is MessageAction.RETRY:
        return int(core.WP_ACTION_RETRY)
    return int(core.WP_ACTION_SEND)


def _attachment_dicts(attachments: Sequence[Any]) -> list[dict[str, Any]]:
    out: list[dict[str, Any]] = []
    for item in attachments:
        if isinstance(item, Mapping):
            entry = dict(item)
            if "data" not in entry and "bytes" in entry:
                raw = entry.pop("bytes")
                if isinstance(raw, (bytes, bytearray, memoryview)):
                    entry["data"] = bytes(raw)
                elif isinstance(raw, str):
                    entry["data"] = raw.encode("utf-8")
            out.append(entry)
            continue
        entry = {}
        if getattr(item, "path", None) is not None:
            entry["path"] = str(item.path)
        content = getattr(item, "_content", None)
        if isinstance(content, (bytes, bytearray, memoryview)):
            entry["data"] = bytes(content)
        elif isinstance(content, str):
            entry["data"] = content.encode("utf-8")
        if getattr(item, "name", None):
            entry["name"] = str(item.name)
        if getattr(item, "mime_type", None):
            entry["mime_type"] = str(item.mime_type)
        out.append(entry)
    return out


def _record_native_timing(metrics: Mapping[str, Any] | None) -> None:
    if not metrics:
        return
    tracker = current_send_timing()
    if tracker is None:
        return
    for key in (
        "dns_ms",
        "tcp_connect_ms",
        "tls_connect_ms",
        "ready_ms",
        "first_byte_ms",
        "response_wait_ms",
        "total_ms",
    ):
        val = metrics.get(key)
        if isinstance(val, (int, float)) and val >= 0:
            tracker.record(key.removesuffix("_ms"), int(val * 1_000_000))


def parse_models_catalog(provider_name: str, raw: str) -> ModelCatalog:
    del provider_name
    data = _loads_json(raw)
    if isinstance(data, list):
        items, default_model = data, None
    elif isinstance(data, dict):
        if isinstance(data.get("model_selector_config"), list):
            config = next(
                (
                    x
                    for x in data["model_selector_config"]
                    if isinstance(x, dict) and x.get("id") == "chat"
                ),
                None,
            )
            state_cfg = next(
                (
                    x
                    for x in (data.get("model_selector_state") or [])
                    if isinstance(x, dict) and x.get("id") == "chat"
                ),
                {},
            )
            raw_items = config.get("models", []) if isinstance(config, dict) else []
            default_model = (
                (state_cfg.get("model") if isinstance(state_cfg, dict) else None)
                or data.get("default_model")
                or data.get("default")
            )
            items = []
            for entry in raw_items:
                if not isinstance(entry, dict):
                    continue
                if entry.get("disabled_reason") or entry.get("inactive"):
                    continue
                thinking = entry.get("thinking")
                if isinstance(thinking, dict) and not entry.get("thinking_efforts"):
                    effort_opts = [
                        x
                        for x in (thinking.get("effort_options") or [])
                        if isinstance(x, dict) and x.get("id") and not x.get("disabled")
                    ]
                    mode_opts = [
                        x
                        for x in (thinking.get("mode_options") or [])
                        if isinstance(x, dict) and x.get("id") and not x.get("disabled")
                    ]
                    normalized_efforts = []
                    for opt in effort_opts or ([None] if mode_opts else []):
                        for mopt in mode_opts or [None]:
                            eid = opt.get("id") if opt else None
                            mid = mopt.get("id") if mopt else None
                            ident = (
                                eid
                                if eid and len(mode_opts) <= 1
                                else f"{eid}:{mid}"
                                if eid
                                else mid
                            )
                            title = (
                                str(opt.get("name") or opt.get("title") or eid)
                                if opt
                                else str(mopt.get("name") or mopt.get("title") or mid)
                            )
                            if opt and len(mode_opts) > 1:
                                title += " · " + str(mopt.get("name") or mopt.get("title") or mid)
                            normalized_efforts.append({"id": ident, "title": title})
                    if normalized_efforts:
                        entry = {**entry, "thinking_efforts": normalized_efforts}
                items.append(entry)
        else:
            items = data.get("models") or data.get("items") or []
            default_model = data.get("default_model") or data.get("default")
    else:
        return ModelCatalog(ModelCatalogState.UNAVAILABLE, reason="invalid_payload")

    models: list[Model] = []
    for entry in items:
        if not isinstance(entry, dict):
            continue
        if (
            any(entry.get(k) is False for k in ("enabled", "is_enabled", "is_available"))
            or entry.get("disabled") is True
        ):
            continue
        slug = str(entry.get("slug") or entry.get("id") or entry.get("model") or "").strip()
        if not slug:
            continue
        title = str(entry.get("title") or entry.get("name") or slug)
        efforts: list[EffortOption] = []
        for eff in entry.get("thinking_efforts") or entry.get("efforts") or ():
            if isinstance(eff, str) and eff:
                efforts.append(EffortOption(eff, eff))
            elif isinstance(eff, dict):
                eid = str(eff.get("thinking_effort") or eff.get("id") or eff.get("effort") or "")
                if eid:
                    etitle = str(
                        eff.get("full_label")
                        or eff.get("title")
                        or eff.get("short_label")
                        or eff.get("name")
                        or eid
                    )
                    efforts.append(EffortOption(eid, etitle))
        default_eff = entry.get("default_thinking_effort") or entry.get("default_effort")
        if isinstance(default_eff, str) and not efforts:
            efforts.append(EffortOption(default_eff, default_eff))
        models.append(
            Model(
                id=slug,
                title=title,
                efforts=tuple(efforts),
                default_effort=str(default_eff) if isinstance(default_eff, str) else None,
                metadata=dict(entry),
            )
        )
    if not default_model and models:
        default_model = models[0].id
    return ModelCatalog(
        ModelCatalogState.AVAILABLE,
        tuple(models),
        default_model=str(default_model) if default_model else None,
    )


def _conversation_from_entry(entry: dict[str, Any]) -> Conversation | None:
    cid = str(
        entry.get("id")
        or entry.get("uuid")
        or entry.get("conversation_id")
        or entry.get("conversationId")
        or ""
    ).strip()
    if not cid:
        return None
    title = str(entry.get("title") or entry.get("name") or DEFAULT_CHAT_TITLE)
    pid = (
        entry.get("project_id")
        or entry.get("project_uuid")
        or entry.get("workspaceId")
        or entry.get("gizmo_id")
        or entry.get("conversation_template_id")
    )
    project = ProjectData(str(pid), "") if isinstance(pid, str) and pid else None
    return Conversation(id=cid, title=title, project=project, metadata=dict(entry))


def parse_chats_page(raw: str) -> Page[Conversation]:
    data = _loads_json(raw)
    next_cursor: str | None = None
    items: list[Conversation] = []
    if isinstance(data, dict):
        cursor = data.get("cursor") or data.get("next_cursor")
        if isinstance(cursor, str) and cursor:
            next_cursor = cursor
        raw_list = data.get("items") or data.get("conversations") or data.get("chats") or []
    elif isinstance(data, list):
        if any(isinstance(x, dict) for x in data):
            raw_list = data
        else:
            if len(data) > 1 and isinstance(data[1], str) and data[1]:
                next_cursor = data[1]
            rows: list[Any] = []
            if len(data) > 2 and isinstance(data[2], list):
                rows = data[2]
            elif data and isinstance(data[0], list):
                if len(data[0]) > 1 and data[0][0] is None and isinstance(data[0][1], list):
                    rows = data[0][1]
                else:
                    rows = data[0]
            for row in rows:
                if isinstance(row, list) and row and isinstance(row[0], str):
                    items.append(
                        Conversation(
                            id=row[0],
                            title=str(row[1])
                            if len(row) > 1 and isinstance(row[1], str)
                            else DEFAULT_CHAT_TITLE,
                            metadata={"native": row},
                        )
                    )
            return Page(tuple(items), next_cursor)
    else:
        return Page(())

    for entry in raw_list:
        if isinstance(entry, dict):
            conv = _conversation_from_entry(entry)
            if conv is not None:
                items.append(conv)
    return Page(tuple(items), next_cursor)


def _text_parts(items: Any) -> list[Content]:
    parts: list[Content] = []
    for part in items or ():
        if isinstance(part, str) and part:
            parts.append(Content("text", text=part))
        elif isinstance(part, dict) and isinstance(part.get("text"), str):
            parts.append(Content("text", text=part["text"]))
    return parts


def _extract_chatgpt_messages(data: dict[str, Any]) -> tuple[MessageData, ...]:
    mapping = data.get("mapping")
    if not isinstance(mapping, dict):
        return ()
    node_id = data.get("current_node")
    chain: list[dict[str, Any]] = []
    seen: set[str] = set()
    while isinstance(node_id, str) and node_id in mapping and node_id not in seen:
        seen.add(node_id)
        node = mapping[node_id]
        if not isinstance(node, dict):
            break
        chain.append(node)
        node_id = node.get("parent")
    chain = list(reversed(chain)) if chain else [v for v in mapping.values() if isinstance(v, dict)]

    out: list[MessageData] = []
    for node in chain:
        msg = node.get("message")
        if not isinstance(msg, dict):
            continue
        role = str((msg.get("author") or {}).get("role") or "")
        mid = str(msg.get("id") or node.get("id") or "")
        if role not in ("user", "assistant") or not mid:
            continue
        content_obj = msg.get("content") or {}
        channel = content_obj.get("channel")
        out.append(
            MessageData(
                id=mid,
                role=role,
                content=tuple(_text_parts(content_obj.get("parts"))),
                channel=str(channel) if isinstance(channel, str) else None,
                metadata={"native_message": msg},
            )
        )
    return tuple(out)


def _extract_generic_messages(data: dict[str, Any]) -> tuple[MessageData, ...]:
    if isinstance(data.get("mapping"), dict):
        return _extract_chatgpt_messages(data)
    raw_msgs = data.get("chat_messages") or data.get("messages") or data.get("responses") or []
    out: list[MessageData] = []
    for entry in raw_msgs:
        if not isinstance(entry, dict):
            continue
        mid = str(entry.get("uuid") or entry.get("responseId") or entry.get("id") or "")
        if not mid:
            continue
        sender = str(entry.get("sender") or entry.get("role") or "").lower()
        role = "user" if sender in ("human", "user") else "assistant"
        text = entry.get("text") or entry.get("message")
        raw_content = entry.get("content")
        parts = _text_parts(raw_content) if isinstance(raw_content, list) else []
        if not parts and isinstance(text, str) and text:
            parts = [Content("text", text=text)]
        resource_parts = tuple(
            Content(
                "resource",
                resource=Attachment(
                    id=str(att.get("id") or att.get("file_id") or ""),
                    name=str(att.get("file_name") or att.get("name") or "file"),
                    mime_type=att.get("file_type") or att.get("mime_type"),
                ),
            )
            for att in (entry.get("attachments") or entry.get("files") or ())
            if isinstance(att, dict)
        )
        out.append(
            MessageData(
                id=mid,
                role=role,
                content=tuple(parts) + resource_parts,
                metadata={"native_message": entry},
            )
        )
    return tuple(out)


def parse_conversation(raw: str, fallback_id: str = "") -> Conversation:
    data = _loads_json(raw)
    if isinstance(data, list):
        messages: list[MessageData] = []
        turns = data[0] if data and isinstance(data[0], list) else []
        for idx, turn in enumerate(reversed(turns)):
            if not isinstance(turn, list):
                continue
            rid = (
                turn[0][1]
                if isinstance(turn[0], list) and len(turn[0]) > 1 and isinstance(turn[0][1], str)
                else f"turn-{idx}"
            )
            user_text: str | None = None
            if (
                len(turn) > 2
                and isinstance(turn[2], list)
                and turn[2]
                and isinstance(turn[2][0], list)
                and turn[2][0]
                and isinstance(turn[2][0][0], str)
            ):
                user_text = turn[2][0][0]
            if user_text:
                messages.append(
                    MessageData(
                        id=f"{rid}:user",
                        role="user",
                        content=(Content("text", text=user_text),),
                        metadata={"native": turn, "turn_id": rid},
                    )
                )
            model_text: str | None = None
            thoughts_text: str | None = None
            cand_id: str | None = None
            if (
                len(turn) > 3
                and isinstance(turn[3], list)
                and turn[3]
                and isinstance(turn[3][0], list)
                and turn[3][0]
                and isinstance(turn[3][0][0], list)
            ):
                cand = turn[3][0][0]
                if cand and isinstance(cand[0], str):
                    cand_id = cand[0]
                if (
                    len(cand) > 1
                    and isinstance(cand[1], list)
                    and cand[1]
                    and isinstance(cand[1][0], str)
                ):
                    model_text = cand[1][0]
                if (
                    isinstance(model_text, str)
                    and (
                        model_text.startswith("http://googleusercontent.com/card_content/")
                        or model_text.startswith("https://googleusercontent.com/card_content/")
                    )
                    and len(cand) > 22
                    and isinstance(cand[22], list)
                    and cand[22]
                    and isinstance(cand[22][0], str)
                ):
                    model_text = cand[22][0]
                if (
                    len(cand) > 37
                    and isinstance(cand[37], list)
                    and cand[37]
                    and isinstance(cand[37][0], list)
                    and cand[37][0]
                    and isinstance(cand[37][0][0], str)
                ):
                    thoughts_text = cand[37][0][0].strip() or None
            if thoughts_text:
                messages.append(
                    MessageData(
                        id=f"{rid}:model:thoughts",
                        role="assistant",
                        content=(Content("text", text=thoughts_text),),
                        channel="analysis",
                        metadata={"native": turn, "turn_id": rid, "candidate_id": cand_id},
                    )
                )
            if model_text is not None or (not user_text and not thoughts_text):
                messages.append(
                    MessageData(
                        id=f"{rid}:model" if model_text is not None else rid,
                        role="assistant",
                        content=(Content("text", text=model_text),) if model_text else (),
                        channel="final",
                        metadata={"native": turn, "turn_id": rid, "candidate_id": cand_id},
                    )
                )
        return Conversation(id=fallback_id, title=DEFAULT_CHAT_TITLE, messages=tuple(messages))
    if not isinstance(data, dict):
        return Conversation(id=fallback_id, title=DEFAULT_CHAT_TITLE)
    cid = str(
        data.get("conversation_id")
        or data.get("uuid")
        or data.get("id")
        or data.get("branched_from_conversation_id")
        or fallback_id
    )
    title = str(data.get("title") or data.get("name") or DEFAULT_CHAT_TITLE)
    pid = (
        data.get("project_id")
        or data.get("project_uuid")
        or data.get("workspaceId")
        or data.get("gizmo_id")
        or data.get("conversation_template_id")
    )
    project = ProjectData(str(pid), "") if isinstance(pid, str) and pid else None
    return Conversation(
        id=cid,
        title=title,
        messages=_extract_generic_messages(data),
        project=project,
        metadata=dict(data),
    )


def _project_from_dict(data: dict[str, Any]) -> ProjectData:
    gizmo = data.get("gizmo")
    if isinstance(gizmo, dict):
        display = gizmo.get("display") or {}
        pid = str(gizmo.get("id") or data.get("id") or "")
        name = str(display.get("name") or gizmo.get("name") or "")
        instr = gizmo.get("instructions")
    else:
        pid = str(data.get("id") or data.get("uuid") or data.get("workspaceId") or "")
        name = str(data.get("name") or data.get("title") or "")
        instr = (
            data.get("instructions")
            or data.get("prompt_template")
            or data.get("customPersonality")
            or data.get("customInstructions")
        )
    raw_items: list[dict[str, Any]] = []
    seen_res_ids: set[str] = set()
    for group in (data.get("docs") or (), data.get("files") or ()):
        if not isinstance(group, (list, tuple)):
            continue
        for f in group:
            if not isinstance(f, dict):
                continue
            rid = str(
                f.get("id")
                or f.get("uuid")
                or f.get("file_id")
                or f.get("assetId")
                or f.get("path")
                or f.get("fileName")
                or ""
            )
            if rid and rid in seen_res_ids:
                continue
            if rid:
                seen_res_ids.add(rid)
            raw_items.append(f)

    resources = tuple(
        Attachment(
            id=str(
                f.get("id")
                or f.get("uuid")
                or f.get("file_id")
                or f.get("assetId")
                or f.get("path")
                or f.get("fileName")
                or ""
            ),
            name=str(f.get("name") or f.get("file_name") or f.get("fileName") or "file"),
            mime_type=f.get("mime_type") or f.get("mimeType"),
            metadata=dict(f),
        )
        for f in raw_items
    )
    return ProjectData(
        id=pid,
        name=name,
        instructions=str(instr) if isinstance(instr, str) else None,
        resources=resources,
        metadata=dict(data),
    )


def parse_projects_page(raw: str) -> Page[ProjectData]:
    data = _loads_json(raw)
    if isinstance(data, list):
        projects = tuple(_project_from_dict(entry) for entry in data if isinstance(entry, dict))
        return Page(projects, None)
    if not isinstance(data, dict):
        return Page(())
    cursor = data.get("cursor") or data.get("next_cursor")
    items = data.get("items") or data.get("workspaces") or data.get("projects") or []
    projects = tuple(_project_from_dict(entry) for entry in items if isinstance(entry, dict))
    return Page(projects, str(cursor) if isinstance(cursor, str) and cursor else None)


def parse_project(raw: str) -> ProjectData:
    data = _loads_json(raw)
    if not isinstance(data, dict):
        raise RemoteNotFound("Project not found")
    return _project_from_dict(data)


def parse_project_options(raw: str) -> ProjectOptions:
    data = _loads_json(raw)
    if not isinstance(data, dict):
        return ProjectOptions()
    return ProjectOptions(
        fields=tuple(str(x) for x in (data.get("fields") or ())),
        sources=tuple(dict(s) for s in (data.get("sources") or ()) if isinstance(s, Mapping)),
        remove_sources=bool(data.get("remove_sources", False)),
    )


def parse_audio_limits(provider_name: str, raw: str) -> AudioLimits:
    base = default_audio_limits(provider_name)
    data = _loads_json(raw)
    if not isinstance(data, dict):
        return base
    fmts: set[AudioFormat] = set()
    for s in data.get("supported_formats") or ():
        with contextlib.suppress(ValueError):
            fmts.add(AudioFormat.parse(str(s)))

    def _opt_float(val: Any) -> float | None:
        return float(val) if isinstance(val, (int, float)) and not isinstance(val, bool) else None

    def _opt_int(val: Any) -> int | None:
        return int(val) if isinstance(val, (int, float)) and not isinstance(val, bool) else None

    sr_raw = data.get("supported_sample_rates")
    ch_raw = data.get("supported_channels")
    lang_raw = data.get("supported_languages")
    lk_raw = data.get("limit_kinds")

    return AudioLimits(
        provider=str(data.get("provider") or base.provider),
        supported_formats=frozenset(fmts) if fmts else base.supported_formats,
        default_sample_rate=int(data.get("default_sample_rate") or base.default_sample_rate),
        default_channels=int(data.get("default_channels") or base.default_channels),
        max_duration_seconds=_opt_float(data["max_duration_seconds"])
        if "max_duration_seconds" in data
        else base.max_duration_seconds,
        max_bytes=_opt_int(data["max_bytes"]) if "max_bytes" in data else base.max_bytes,
        max_utterance_seconds=_opt_float(data["max_utterance_seconds"])
        if "max_utterance_seconds" in data
        else base.max_utterance_seconds,
        silence_timeout_seconds=_opt_float(data["silence_timeout_seconds"])
        if "silence_timeout_seconds" in data
        else base.silence_timeout_seconds,
        supports_language_hint=bool(
            data.get("supports_language_hint", base.supports_language_hint)
        ),
        supports_auto_language=bool(data.get("supports_auto_language", False)),
        supports_live_stream=bool(data.get("supports_live_stream", base.supports_live_stream)),
        supports_partial_transcript=bool(data.get("supports_partial_transcript", True)),
        supports_final_transcript=bool(data.get("supports_final_transcript", True)),
        supports_conversation_context=bool(
            data.get("supports_conversation_context", base.supports_conversation_context)
        ),
        supports_audio_context_prompt=bool(data.get("supports_audio_context_prompt", False)),
        requires_resampling=bool(data.get("requires_resampling", base.requires_resampling)),
        max_buffer_bytes=_opt_int(data.get("max_buffer_bytes")),
        session_ttl_ms=_opt_int(data.get("session_ttl_ms")),
        max_concurrent_sessions=_opt_int(data.get("max_concurrent_sessions")),
        supported_sample_rates=tuple(int(x) for x in sr_raw) if isinstance(sr_raw, list) else None,
        supported_channels=tuple(int(x) for x in ch_raw) if isinstance(ch_raw, list) else None,
        supported_languages=tuple(str(x) for x in lang_raw) if isinstance(lang_raw, list) else None,
        limit_kinds={str(k): str(v) for k, v in lk_raw.items()} if isinstance(lk_raw, dict) else {},
    )


def parse_transcription_event(raw_ev: Mapping[str, Any]) -> TranscriptionEvent:
    ev_type: TranscriptionEventType = _TRANSCRIBE_KIND_MAP.get(
        int(raw_ev.get("kind") or 4), "partial"
    )
    text = str(raw_ev.get("text") or "")

    def _opt_int_ev(key: str) -> int | None:
        v = raw_ev.get(key)
        return int(v) if isinstance(v, int) and not isinstance(v, bool) else None

    return TranscriptionEvent(
        type=ev_type,
        text=text,
        delta=text if ev_type in ("partial", "final") else "",
        is_final=bool(raw_ev.get("is_final", False)),
        utterance_id=str(raw_ev.get("utterance_id")) if raw_ev.get("utterance_id") else None,
        revision=_opt_int_ev("revision"),
        audio_start_ms=_opt_int_ev("audio_start_ms"),
        audio_duration_ms=_opt_int_ev("audio_duration_ms"),
        session_expires_at_ms=_opt_int_ev("session_expires_at_ms"),
        raw=dict(raw_ev),
    )


def parse_transcription_result(
    provider_name: str, raw_json: str, events: tuple[TranscriptionEvent, ...]
) -> TranscriptionResult:
    data = _loads_json(raw_json)
    if not isinstance(data, dict):
        data = {}
    return TranscriptionResult(
        text=str(data.get("text") or ""),
        provider=str(data.get("provider") or provider_name),
        language=str(data["language"]) if data.get("language") else None,
        duration_seconds=float(data["duration_seconds"])
        if data.get("duration_seconds") is not None
        else None,
        events=events,
        metadata=dict(data),
    )


def response_from_research_json(
    provider: Any, chat: Any, response: Any, state: ResearchState, raw: str
) -> Any:
    data = _loads_json(raw)
    if not isinstance(data, dict):
        return response
    if "markdown" in data or "title" in data:
        return build_research_response(
            chat,
            response,
            state,
            data,
            artifact_type=getattr(provider, "_artifact_type", None),
            source_type=getattr(provider, "_source_type", None),
        )
    return response


def research_poll_outcome(
    provider: Any, chat: Any, response: Any, state: ResearchState, raw: str
) -> Any | None:
    data = _loads_json(raw)
    status = str((data.get("status") if isinstance(data, dict) else "") or "").lower()
    if status in ("completed", "done", "finished"):
        return response_from_research_json(provider, chat, response, state, raw)
    if status in ("failed", "error"):
        return with_research_status(chat, response, state, ResearchStatus.FAILED)
    if status == "cancelled":
        return with_research_status(chat, response, state, ResearchStatus.CANCELLED)
    return None


class _StreamTranslatorState:
    def __init__(self) -> None:
        self.bound_cid: str | None = None
        self.last_research_state: ResearchState | None = None

    def convert(self, ev: Mapping[str, Any]) -> list[ProviderStreamEvent]:
        core = require_core()
        kind = int(ev.get("kind") or 0)
        part_id = str(ev.get("part_id") or "") or None
        text = str(ev.get("text") or "")
        meta_raw = str(ev.get("metadata_json") or "")
        raw_meta = _loads_json(meta_raw) if meta_raw else {}
        meta = raw_meta if isinstance(raw_meta, dict) else {}
        out: list[ProviderStreamEvent] = []

        cid = meta.get("conversation_id") or meta.get("chat_id")
        if isinstance(cid, str) and cid and cid != self.bound_cid:
            self.bound_cid = cid
            out.append(ConversationBound(cid))

        if kind in (core.WP_EVENT_THINKING_BEGIN, core.WP_EVENT_THINKING_DELTA):
            if text:
                out.append(ThoughtDelta(text, part_id=part_id))
        elif kind == core.WP_EVENT_THINKING_REPLACE:
            out.append(TextReplacement(text, channel="analysis", part_id=part_id))
        elif kind == core.WP_EVENT_THINKING_END:
            if part_id:
                out.append(PartClosed(part_id, channel="analysis"))
        elif kind in (core.WP_EVENT_OUTPUT_BEGIN, core.WP_EVENT_OUTPUT_DELTA):
            if text:
                out.append(TextDelta(text, channel="final", part_id=part_id))
        elif kind == core.WP_EVENT_OUTPUT_REPLACE:
            out.append(TextReplacement(text, channel="final", part_id=part_id))
        elif kind == core.WP_EVENT_OUTPUT_END:
            if part_id:
                out.append(PartClosed(part_id, channel="final"))
        elif kind == core.WP_EVENT_VERIFICATION_BEGIN:
            out.append(ResponseVerifying())
        elif kind == core.WP_EVENT_GENERATION_END:
            out.append(ResponseComplete())
            if meta.get("message_id") or meta.get("user_message_id") or meta.get("model"):
                out.append(
                    MessageMetadata(
                        message_id=meta.get("message_id"),
                        user_message_id=meta.get("user_message_id"),
                        model=meta.get("model"),
                        effort=meta.get("effort"),
                    )
                )
        elif kind == core.WP_EVENT_RESPONSE_PARTS_RESOLVED:
            out.append(
                MessageMetadata(
                    message_id=meta.get("message_id"),
                    user_message_id=meta.get("user_message_id"),
                    model=meta.get("model"),
                    effort=meta.get("effort"),
                    sources=tuple(s for s in (meta.get("sources") or ()) if isinstance(s, dict)),
                    files=tuple(f for f in (meta.get("files") or ()) if isinstance(f, dict)),
                    research=self.last_research_state,
                )
            )
        elif kind == core.WP_EVENT_SOURCE_DISCOVERED:
            if isinstance(raw_meta, list):
                sources: list[dict[str, Any]] = []
                for item in raw_meta:
                    if isinstance(item, dict):
                        sources.append(dict(item))
                    elif isinstance(item, str) and item:
                        sources.append({"url": item})
                if sources:
                    out.append(MessageMetadata(sources=tuple(sources)))
            elif meta or text:
                src = dict(meta)
                if text and "url" not in src:
                    src["url"] = text
                out.append(MessageMetadata(sources=(src,)))
        elif kind == core.WP_EVENT_ARTIFACT_DISCOVERED:
            files: list[dict[str, Any]] = []
            if isinstance(raw_meta, list):
                for item in raw_meta:
                    if isinstance(item, dict):
                        files.append(dict(item))
                    elif isinstance(item, str) and item:
                        files.append(
                            {
                                "kind": "image",
                                "name": text or "generated-image",
                                "url": item,
                                "download_url": item,
                                "mime_type": "image/png",
                            }
                        )
            elif meta or text:
                fentry = dict(meta)
                if text and not fentry.get("name"):
                    fentry["name"] = text
                files.append(fentry)
            if files:
                out.append(MessageMetadata(files=tuple(files)))
            out.append(
                ProviderToolEvent(
                    part_id=part_id,
                    tool="artifact",
                    text=text,
                    content_type=meta.get("mime_type"),
                    metadata=meta,
                )
            )
        elif kind == core.WP_EVENT_RESEARCH_PLAN_READY:
            plan_data = meta.get("plan") if isinstance(meta.get("plan"), dict) else {}
            plan = ResearchPlan(
                plan_id=plan_data.get("plan_id") or meta.get("session_id"),
                title=str(plan_data.get("title") or meta.get("title") or text or "Research Plan"),
                steps=tuple(str(s) for s in (plan_data.get("steps") or ())),
            )
            state = ResearchState(
                status=_RESEARCH_STATUS_MAP.get(
                    int(ev.get("research_status") or 1), ResearchStatus.WAITING_FOR_APPROVAL
                ),
                session_id=meta.get("session_id") or self.bound_cid,
                plan=plan,
                conversation_id=self.bound_cid,
                message_id=meta.get("message_id"),
                metadata=meta,
            )
            self.last_research_state = state
            out.append(ResearchPlanReceived(plan=plan, state=state))
        elif kind == core.WP_EVENT_RESEARCH_PROGRESS:
            status = _RESEARCH_STATUS_MAP.get(
                int(ev.get("research_status") or 2), ResearchStatus.RUNNING
            )
            state = ResearchState(
                status=status,
                session_id=meta.get("session_id") or self.bound_cid,
                conversation_id=self.bound_cid,
                metadata=meta,
            )
            self.last_research_state = state
            out.append(ResearchProgress(status=status, message=text, state=state))
        elif kind == core.WP_EVENT_TOOL_EVENT:
            out.append(
                ProviderToolEvent(
                    part_id=part_id,
                    tool=str(meta.get("tool") or "tool"),
                    role=str(meta.get("role") or "tool"),
                    text=text,
                    delta=str(meta.get("delta") or text),
                    content_type=meta.get("content_type"),
                    recipient=meta.get("recipient"),
                    metadata=meta,
                )
            )
        return out


class _NativeClient:
    """Single shared manager over ``_core.Account`` and ``_core.Client``."""

    def __init__(self, account: Any, provider_type: WebAIProviderType | str) -> None:
        self._account = account
        self.provider_name = WebAIProviderType.parse(provider_type).value
        self._lock = threading.Lock()
        self._open_lock = threading.Lock()
        self._async_open_locks: Any = None
        self._attached_reactor: Any = None
        self._native_account: Any = None
        self._native_client: Any = None

    def _load_cookie_map(self) -> dict[str, str]:
        payload = self._account.store().load()
        cookies = extract_cookie_map(payload)
        if not cookies:
            raise AccountPaused("Reverify your session once through the Accounts section")
        return cookies

    def ensure_client_unopened(self) -> Any:
        core = require_core()
        with self._lock:
            if self._native_client is None:
                cookies = self._load_cookie_map()
                rt = default_runtime()
                try:
                    self._native_account = core.Account(
                        rt,
                        self.provider_name,
                        cookies,
                        id=str(self._account.id),
                        name=str(self._account.name or ""),
                        is_active=bool(getattr(self._account, "is_active", True)),
                    )
                    self._native_client = core.Client(rt, self._native_account)
                except core.CoreError as exc:
                    raise translate_core_error(exc) from None
            return self._native_client

    def ensure_client(self, *, opened: bool = False) -> Any:
        core = require_core()
        client = self.ensure_client_unopened()
        if opened:
            with self._open_lock:
                if (
                    client is self._native_client
                    and client.lifecycle_state() != core.WP_LIFECYCLE_OPEN
                ):
                    call_native(client.open)
        return client

    async def ensure_client_async(self, *, opened: bool = False) -> tuple[Any, Any]:
        import asyncio
        from weakref import WeakKeyDictionary

        from ._async_reactor import get_asyncio_reactor

        core = require_core()
        reactor = get_asyncio_reactor()
        client = self.ensure_client_unopened()
        call_native(client.attach_reactor, reactor.raw)
        with self._lock:
            self._attached_reactor = reactor
        if opened:
            loop = asyncio.get_running_loop()
            with self._lock:
                if self._async_open_locks is None:
                    self._async_open_locks = WeakKeyDictionary()
                open_lock = self._async_open_locks.get(loop)
                if open_lock is None:
                    open_lock = asyncio.Lock()
                    self._async_open_locks[loop] = open_lock
            async with open_lock:
                if (
                    client is self._native_client
                    and client.lifecycle_state() != core.WP_LIFECYCLE_OPEN
                ):
                    await reactor.call_status(client.open_async)
        return client, reactor

    def close(self) -> None:
        with self._lock:
            client = self._native_client
            self._native_client = None
            self._native_account = None
            self._attached_reactor = None
        if client is not None:
            with contextlib.suppress(Exception):
                client.close()

    async def close_async(self) -> None:
        with self._lock:
            client = self._native_client
            reactor = self._attached_reactor
            self._native_client = None
            self._native_account = None
            self._attached_reactor = None
        if client is None:
            return
        if reactor is not None and not reactor.closed and not reactor.loop.is_closed():
            try:
                await reactor.call_status(client.close_async)
                return
            except Exception:
                pass
        with contextlib.suppress(Exception):
            client.close()

    def session_status(self) -> SessionStatus:
        has_saved = session_exists(self._account.store())
        with self._lock:
            client = self._native_client
        if client is not None and _core and client.lifecycle_state() == _core.WP_LIFECYCLE_OPEN:
            return SessionStatus(SessionState.AUTHENTICATED, has_saved)
        return SessionStatus(
            SessionState.UNKNOWN if has_saved else SessionState.LOGIN_REQUIRED, has_saved
        )

    def delete_saved_session(self) -> None:
        with contextlib.suppress(Exception):
            delete_session(self._account.store())

    @staticmethod
    def _send_stream_call(
        client: Any,
        request: ProviderRequest,
        cancel_token: Any,
        on_event: Callable[[dict[str, Any]], bool],
    ) -> dict[str, Any]:
        return client.chats_send_stream(
            request.prompt,
            on_event,
            chat_id=request.conversation_id or "",
            model=request.model or "",
            effort=request.effort or "",
            tool=_to_tool_code(request.tool),
            temporary=bool(request.temporary),
            cancel_token=cancel_token,
            action=_to_action_code(request.action),
            target_message_id=request.message_id or "",
            tool_timeout_ms=int((request.tool_timeout or 0) * 1000),
            project_id=request.project_id or "",
            attachments=_attachment_dicts(request.attachments),
        )

    def stream_events(self, client: Any, request: ProviderRequest) -> Iterator[ProviderStreamEvent]:
        import queue

        core = require_core()
        cancel_token = core.CancelToken()
        translator = _StreamTranslatorState()
        q: queue.SimpleQueue[tuple[str, Any]] = queue.SimpleQueue()

        def on_event(ev: dict[str, Any]) -> bool:
            q.put(("ev", ev))
            return True

        def worker() -> None:
            try:
                q.put(("done", self._send_stream_call(client, request, cancel_token, on_event)))
            except BaseException as exc:
                q.put(("err", exc))

        thread = threading.Thread(target=worker, daemon=True)
        thread.start()
        try:
            while True:
                kind, payload = q.get()
                if kind == "ev":
                    yield from translator.convert(payload)
                elif kind == "done":
                    _record_native_timing(payload)
                    break
                else:
                    if isinstance(payload, core.CoreError):
                        raise translate_core_error(payload) from None
                    raise payload
        finally:
            cancel_token.cancel()
            thread.join(timeout=2.0)

    async def stream_events_async(
        self, ensure_fn: Callable[..., Any], request: ProviderRequest
    ) -> AsyncIterator[ProviderStreamEvent]:
        import asyncio
        import inspect

        core = require_core()
        result = ensure_fn(opened=True)
        resolved = (
            await result if inspect.isawaitable(result) else await asyncio.to_thread(lambda: result)
        )
        if isinstance(resolved, tuple) and len(resolved) == 2:
            client, reactor = resolved
        else:
            client, reactor = resolved, None

        if reactor is not None:
            from ._async_reactor import stream_operation_async

            async for item in stream_operation_async(client, reactor, request):
                yield item
            return

        loop = asyncio.get_running_loop()
        cancel_token = core.CancelToken()
        translator = _StreamTranslatorState()
        q: asyncio.Queue[tuple[str, Any]] = asyncio.Queue()

        def on_event(ev: dict[str, Any]) -> bool:
            loop.call_soon_threadsafe(q.put_nowait, ("ev", ev))
            return True

        async def driver() -> None:
            try:
                timing = await asyncio.to_thread(
                    self._send_stream_call, client, request, cancel_token, on_event
                )
                await q.put(("done", timing))
            except BaseException as exc:
                await q.put(("err", exc))

        task = asyncio.create_task(driver())
        try:
            while True:
                kind, payload = await q.get()
                if kind == "ev":
                    for mapped in translator.convert(payload):
                        yield mapped
                elif kind == "done":
                    _record_native_timing(payload)
                    break
                else:
                    if isinstance(payload, core.CoreError):
                        raise translate_core_error(payload) from None
                    raise payload
        finally:
            cancel_token.cancel()
            await asyncio.gather(task, return_exceptions=True)

    @staticmethod
    def upload_project_resource(
        client: Any, project_id: str, kind: str, **values: Any
    ) -> ProjectData:
        if kind == "file" or "file" in values or "path" in values:
            from .resources.audio.audio import read_audio_bytes

            data, filename = read_audio_bytes(values.get("file") or values.get("path"))
            mime = str(values.get("mime_type") or "")
            call_native(
                client.projects_attachments_upload,
                project_id,
                filename or "attachment.bin",
                data,
                mime_type=mime,
            )
        elif "text" in values or "content" in values:
            content = str(values.get("text") or values.get("content") or "")
            title = str(values.get("title") or values.get("name") or "note.txt")
            call_native(
                client.projects_attachments_upload,
                project_id,
                title,
                content.encode("utf-8"),
                mime_type="text/plain",
            )
        return parse_project(call_native(client.projects_get, project_id))

    @staticmethod
    async def upload_project_resource_async(
        client: Any, reactor: Any, project_id: str, kind: str, **values: Any
    ) -> ProjectData:
        if kind == "file" or "file" in values or "path" in values:
            from .resources.audio.audio import read_audio_bytes

            data, filename = read_audio_bytes(values.get("file") or values.get("path"))
            mime = str(values.get("mime_type") or "")
            await reactor.call_value(
                client.projects_attachments_upload_async,
                project_id,
                filename or "attachment.bin",
                data,
                mime_type=mime,
            )
        elif "text" in values or "content" in values:
            content = str(values.get("text") or values.get("content") or "")
            title = str(values.get("title") or values.get("name") or "note.txt")
            await reactor.call_value(
                client.projects_attachments_upload_async,
                project_id,
                title,
                content.encode("utf-8"),
                mime_type="text/plain",
            )
        return parse_project(await reactor.call_value(client.projects_get_async, project_id))

    @staticmethod
    def upload_file_descriptor(path: Any) -> dict[str, Any]:
        p = Path(path)
        return {"path": str(p), "name": p.name}


def resolve_research_ids(chat: Any, state: ResearchState) -> tuple[str, str]:
    sid = state.session_id or state.conversation_id or ""
    cid = getattr(chat, "remote_id", None) or state.conversation_id or ""
    return sid, cid


def sync_wait_research(
    provider: Any,
    client: Any,
    chat: Any,
    response: Any,
    state: ResearchState,
    timeout: float | None,
) -> Any:
    sid, cid = resolve_research_ids(chat, state)
    deadline = (time.monotonic() + timeout) if timeout else None
    delay = 0.25
    while True:
        raw = call_native(client.research_poll, sid, chat_id=cid)
        outcome = research_poll_outcome(provider, chat, response, state, raw)
        if outcome is not None:
            return outcome
        if deadline is not None and time.monotonic() >= deadline:
            return with_research_status(chat, response, state, ResearchStatus.PAUSED)
        time.sleep(delay)
        delay = min(delay * 1.5, 2.0)


async def async_wait_research(
    provider: Any,
    ensure_fn: Callable[..., Any],
    chat: Any,
    response: Any,
    state: ResearchState,
    timeout: float | None,
) -> Any:
    import asyncio
    import inspect

    result = ensure_fn(opened=True)
    if inspect.isawaitable(result):
        resolved = await result
    else:
        resolved = result
    if isinstance(resolved, tuple) and len(resolved) == 2:
        client, reactor = resolved
    else:
        client, reactor = resolved, None

    sid, cid = resolve_research_ids(chat, state)
    deadline = (time.monotonic() + timeout) if timeout else None
    delay = 0.25
    while True:
        if reactor is not None:
            raw = await reactor.call_value(client.research_poll_async, sid, chat_id=cid)
        else:
            raw = await asyncio.to_thread(call_native, client.research_poll, sid, chat_id=cid)
        outcome = research_poll_outcome(provider, chat, response, state, raw)
        if outcome is not None:
            return outcome
        if deadline is not None and time.monotonic() >= deadline:
            return with_research_status(chat, response, state, ResearchStatus.PAUSED)
        await asyncio.sleep(delay)
        delay = min(delay * 1.5, 2.0)
