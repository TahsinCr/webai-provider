import json
import re
from collections.abc import Callable, Iterable
from itertools import chain, islice
from typing import Any

from ...resources.message.protocol import (
    ConversationBound,
    MessageMetadata,
    ProviderRequest,
    ResearchPlanReceived,
)
from ...resources.response.artifact import FileTargetRule, files_from
from ...resources.response.parts import ResponsePart, TextPart, ThinkingPart, ToolPart
from ...resources.response.source import sources_from
from .deep_research import parse_venus_plan_message
from .image import extract_chatgpt_image_artifacts

_FILE_SERVICE_RE = re.compile(r"file[-_][A-Za-z0-9_-]+")
_CHATGPT_SANDBOX_RE = re.compile(r"\[([^\]\n]{1,200})\]\(((?:sandbox:)?/mnt/data/[^\s)]+)\)")
THINKING_CONTENT_TYPES = ("thoughts", "reasoning_recap", "reasoning_summary")

CHATGPT_FILE_RULE = FileTargetRule(
    parse_target=lambda _target, parsed: (
        (
            parsed.scheme in ("file-service", "sediment")
            and _FILE_SERVICE_RE.fullmatch(parsed.netloc) is not None
            and not parsed.path
        )
        or (
            parsed.scheme in ("", "sandbox")
            and parsed.path.startswith("/mnt/data/")
            and not parsed.netloc
        )
    ),
    matches_identity=lambda identity, target: not target and identity.startswith("sandbox:/mnt/"),
    markdown_link_re=_CHATGPT_SANDBOX_RE,
    markdown_hint="/mnt/data/",
)


def message_files(*messages):
    attachments = []
    for message in messages:
        metadata = message.get("metadata") or {}
        for item in islice(
            chain(metadata.get("attachments") or (), message.get("attachments") or ()), 128
        ):
            if not isinstance(item, dict):
                continue
            identifier = item.get("id") or item.get("file_id")
            if isinstance(identifier, str):
                attachments.append(
                    dict(item, url="file-service://" + identifier, message_id=message.get("id"))
                )
    return files_from({"files": attachments}, *messages, rule=CHATGPT_FILE_RULE)


def message_parts(content: Any) -> list[Any]:
    if not isinstance(content, dict):
        return []
    content_type = content.get("content_type")
    if content_type == "thoughts":
        thoughts = content.get("thoughts") or []
        return [
            item.get("summary") or item.get("content", "")
            for item in thoughts
            if isinstance(item, dict)
        ]
    if content_type in ("reasoning_recap", "reasoning_summary"):
        return [content.get("content") or content.get("text") or ""]
    parts = content.get("parts", [])
    return parts if isinstance(parts, list) else []


def text_from_parts(parts: Iterable[Any]) -> str:
    rendered: list[str] = []
    for part in parts:
        if isinstance(part, str):
            rendered.append(part)
        elif isinstance(part, dict):
            if part.get("content_type") == "image_asset_pointer" or isinstance(
                part.get("asset_pointer"), str
            ):
                continue
            text = part.get("text")
            if isinstance(text, str):
                rendered.append(text)
            else:
                rendered.append(json.dumps(part, ensure_ascii=False, sort_keys=True))
        elif part is not None:
            rendered.append(str(part))
    return "\n".join(rendered)


def _message_metadata(message: dict[str, Any]) -> dict[str, Any]:
    metadata = message.get("metadata")
    return metadata if isinstance(metadata, dict) else {}


def extract_chatgpt_tool_info(message: dict[str, Any]) -> dict[str, Any] | None:
    """Extract normalized tool metadata and text from a ChatGPT tool/connector message."""
    if not isinstance(message, dict):
        return None
    author = message.get("author")
    role = author.get("role") if isinstance(author, dict) else None
    author_name = author.get("name") if isinstance(author, dict) else None
    content = message.get("content") or {}
    recipient = message.get("recipient")
    content_type = content.get("content_type") if isinstance(content, dict) else None
    is_tool_msg = role == "tool" or (
        role == "assistant"
        and recipient not in (None, "all")
        and message.get("channel") != "analysis"
        and content_type not in THINKING_CONTENT_TYPES
    )
    if not is_tool_msg:
        return None
    meta = _message_metadata(message)
    sdk = meta.get("chatgpt_sdk")
    sdk = sdk if isinstance(sdk, dict) else {}
    plugin = meta.get("invoked_plugin")
    plugin = plugin if isinstance(plugin, dict) else {}
    if meta.get("is_visually_hidden_from_conversation") and not sdk:
        return None

    text = text_from_parts(message_parts(content))
    if not text and isinstance(content, dict):
        for key in ("text", "result", "content"):
            raw_val = content.get(key)
            if isinstance(raw_val, str) and raw_val:
                text = raw_val
                break
    if role == "tool" and content_type == "multimodal_text" and not text:
        return None
    if len(text) > 512:
        text = text[:512]

    tool_name = str(
        sdk.get("tool_name")
        or sdk.get("app_name")
        or sdk.get("server_name")
        or sdk.get("connector_id")
        or plugin.get("namespace")
        or author_name
        or (recipient if recipient not in (None, "all") else "")
        or content_type
        or "tool"
    )
    tool_meta: dict[str, Any] = {
        k: v
        for k, v in (
            ("tool", tool_name),
            ("role", role or "tool"),
            ("recipient", recipient),
            ("content_type", content_type),
            ("status", message.get("status")),
            ("chatgpt_sdk", sdk or None),
            ("invoked_plugin", plugin or None),
            ("citations", meta.get("citations") or None),
        )
        if v is not None
    }
    return {
        "tool": tool_name,
        "role": role or "tool",
        "text": text,
        "content_type": content_type,
        "recipient": recipient,
        "metadata": tool_meta,
    }


def emit_post_send_events(
    remote_id: str,
    completed: dict[str, Any],
    previous: Iterable[str] | None,
    request: ProviderRequest,
    publish: Callable[[tuple[str, object]], None],
    *,
    emit_bound: bool = True,
) -> None:
    response_messages = completed.get("messages", [])
    previous_ids = set(previous or ())
    turn_start = len(response_messages)
    while turn_start:
        item = response_messages[turn_start - 1]
        if (item.get("author") or {}).get("role") == "user":
            break
        turn_start -= 1
    user = response_messages[turn_start - 1] if turn_start else {}
    final = None
    parts: list[ResponsePart] = []
    tool_images: list[dict[str, Any]] = []
    research_state = None
    for item in response_messages[turn_start:]:
        if not item.get("id") or item["id"] in previous_ids:
            continue
        role = (item.get("author") or {}).get("role")
        tool_info = extract_chatgpt_tool_info(item)
        if tool_info is not None and tool_info["text"]:
            parts.append(ToolPart(id=str(item["id"]), **tool_info))
        if role == "tool":
            tool_images.extend(extract_chatgpt_image_artifacts(item))
            if research_state is None:
                research_state = parse_venus_plan_message(item, conversation_id=remote_id)
            continue
        if (
            item.get("recipient") not in (None, "all")
            or _message_metadata(item).get("is_visually_hidden_from_conversation")
            or role != "assistant"
        ):
            continue
        content = item.get("content")
        if not isinstance(content, dict):
            content = {}
        thinking = (
            item.get("channel") == "analysis"
            or content.get("content_type") in THINKING_CONTENT_TYPES
        )
        if not thinking:
            final = item
        text = text_from_parts(message_parts(content))
        if text:
            part_type = ThinkingPart if thinking else TextPart
            parts.append(part_type(f"{'thinking' if thinking else 'text'}:{item['id']}", text))
    if research_state is not None and research_state.plan is not None:
        publish(("event", ResearchPlanReceived(plan=research_state.plan, state=research_state)))
    if final or tool_images or research_state is not None:
        metadata = _message_metadata(final) if final is not None else {}
        combined_files = tuple(tool_images) + message_files(*response_messages[turn_start:])
        publish(
            (
                "event",
                MessageMetadata(
                    (final or {}).get("id"),
                    user.get("id"),
                    metadata.get("model_slug") or request.model,
                    metadata.get("reasoning_effort") or request.effort,
                    sources_from(final) if final else (),
                    files=combined_files,
                    parts=tuple(parts),
                    research=research_state,
                ),
            )
        )
    elif parts:
        publish(("event", MessageMetadata(parts=tuple(parts))))
    if emit_bound:
        publish(("event", ConversationBound(remote_id)))
