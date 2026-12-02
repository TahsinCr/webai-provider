"""Ordered content blocks in an assistant response."""

from dataclasses import dataclass, field
from typing import Any

from ...collections import Collection


@dataclass(frozen=True, slots=True)
class ResponsePart:
    id: str


@dataclass(frozen=True, slots=True)
class ThinkingPart(ResponsePart):
    text: str


@dataclass(frozen=True, slots=True)
class TextPart(ResponsePart):
    text: str


@dataclass(frozen=True, slots=True)
class ToolPart(ResponsePart):
    tool: str = ""
    role: str = "tool"
    text: str = ""
    content_type: str | None = None
    recipient: str | None = None
    metadata: dict[str, Any] = field(default_factory=dict)


class ResponseParts(Collection[ResponsePart]):
    """Read-only local view in the order the blocks first appeared."""

    @classmethod
    def _extract_name(cls, item: ResponsePart) -> str:
        if isinstance(item, (ThinkingPart, TextPart)):
            return item.text
        if isinstance(item, ToolPart):
            return item.text or item.tool
        return super()._extract_name(item)
