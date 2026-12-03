"""Gemini image generation protocol fields and placeholder handling."""

from __future__ import annotations

from typing import Any

from .media import PLACEHOLDER

GEMINI_IMAGE_TOOL_FIELDS: dict[int, Any] = {
    17: [[2]],
    49: 0,
}


def strip_image_placeholders(text: str) -> str:
    """Remove Gemini image placeholder URLs so image-only turns yield empty text."""
    return PLACEHOLDER.sub("", text).strip() if text else ""
