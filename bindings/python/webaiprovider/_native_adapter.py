"""Unified native C ABI adapters for sync/async Python providers, audio, and models."""

from __future__ import annotations

import asyncio
import contextlib
import json
import queue
import threading
import time
from collections.abc import AsyncIterable, AsyncIterator, Iterable, Iterator, Mapping, Sequence
from pathlib import Path
from typing import Any

from ._native_bridge import _core, default_runtime, translate_core_error
from .accounts.account import extract_cookie_map
from .accounts.credentials import delete_session, session_exists
from .accounts.status import SessionState, SessionStatus
from .base import Capability, WebAIProviderType
from .collections import Page
from .core.timing import current_send_timing
from .errors import AccountPaused, ConfigurationError, FeatureUnavailable, RemoteNotFound
from .resources.audio.collections import (
    AsyncAudioCollection,
    AsyncTranscriptionSession,
    AudioCollection,
    TranscriptionSession,
    chunk_bytes,
    read_audio_bytes,
    validate_audio_source,
    validate_stream_parameters,
)
from .resources.audio.types import (
    AudioFormat,
    AudioLimits,
    AudioSource,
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
}

_AUDIO_LIMITS_DEFAULTS: dict[str, AudioLimits] = {
    "chatgpt": AudioLimits(
        provider="chatgpt",
        supported_formats=frozenset(
            {AudioFormat.PCM16, AudioFormat.WAV, AudioFormat.WEBM_OPUS, AudioFormat.MP4_AAC}
        ),
        default_sample_rate=24000,
        default_channels=1,
        max_duration_seconds=300.0,
        max_bytes=25 * 1024 * 1024,
        max_utterance_seconds=30.0,
        supports_language_hint=True,
        supports_live_stream=True,
        supports_conversation_context=True,
    ),
    "claude": AudioLimits(
        provider="claude",
        supported_formats=frozenset({AudioFormat.PCM16, AudioFormat.WAV, AudioFormat.OPUS}),
        default_sample_rate=16000,
        default_channels=1,
        max_duration_seconds=600.0,
        supports_language_hint=True,
        supports_live_stream=True,
        supports_conversation_context=True,
    ),
    "gemini": AudioLimits(
        provider="gemini",
        supported_formats=frozenset(
            {
                AudioFormat.PCM16,
                AudioFormat.WAV,
                AudioFormat.WEBM_OPUS,
                AudioFormat.OGG_VORBIS,
                AudioFormat.MP4_AAC,
            }
        ),
        default_sample_rate=16000,
        default_channels=1,
        max_duration_seconds=60.0,
        supports_language_hint=True,
        supports_live_stream=True,
        supports_conversation_context=False,
    ),
    "grok": AudioLimits(
        provider="grok",
        supported_formats=frozenset({AudioFormat.PCM16, AudioFormat.WAV}),
        default_sample_rate=16000,
        default_channels=1,
        supports_language_hint=False,
        supports_live_stream=True,
        supports_conversation_context=False,
    ),
}


def require_core() -> Any:
    if _core is None:
        raise ConfigurationError(
            "Native extension webaiprovider._core is required; rebuild libwebaiprovider bindings"
        )
    return _core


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
    if not raw or not raw.strip():
        return {}
    return json.loads(raw)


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
            out.append(dict(item))
        else:
            entry: dict[str, Any] = {}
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


def _parse_models_catalog(provider_name: str, raw: str) -> ModelCatalog:
    data = _loads_json(raw)
    if isinstance(data, list):
        items = data
        default_model = None
    elif isinstance(data, dict):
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
        raw_efforts = entry.get("thinking_efforts") or entry.get("efforts") or ()
        efforts: list[EffortOption] = []
        for eff in raw_efforts:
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
    )
    project = ProjectData(str(pid), "") if isinstance(pid, str) and pid else None
    return Conversation(id=cid, title=title, project=project, metadata=dict(entry))


def _parse_chats_page(raw: str) -> Page[Conversation]:
    data = _loads_json(raw)
    next_cursor: str | None = None
    items: list[Conversation] = []
    if isinstance(data, dict):
        cursor = data.get("cursor") or data.get("next_cursor")
        if isinstance(cursor, str) and cursor:
            next_cursor = cursor
        raw_list = data.get("items") or data.get("conversations") or data.get("chats") or []
    elif isinstance(data, list):
        # Gemini MaZiqc batchexecute often returns nested list structures.
        raw_list = []
        if data and isinstance(data[0], list):
            for row in data[0]:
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
            if len(data) > 1 and isinstance(data[1], str) and data[1]:
                next_cursor = data[1]
            return Page(tuple(items), next_cursor)
    else:
        return Page(())

    for entry in raw_list:
        if isinstance(entry, dict):
            conv = _conversation_from_entry(entry)
            if conv is not None:
                items.append(conv)
    return Page(tuple(items), next_cursor)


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
        if isinstance(node, dict):
            chain.append(node)
            node_id = node.get("parent")
        else:
            break
    if not chain:
        chain = [v for v in mapping.values() if isinstance(v, dict)]
    else:
        chain.reverse()

    out: list[MessageData] = []
    for node in chain:
        msg = node.get("message")
        if not isinstance(msg, dict):
            continue
        author = msg.get("author") or {}
        role = str(author.get("role") or "")
        if role not in ("user", "assistant"):
            continue
        mid = str(msg.get("id") or node.get("id") or "")
        content_obj = msg.get("content") or {}
        raw_parts = content_obj.get("parts") or ()
        channel = content_obj.get("channel")
        parts: list[Content] = []
        for part in raw_parts:
            if isinstance(part, str) and part:
                parts.append(Content("text", text=part))
            elif isinstance(part, dict) and isinstance(part.get("text"), str):
                parts.append(Content("text", text=part["text"]))
        if mid:
            out.append(
                MessageData(
                    id=mid,
                    role=role,
                    content=tuple(parts),
                    channel=str(channel) if isinstance(channel, str) else None,
                    metadata={"native_message": msg},
                )
            )
    return tuple(out)


def _extract_generic_messages(data: dict[str, Any]) -> tuple[MessageData, ...]:
    if "mapping" in data and isinstance(data["mapping"], dict):
        return _extract_chatgpt_messages(data)
    raw_msgs = data.get("chat_messages") or data.get("messages") or data.get("responses") or []
    out: list[MessageData] = []
    for entry in raw_msgs:
        if not isinstance(entry, dict):
            continue
        mid = str(entry.get("uuid") or entry.get("responseId") or entry.get("id") or "")
        sender = str(entry.get("sender") or entry.get("role") or "").lower()
        role = "user" if sender in ("human", "user") else "assistant"
        parts: list[Content] = []
        text = entry.get("text") or entry.get("message")
        if isinstance(text, str) and text:
            parts.append(Content("text", text=text))
        for block in entry.get("content") or () if isinstance(entry.get("content"), list) else ():
            if isinstance(block, dict) and isinstance(block.get("text"), str):
                parts.append(Content("text", text=block["text"]))
        attachments: list[Attachment] = []
        for att in entry.get("attachments") or entry.get("files") or ():
            if isinstance(att, dict):
                attachments.append(
                    Attachment(
                        id=str(att.get("id") or att.get("file_id") or ""),
                        name=str(att.get("file_name") or att.get("name") or "file"),
                        media_type=att.get("file_type") or att.get("mime_type"),
                    )
                )
        if mid:
            out.append(
                MessageData(
                    id=mid,
                    role=role,
                    content=tuple(parts),
                    attachments=tuple(attachments),
                    metadata={"native_message": entry},
                )
            )
    return tuple(out)


def _parse_conversation(raw: str, fallback_id: str = "") -> Conversation:
    data = _loads_json(raw)
    if isinstance(data, list):
        # Gemini hNvQHb batchexecute turn list
        messages: list[MessageData] = []
        turns = data[0] if data and isinstance(data[0], list) else []
        for idx, turn in enumerate(turns):
            if not isinstance(turn, list):
                continue
            mid = f"turn-{idx}"
            if isinstance(turn[0], list) and len(turn[0]) > 1 and isinstance(turn[0][1], str):
                mid = turn[0][1]
            messages.append(
                MessageData(id=mid, role="assistant", content=(), metadata={"native": turn})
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
    pid = data.get("project_id") or data.get("project_uuid") or data.get("workspaceId")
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
            or data.get("customInstructions")
        )
    resources: list[Attachment] = []
    for f in data.get("files") or data.get("docs") or ():
        if isinstance(f, dict):
            resources.append(
                Attachment(
                    id=str(f.get("id") or f.get("uuid") or f.get("file_id") or ""),
                    name=str(f.get("name") or f.get("file_name") or f.get("fileName") or "file"),
                    mime_type=f.get("mime_type") or f.get("mimeType"),
                    metadata=dict(f),
                )
            )
    return ProjectData(
        id=pid,
        name=name,
        instructions=str(instr) if isinstance(instr, str) else None,
        resources=tuple(resources),
        metadata=dict(data),
    )


def _parse_projects_page(raw: str) -> Page[ProjectData]:
    data = _loads_json(raw)
    if isinstance(data, list):
        return Page(())
    if not isinstance(data, dict):
        return Page(())
    cursor = data.get("cursor") or data.get("next_cursor")
    items = data.get("items") or data.get("workspaces") or data.get("projects") or []
    projects = tuple(_project_from_dict(entry) for entry in items if isinstance(entry, dict))
    return Page(projects, str(cursor) if isinstance(cursor, str) and cursor else None)


def _parse_project(raw: str) -> ProjectData:
    data = _loads_json(raw)
    if not isinstance(data, dict):
        raise RemoteNotFound("Project not found")
    return _project_from_dict(data)


def _parse_project_options(raw: str) -> ProjectOptions:
    data = _loads_json(raw)
    if not isinstance(data, dict):
        return ProjectOptions()
    return ProjectOptions(
        fields=tuple(str(x) for x in (data.get("fields") or ())),
        sources=tuple(dict(s) for s in (data.get("sources") or ()) if isinstance(s, Mapping)),
        remove_sources=bool(data.get("remove_sources", False)),
    )


def _parse_audio_limits(provider_name: str, raw: str) -> AudioLimits:
    base = default_audio_limits(provider_name)
    data = _loads_json(raw)
    if not isinstance(data, dict):
        return base
    fmts: set[AudioFormat] = set()
    for s in data.get("supported_formats") or ():
        with contextlib.suppress(ValueError):
            fmts.add(AudioFormat.parse(str(s)))
    return AudioLimits(
        provider=str(data.get("provider") or base.provider),
        supported_formats=frozenset(fmts) if fmts else base.supported_formats,
        default_sample_rate=int(data.get("default_sample_rate") or base.default_sample_rate),
        default_channels=int(data.get("default_channels") or base.default_channels),
        max_duration_seconds=base.max_duration_seconds,
        max_bytes=base.max_bytes,
        max_utterance_seconds=base.max_utterance_seconds,
        silence_timeout_seconds=base.silence_timeout_seconds,
        supports_language_hint=bool(
            data.get("supports_language_hint", base.supports_language_hint)
        ),
        supports_live_stream=bool(data.get("supports_live_stream", base.supports_live_stream)),
        supports_conversation_context=bool(
            data.get("supports_conversation_context", base.supports_conversation_context)
        ),
        requires_resampling=bool(data.get("requires_resampling", base.requires_resampling)),
    )


def _parse_transcription_event(raw_ev: Mapping[str, Any]) -> TranscriptionEvent:
    kind_num = int(raw_ev.get("kind") or 4)
    ev_type: TranscriptionEventType = _TRANSCRIBE_KIND_MAP.get(kind_num, "partial")
    text = str(raw_ev.get("text") or "")
    return TranscriptionEvent(
        type=ev_type,
        text=text,
        delta=text if ev_type in ("partial", "final") else "",
        is_final=bool(raw_ev.get("is_final", False)),
        utterance_id=str(raw_ev.get("utterance_id")) if raw_ev.get("utterance_id") else None,
        raw=dict(raw_ev),
    )


def _parse_transcription_result(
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
        meta: dict[str, Any] = _loads_json(meta_raw) if meta_raw else {}
        if not isinstance(meta, dict):
            meta = {}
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
        elif kind == core.WP_EVENT_RESPONSE_PARTS_RESOLVED:
            sources = tuple(s for s in (meta.get("sources") or ()) if isinstance(s, dict))
            files = tuple(f for f in (meta.get("files") or ()) if isinstance(f, dict))
            out.append(
                MessageMetadata(
                    message_id=meta.get("message_id"),
                    user_message_id=meta.get("user_message_id"),
                    model=meta.get("model"),
                    effort=meta.get("effort"),
                    sources=sources,
                    files=files,
                    research=self.last_research_state,
                )
            )
        elif kind == core.WP_EVENT_SOURCE_DISCOVERED:
            if meta or text:
                src = dict(meta)
                if text and "url" not in src:
                    src["url"] = text
                out.append(MessageMetadata(sources=(src,)))
        elif kind == core.WP_EVENT_ARTIFACT_DISCOVERED:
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


class NativeTranscriptionSession(TranscriptionSession):
    def __init__(
        self,
        collection: NativeAudioCollection,
        fmt: AudioFormat,
        sample_rate: int,
        channels: int,
        language: str | None,
    ) -> None:
        super().__init__()
        self._collection = collection
        self._format = fmt
        self._sample_rate = sample_rate
        self._channels = channels
        self._language = language
        self._stream: Any = None
        self._events: list[TranscriptionEvent] = []
        self._cursor = 0

    def _on_native_event(self, raw_ev: Mapping[str, Any]) -> None:
        self._events.append(_parse_transcription_event(raw_ev))

    def _open(self) -> None:
        client = self._collection._provider._ensure_native_client(opened=True)
        try:
            self._stream = client.audio_open_stream(
                on_event=self._on_native_event,
                format=self._format.value,
                sample_rate=self._sample_rate,
                channels=self._channels,
                language=self._language or "",
            )
        except Exception as exc:
            if _core and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise

    def send(self, chunk: bytes) -> None:
        if self._stream is None:
            raise FeatureUnavailable(Capability.TRANSCRIBE, "audio_stream_not_open")
        try:
            self._stream.push(bytes(chunk))
        except Exception as exc:
            if _core and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise

    def finish(self) -> TranscriptionResult:
        if self._stream is None:
            raise FeatureUnavailable(Capability.TRANSCRIBE, "audio_stream_not_open")
        try:
            raw_json = self._stream.finish()
        except Exception as exc:
            if _core and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise
        finally:
            self._finished = True
            self._closed = True
            self._stream.close()
        return _parse_transcription_result(
            self._collection._provider_name, raw_json, tuple(self._events)
        )

    def cancel(self) -> None:
        if self._stream is not None and not self._closed:
            with contextlib.suppress(Exception):
                self._stream.cancel()
            with contextlib.suppress(Exception):
                self._stream.close()
        self._closed = True

    def events(self) -> Iterator[TranscriptionEvent]:
        while self._cursor < len(self._events):
            ev = self._events[self._cursor]
            self._cursor += 1
            yield ev


class AsyncNativeTranscriptionSession(AsyncTranscriptionSession):
    def __init__(
        self,
        collection: AsyncNativeAudioCollection,
        fmt: AudioFormat,
        sample_rate: int,
        channels: int,
        language: str | None,
    ) -> None:
        super().__init__()
        self._collection = collection
        self._format = fmt
        self._sample_rate = sample_rate
        self._channels = channels
        self._language = language
        self._stream: Any = None
        self._queue: asyncio.Queue[TranscriptionEvent | None] | None = None
        self._events: list[TranscriptionEvent] = []
        self._loop: asyncio.AbstractEventLoop | None = None

    def _on_native_event(self, raw_ev: Mapping[str, Any]) -> None:
        ev = _parse_transcription_event(raw_ev)
        self._events.append(ev)
        if self._queue is not None and self._loop is not None:
            self._loop.call_soon_threadsafe(self._queue.put_nowait, ev)

    async def _open(self) -> None:
        self._loop = asyncio.get_running_loop()
        self._queue = asyncio.Queue()
        client = await asyncio.to_thread(
            self._collection._provider._ensure_native_client, opened=True
        )
        try:
            self._stream = await asyncio.to_thread(
                client.audio_open_stream,
                on_event=self._on_native_event,
                format=self._format.value,
                sample_rate=self._sample_rate,
                channels=self._channels,
                language=self._language or "",
            )
        except Exception as exc:
            if _core and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise

    async def send(self, chunk: bytes) -> None:
        if self._stream is None:
            raise FeatureUnavailable(Capability.TRANSCRIBE, "audio_stream_not_open")
        try:
            await asyncio.to_thread(self._stream.push, bytes(chunk))
        except Exception as exc:
            if _core and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise

    async def finish(self) -> TranscriptionResult:
        if self._stream is None:
            raise FeatureUnavailable(Capability.TRANSCRIBE, "audio_stream_not_open")
        try:
            raw_json = await asyncio.to_thread(self._stream.finish)
        except Exception as exc:
            if _core and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise
        finally:
            self._finished = True
            self._closed = True
            await asyncio.to_thread(self._stream.close)
            if self._queue is not None:
                self._queue.put_nowait(None)
        return _parse_transcription_result(
            self._collection._provider_name, raw_json, tuple(self._events)
        )

    async def cancel(self) -> None:
        if self._stream is not None and not self._closed:
            with contextlib.suppress(Exception):
                await asyncio.to_thread(self._stream.cancel)
            with contextlib.suppress(Exception):
                await asyncio.to_thread(self._stream.close)
        self._closed = True
        if self._queue is not None:
            self._queue.put_nowait(None)

    async def events(self) -> AsyncIterator[TranscriptionEvent]:
        if self._queue is None:
            return
        while True:
            item = await self._queue.get()
            if item is None:
                break
            yield item


class NativeAudioCollection(AudioCollection):
    def __init__(self, provider: Any, provider_name: str) -> None:
        super().__init__(provider)
        self._provider_name = provider_name
        self._limits = default_audio_limits(provider_name)

    def transcribe(
        self,
        audio: AudioSource,
        *,
        language: str | None = None,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
        timeout: float | None = None,
        **options: Any,
    ) -> TranscriptionResult:
        del timeout, options
        self._provider._require_provider()
        data, info = validate_audio_source(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        client = self._provider._ensure_native_client(opened=True)
        captured: list[TranscriptionEvent] = []
        try:
            raw_json = client.audio_transcribe_stream(
                data,
                on_event=lambda ev: captured.append(_parse_transcription_event(ev)),
                format=info.format.value,
                sample_rate=info.sample_rate or self._limits.default_sample_rate,
                channels=info.channels or self._limits.default_channels,
                language=language or "",
            )
        except Exception as exc:
            if _core and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise
        return _parse_transcription_result(self._provider_name, raw_json, tuple(captured))

    def transcribe_stream(
        self,
        chunks: Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        **options: Any,
    ) -> Iterator[TranscriptionEvent]:
        del options
        self._provider._require_provider()
        fmt, rate, ch = validate_stream_parameters(
            self._limits,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
        )
        sess = NativeTranscriptionSession(self, fmt, rate, ch, language)
        with sess:
            for item in chunks:
                if item:
                    for sub in chunk_bytes(bytes(item), 4096):
                        sess.send(sub)
                        yield from sess.events()
            sess.finish()
            yield from sess.events()

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        **options: Any,
    ) -> TranscriptionSession:
        del options
        self._provider._require_provider()
        fmt, rate, ch = validate_stream_parameters(
            self._limits,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
        )
        return NativeTranscriptionSession(self, fmt, rate, ch, language)


class AsyncNativeAudioCollection(AsyncAudioCollection):
    def __init__(self, provider: Any, provider_name: str) -> None:
        super().__init__(provider)
        self._provider_name = provider_name
        self._limits = default_audio_limits(provider_name)

    async def transcribe(
        self,
        audio: AudioSource,
        *,
        language: str | None = None,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
        timeout: float | None = None,
        **options: Any,
    ) -> TranscriptionResult:
        del timeout, options
        self._provider._require_provider()
        data, info = validate_audio_source(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        client = await asyncio.to_thread(self._provider._ensure_native_client, opened=True)
        captured: list[TranscriptionEvent] = []
        try:
            raw_json = await asyncio.to_thread(
                client.audio_transcribe_stream,
                data,
                on_event=lambda ev: captured.append(_parse_transcription_event(ev)),
                format=info.format.value,
                sample_rate=info.sample_rate or self._limits.default_sample_rate,
                channels=info.channels or self._limits.default_channels,
                language=language or "",
            )
        except Exception as exc:
            if _core and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise
        return _parse_transcription_result(self._provider_name, raw_json, tuple(captured))

    async def transcribe_stream(
        self,
        chunks: AsyncIterable[bytes] | Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        **options: Any,
    ) -> AsyncIterator[TranscriptionEvent]:
        del options
        self._provider._require_provider()
        fmt, rate, ch = validate_stream_parameters(
            self._limits,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
        )
        from .resources.audio.collections import stream_async_session

        sess = AsyncNativeTranscriptionSession(self, fmt, rate, ch, language)
        async for ev in stream_async_session(sess, chunks):
            yield ev

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        **options: Any,
    ) -> AsyncTranscriptionSession:
        del options
        self._provider._require_provider()
        fmt, rate, ch = validate_stream_parameters(
            self._limits,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
        )
        return AsyncNativeTranscriptionSession(self, fmt, rate, ch, language)


class _NativeClientHolder:
    """Shared lazy holder managing `_core.Account` and `_core.Client` lifecycle."""

    def __init__(self, account: Any, provider_type: WebAIProviderType | str) -> None:
        self._account = account
        self._provider_name = WebAIProviderType.parse(provider_type).value
        self._lock = threading.Lock()
        self._native_account: Any = None
        self._native_client: Any = None

    def _load_cookie_map(self) -> dict[str, str]:
        try:
            payload = self._account.store().load()
        except AccountPaused:
            raise
        cookies = extract_cookie_map(payload)
        if not cookies:
            raise AccountPaused("Reverify your session once through the Accounts section")
        return cookies

    def ensure_client(self, *, opened: bool = False) -> Any:
        core = require_core()
        with self._lock:
            if self._native_client is None:
                cookies = self._load_cookie_map()
                rt = default_runtime()
                try:
                    self._native_account = core.Account(
                        rt,
                        self._provider_name,
                        cookies,
                        id=str(self._account.id),
                        name=str(self._account.name or ""),
                        is_active=bool(getattr(self._account, "is_active", True)),
                    )
                    self._native_client = core.Client(rt, self._native_account)
                except core.CoreError as exc:
                    raise translate_core_error(exc) from None
            client = self._native_client
        if opened and client.lifecycle_state() != core.WP_LIFECYCLE_OPEN:
            try:
                client.open()
            except core.CoreError as exc:
                raise translate_core_error(exc) from None
        return client

    def close(self) -> None:
        with self._lock:
            client = self._native_client
            self._native_client = None
            self._native_account = None
        if client is not None:
            with contextlib.suppress(Exception):
                client.close()


def _call_native(fn: Any, *args: Any, **kwargs: Any) -> Any:
    try:
        return fn(*args, **kwargs)
    except Exception as exc:
        if _core and isinstance(exc, _core.CoreError):
            raise translate_core_error(exc) from None
        raise


class NativeProviderMixin:
    """Sync mixin delegating all non-API engine operations to ``webaiprovider._core.Client``."""

    provider_type: WebAIProviderType

    def _init_native(self, account: Any, provider_type: WebAIProviderType | str) -> None:
        self._native_holder = _NativeClientHolder(account, provider_type)
        self._native_provider_name = WebAIProviderType.parse(provider_type).value

    def _ensure_native_client(self, *, opened: bool = False) -> Any:
        return self._native_holder.ensure_client(opened=opened)

    def _prepare_session(self) -> None:
        fingerprint = self._account_fingerprint()
        cached = self.account._get_verified_session(fingerprint, ttl=300.0)
        if isinstance(cached, ModelCatalog):
            prime = getattr(self, "_prime_models", None)
            if callable(prime):
                prime(cached)
            return
        client = self._ensure_native_client(opened=True)
        catalog = self._load_catalog()
        prime = getattr(self, "_prime_models", None)
        if callable(prime):
            prime(catalog)
        if fingerprint:
            self.account._set_verified_session(fingerprint, catalog)
        if hasattr(self, "audio") and hasattr(self.audio, "_limits"):
            with contextlib.suppress(Exception):
                self.audio._limits = _parse_audio_limits(
                    self._native_provider_name, client.audio_limits()
                )

    def _close_session(self) -> None:
        self._native_holder.close()

    def _authenticate(self) -> SessionStatus:
        client = self._ensure_native_client(opened=True)
        _call_native(client.account_verify)
        return SessionStatus(SessionState.AUTHENTICATED, True)

    def _session_status(self) -> SessionStatus:
        has_saved = session_exists(self.account.store())
        with self._native_holder._lock:
            client = self._native_holder._native_client
        if client is not None and _core and client.lifecycle_state() == _core.WP_LIFECYCLE_OPEN:
            return SessionStatus(SessionState.AUTHENTICATED, has_saved)
        return SessionStatus(
            SessionState.UNKNOWN if has_saved else SessionState.LOGIN_REQUIRED, has_saved
        )

    def _forget_session(self) -> SessionStatus:
        self._close_session()
        with contextlib.suppress(Exception):
            delete_session(self.account.store())
        return SessionStatus(SessionState.LOGIN_REQUIRED, False)

    def _load_catalog(self, *, force: bool = False) -> ModelCatalog:
        client = self._ensure_native_client(opened=True)
        raw = _call_native(client.models_list, force_refresh=force)
        return _parse_models_catalog(self._native_provider_name, raw)

    def _prepare_chat(self, chat: Any) -> None:
        cid = getattr(chat, "remote_id", None) or getattr(chat, "id", "")
        if cid:
            client = self._ensure_native_client(opened=True)
            with contextlib.suppress(Exception):
                _call_native(client.chats_prepare, cid)

    def _list_chats_data(self, *, cursor: str | None = None, limit: int = 50) -> Page[Conversation]:
        client = self._ensure_native_client(opened=True)
        raw = _call_native(client.chats_list_page, cursor=cursor or "", limit=limit)
        return _parse_chats_page(raw)

    def _get_chat_data(self, conversation_id: str) -> Conversation:
        client = self._ensure_native_client(opened=True)
        raw = _call_native(client.chats_get, conversation_id)
        return _parse_conversation(raw, conversation_id)

    def _branch_chat_data(self, conversation_id: str, message_id: str) -> Conversation:
        client = self._ensure_native_client(opened=True)
        raw = _call_native(client.chats_branch, conversation_id, message_id)
        return _parse_conversation(raw, conversation_id)

    def _conversation_attachment_count(self, conversation_id: str) -> int | None:
        conv = self._get_chat_data(conversation_id)
        return sum(len(msg.attachments) for msg in conv.messages)

    def _rename_chat_data(self, conversation_id: str, title: str) -> None:
        client = self._ensure_native_client(opened=True)
        _call_native(client.chats_rename, conversation_id, title)

    def _delete_chat_data(self, conversation_id: str) -> None:
        client = self._ensure_native_client(opened=True)
        _call_native(client.chats_delete, conversation_id)

    def _move_chat_data(
        self, conversation_id: str, project_id: str | None, *, source_project_id: str | None
    ) -> None:
        del source_project_id
        client = self._ensure_native_client(opened=True)
        _call_native(client.chats_move_to_project, conversation_id, project_id or "")

    def _list_projects_data(self, *, cursor: str | None = None) -> Page[ProjectData]:
        client = self._ensure_native_client(opened=True)
        raw = _call_native(client.projects_list_page, cursor=cursor or "")
        return _parse_projects_page(raw)

    def _get_project_data(self, project_id: str) -> ProjectData:
        client = self._ensure_native_client(opened=True)
        raw = _call_native(client.projects_get, project_id)
        return _parse_project(raw)

    def _list_project_chats_data(
        self, project_id: str, *, cursor: str | None = None, limit: int | None = None
    ) -> Page[Conversation]:
        client = self._ensure_native_client(opened=True)
        raw = _call_native(
            client.projects_list_chats, project_id, limit=limit or 50, cursor=cursor or ""
        )
        return _parse_chats_page(raw)

    def _create_project_data(
        self, name: str, instructions: str = "", **options: Any
    ) -> ProjectData:
        del options
        client = self._ensure_native_client(opened=True)
        raw = _call_native(client.projects_create, name, instructions=instructions)
        return _parse_project(raw)

    def _patch_project(
        self,
        project_id: str,
        *,
        name: str | None = None,
        instructions: str | None = None,
        current: ProjectData | None = None,
    ) -> ProjectData:
        del current
        client = self._ensure_native_client(opened=True)
        raw = _call_native(
            client.projects_update,
            project_id,
            name=name or "",
            instructions=instructions or "",
        )
        return _parse_project(raw)

    def _project_options(self, project_id: str | None = None) -> ProjectOptions:
        del project_id
        client = self._ensure_native_client(opened=True)
        raw = _call_native(client.projects_options)
        return _parse_project_options(raw)

    def _add_project_resource(
        self,
        project_id: str,
        kind: str,
        *,
        current: ProjectData | None = None,
        **values: Any,
    ) -> ProjectData:
        del current
        client = self._ensure_native_client(opened=True)
        if kind == "file" or "file" in values or "path" in values:
            src = values.get("file") or values.get("path")
            data, filename = read_audio_bytes(src)
            mime = str(values.get("mime_type") or "")
            _call_native(
                client.projects_attachments_upload,
                project_id,
                filename or "attachment.bin",
                data,
                mime_type=mime,
            )
        elif "text" in values or "content" in values:
            content = str(values.get("text") or values.get("content") or "")
            title = str(values.get("title") or values.get("name") or "note.txt")
            _call_native(
                client.projects_attachments_upload,
                project_id,
                title,
                content.encode("utf-8"),
                mime_type="text/plain",
            )
        return self._get_project_data(project_id)

    def _remove_project_resource(
        self,
        project_id: str,
        resource_id: str,
        *,
        current: ProjectData | None = None,
    ) -> ProjectData:
        del current
        client = self._ensure_native_client(opened=True)
        _call_native(client.projects_attachments_delete, project_id, resource_id)
        return self._get_project_data(project_id)

    def _delete_project_data(self, project_id: str) -> None:
        client = self._ensure_native_client(opened=True)
        _call_native(client.projects_delete, project_id)

    def _upload_file(self, path: Any) -> dict[str, Any]:
        p = Path(path)
        return {"path": str(p), "name": p.name}

    def _resolve_download(
        self,
        url: str,
        conversation_id: str | None = None,
        message_id: str | None = None,
    ) -> bytes | None:
        del message_id
        client = self._ensure_native_client(opened=True)
        data, _mime = _call_native(client.chats_download_resource, conversation_id or "", url)
        return bytes(data)

    def _stream_provider_events(self, request: ProviderRequest) -> Iterator[ProviderStreamEvent]:
        core = require_core()
        client = self._ensure_native_client(opened=True)
        cancel_token = core.CancelToken()
        translator = _StreamTranslatorState()
        q: queue.SimpleQueue[tuple[str, Any]] = queue.SimpleQueue()

        def on_event(ev: dict[str, Any]) -> bool:
            q.put(("ev", ev))
            return True

        def worker() -> None:
            try:
                timing = client.chats_send_stream(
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
                q.put(("done", timing))
            except BaseException as exc:
                q.put(("err", exc))

        t = threading.Thread(target=worker, daemon=True)
        t.start()
        try:
            while True:
                kind, payload = q.get()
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
            t.join(timeout=2.0)

    def _start_research(
        self, chat: Any, response: Any, state: ResearchState, *, timeout: float | None = None
    ) -> Any:
        del timeout
        client = self._ensure_native_client(opened=True)
        sid = state.session_id or state.conversation_id or ""
        cid = getattr(chat, "remote_id", None) or state.conversation_id or ""
        raw = _call_native(client.research_approve, sid, chat_id=cid)
        return self._response_from_research_json(chat, response, state, raw)

    def _cancel_research(self, chat: Any, response: Any, state: ResearchState) -> Any:
        client = self._ensure_native_client(opened=True)
        sid = state.session_id or state.conversation_id or ""
        _call_native(client.research_cancel, sid)
        return with_research_status(chat, response, state, ResearchStatus.CANCELLED)

    def _wait_research(
        self, chat: Any, response: Any, state: ResearchState, *, timeout: float | None = None
    ) -> Any:
        client = self._ensure_native_client(opened=True)
        sid = state.session_id or state.conversation_id or ""
        cid = getattr(chat, "remote_id", None) or state.conversation_id or ""
        deadline = (time.monotonic() + timeout) if timeout else None
        delay = 0.25
        while True:
            raw = _call_native(client.research_poll, sid, chat_id=cid)
            data = _loads_json(raw)
            status = str((data.get("status") if isinstance(data, dict) else "") or "").lower()
            if status in ("completed", "done", "finished"):
                return self._response_from_research_json(chat, response, state, raw)
            if status in ("failed", "error"):
                return with_research_status(chat, response, state, ResearchStatus.FAILED)
            if status == "cancelled":
                return with_research_status(chat, response, state, ResearchStatus.CANCELLED)
            if deadline is not None and time.monotonic() >= deadline:
                return with_research_status(chat, response, state, ResearchStatus.PAUSED)
            time.sleep(delay)
            delay = min(delay * 1.5, 2.0)

    def _response_from_research_json(
        self, chat: Any, response: Any, state: ResearchState, raw: str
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
                artifact_type=getattr(self, "_artifact_type", None),
                source_type=getattr(self, "_source_type", None),
            )
        return response


class AsyncNativeProviderMixin:
    """Async mixin delegating all non-API engine operations to ``webaiprovider._core.Client``."""

    provider_type: WebAIProviderType

    def _init_native(self, account: Any, provider_type: WebAIProviderType | str) -> None:
        self._native_holder = _NativeClientHolder(account, provider_type)
        self._native_provider_name = WebAIProviderType.parse(provider_type).value

    def _ensure_native_client(self, *, opened: bool = False) -> Any:
        return self._native_holder.ensure_client(opened=opened)

    async def _prepare_session(self) -> None:
        fingerprint = await self._account_fingerprint()
        cached = self.account._get_verified_session(fingerprint, ttl=300.0)
        if isinstance(cached, ModelCatalog):
            prime = getattr(self, "_prime_models", None)
            if callable(prime):
                prime(cached)
            return
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        catalog = await self._load_catalog()
        prime = getattr(self, "_prime_models", None)
        if callable(prime):
            prime(catalog)
        if fingerprint:
            self.account._set_verified_session(fingerprint, catalog)
        if hasattr(self, "audio") and hasattr(self.audio, "_limits"):
            with contextlib.suppress(Exception):
                raw_limits = await asyncio.to_thread(client.audio_limits)
                self.audio._limits = _parse_audio_limits(self._native_provider_name, raw_limits)

    async def _close_session(self) -> None:
        await asyncio.to_thread(self._native_holder.close)

    async def _authenticate(self) -> SessionStatus:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        await asyncio.to_thread(_call_native, client.account_verify)
        return SessionStatus(SessionState.AUTHENTICATED, True)

    def _session_status(self) -> SessionStatus:
        has_saved = session_exists(self.account.store())
        with self._native_holder._lock:
            client = self._native_holder._native_client
        if client is not None and _core and client.lifecycle_state() == _core.WP_LIFECYCLE_OPEN:
            return SessionStatus(SessionState.AUTHENTICATED, has_saved)
        return SessionStatus(
            SessionState.UNKNOWN if has_saved else SessionState.LOGIN_REQUIRED, has_saved
        )

    async def _forget_session(self) -> SessionStatus:
        await self._close_session()
        with contextlib.suppress(Exception):
            await asyncio.to_thread(delete_session, self.account.store())
        return SessionStatus(SessionState.LOGIN_REQUIRED, False)

    async def _load_catalog(self, *, force: bool = False) -> ModelCatalog:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(_call_native, client.models_list, force_refresh=force)
        return _parse_models_catalog(self._native_provider_name, raw)

    async def _prepare_chat(self, chat: Any) -> None:
        cid = getattr(chat, "remote_id", None) or getattr(chat, "id", "")
        if cid:
            client = await asyncio.to_thread(self._ensure_native_client, opened=True)
            with contextlib.suppress(Exception):
                await asyncio.to_thread(_call_native, client.chats_prepare, cid)

    async def _list_chats_data(
        self, *, cursor: str | None = None, limit: int = 50
    ) -> Page[Conversation]:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(
            _call_native, client.chats_list_page, cursor=cursor or "", limit=limit
        )
        return _parse_chats_page(raw)

    async def _get_chat_data(self, conversation_id: str) -> Conversation:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(_call_native, client.chats_get, conversation_id)
        return _parse_conversation(raw, conversation_id)

    async def _branch_chat_data(self, conversation_id: str, message_id: str) -> Conversation:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(
            _call_native, client.chats_branch, conversation_id, message_id
        )
        return _parse_conversation(raw, conversation_id)

    async def _conversation_attachment_count(self, conversation_id: str) -> int | None:
        conv = await self._get_chat_data(conversation_id)
        return sum(len(msg.attachments) for msg in conv.messages)

    async def _rename_chat_data(self, conversation_id: str, title: str) -> None:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        await asyncio.to_thread(_call_native, client.chats_rename, conversation_id, title)

    async def _delete_chat_data(self, conversation_id: str) -> None:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        await asyncio.to_thread(_call_native, client.chats_delete, conversation_id)

    async def _move_chat_data(
        self, conversation_id: str, project_id: str | None, *, source_project_id: str | None
    ) -> None:
        del source_project_id
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        await asyncio.to_thread(
            _call_native, client.chats_move_to_project, conversation_id, project_id or ""
        )

    async def _list_projects_data(self, *, cursor: str | None = None) -> Page[ProjectData]:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(_call_native, client.projects_list_page, cursor=cursor or "")
        return _parse_projects_page(raw)

    async def _get_project_data(self, project_id: str) -> ProjectData:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(_call_native, client.projects_get, project_id)
        return _parse_project(raw)

    async def _list_project_chats_data(
        self, project_id: str, *, cursor: str | None = None, limit: int | None = None
    ) -> Page[Conversation]:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(
            _call_native,
            client.projects_list_chats,
            project_id,
            limit=limit or 50,
            cursor=cursor or "",
        )
        return _parse_chats_page(raw)

    async def _create_project_data(
        self, name: str, instructions: str = "", **options: Any
    ) -> ProjectData:
        del options
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(
            _call_native, client.projects_create, name, instructions=instructions
        )
        return _parse_project(raw)

    async def _patch_project(
        self,
        project_id: str,
        *,
        name: str | None = None,
        instructions: str | None = None,
        current: ProjectData | None = None,
    ) -> ProjectData:
        del current
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(
            _call_native,
            client.projects_update,
            project_id,
            name=name or "",
            instructions=instructions or "",
        )
        return _parse_project(raw)

    async def _project_options(self, project_id: str | None = None) -> ProjectOptions:
        del project_id
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        raw = await asyncio.to_thread(_call_native, client.projects_options)
        return _parse_project_options(raw)

    async def _add_project_resource(
        self,
        project_id: str,
        kind: str,
        *,
        current: ProjectData | None = None,
        **values: Any,
    ) -> ProjectData:
        del current
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        if kind == "file" or "file" in values or "path" in values:
            src = values.get("file") or values.get("path")
            data, filename = await asyncio.to_thread(read_audio_bytes, src)
            mime = str(values.get("mime_type") or "")
            await asyncio.to_thread(
                _call_native,
                client.projects_attachments_upload,
                project_id,
                filename or "attachment.bin",
                data,
                mime_type=mime,
            )
        elif "text" in values or "content" in values:
            content = str(values.get("text") or values.get("content") or "")
            title = str(values.get("title") or values.get("name") or "note.txt")
            await asyncio.to_thread(
                _call_native,
                client.projects_attachments_upload,
                project_id,
                title,
                content.encode("utf-8"),
                mime_type="text/plain",
            )
        return await self._get_project_data(project_id)

    async def _remove_project_resource(
        self,
        project_id: str,
        resource_id: str,
        *,
        current: ProjectData | None = None,
    ) -> ProjectData:
        del current
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        await asyncio.to_thread(
            _call_native, client.projects_attachments_delete, project_id, resource_id
        )
        return await self._get_project_data(project_id)

    async def _delete_project_data(self, project_id: str) -> None:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        await asyncio.to_thread(_call_native, client.projects_delete, project_id)

    async def _upload_file(self, path: Any) -> dict[str, Any]:
        p = Path(path)
        return {"path": str(p), "name": p.name}

    async def _resolve_download(
        self,
        url: str,
        conversation_id: str | None = None,
        message_id: str | None = None,
    ) -> bytes | None:
        del message_id
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        data, _mime = await asyncio.to_thread(
            _call_native, client.chats_download_resource, conversation_id or "", url
        )
        return bytes(data)

    async def _stream_provider_events(
        self, request: ProviderRequest
    ) -> AsyncIterator[ProviderStreamEvent]:
        core = require_core()
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        loop = asyncio.get_running_loop()
        cancel_token = core.CancelToken()
        translator = _StreamTranslatorState()
        q: asyncio.Queue[tuple[str, Any]] = asyncio.Queue()

        def on_event(ev: dict[str, Any]) -> bool:
            loop.call_soon_threadsafe(q.put_nowait, ("ev", ev))
            return True

        def run_blocking() -> dict[str, Any]:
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

        async def driver() -> None:
            try:
                timing = await asyncio.to_thread(run_blocking)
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

    async def _start_research(
        self, chat: Any, response: Any, state: ResearchState, *, timeout: float | None = None
    ) -> Any:
        del timeout
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        sid = state.session_id or state.conversation_id or ""
        cid = getattr(chat, "remote_id", None) or state.conversation_id or ""
        raw = await asyncio.to_thread(_call_native, client.research_approve, sid, chat_id=cid)
        return self._response_from_research_json(chat, response, state, raw)

    async def _cancel_research(self, chat: Any, response: Any, state: ResearchState) -> Any:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        sid = state.session_id or state.conversation_id or ""
        await asyncio.to_thread(_call_native, client.research_cancel, sid)
        return with_research_status(chat, response, state, ResearchStatus.CANCELLED)

    async def _wait_research(
        self, chat: Any, response: Any, state: ResearchState, *, timeout: float | None = None
    ) -> Any:
        client = await asyncio.to_thread(self._ensure_native_client, opened=True)
        sid = state.session_id or state.conversation_id or ""
        cid = getattr(chat, "remote_id", None) or state.conversation_id or ""
        deadline = (time.monotonic() + timeout) if timeout else None
        delay = 0.25
        while True:
            raw = await asyncio.to_thread(_call_native, client.research_poll, sid, chat_id=cid)
            data = _loads_json(raw)
            status = str((data.get("status") if isinstance(data, dict) else "") or "").lower()
            if status in ("completed", "done", "finished"):
                return self._response_from_research_json(chat, response, state, raw)
            if status in ("failed", "error"):
                return with_research_status(chat, response, state, ResearchStatus.FAILED)
            if status == "cancelled":
                return with_research_status(chat, response, state, ResearchStatus.CANCELLED)
            if deadline is not None and time.monotonic() >= deadline:
                return with_research_status(chat, response, state, ResearchStatus.PAUSED)
            await asyncio.sleep(delay)
            delay = min(delay * 1.5, 2.0)

    def _response_from_research_json(
        self, chat: Any, response: Any, state: ResearchState, raw: str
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
                artifact_type=getattr(self, "_artifact_type", None),
                source_type=getattr(self, "_source_type", None),
            )
        return response
