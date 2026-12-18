from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from ...collections import Collection


@dataclass(frozen=True)
class Artifact:
    """Generated file or rich output associated with an assistant response."""

    id: str
    kind: str
    name: str
    mime_type: str = "application/octet-stream"
    size: int | None = None
    download_url: str | None = None
    content: bytes | str | None = None
    title: str | None = None
    width: int | None = None
    height: int | None = None
    metadata: Mapping[str, Any] = field(default_factory=dict)

    def read_bytes(self) -> bytes:
        """Return inline artifact bytes, encoding text as UTF-8 when needed."""
        if isinstance(self.content, bytes):
            return self.content
        if isinstance(self.content, str):
            return self.content.encode("utf-8")
        raise ValueError("Artifact has no inline content; use chat.download(artifact)")

    def read_text(self, encoding: str = "utf-8") -> str:
        """Return inline artifact text, decoding bytes when needed."""
        if isinstance(self.content, str):
            return self.content
        if isinstance(self.content, bytes):
            return self.content.decode(encoding)
        raise ValueError("Artifact has no inline content; use chat.download(artifact)")

    def save(self, path: str | Path) -> Path:
        """Write inline artifact bytes to disk."""
        target = Path(path)
        target.write_bytes(self.read_bytes())
        return target


class ArtifactsCollection(Collection[Artifact]):
    """Synchronous read-only local collection of response artifacts."""
