from __future__ import annotations

from dataclasses import dataclass
from enum import Enum
from typing import Any, ClassVar

from ...resources.chat.chat import AsyncBranchableChat, BranchableChat
from ...resources.message.attachment import Attachment
from ...resources.message.message import AsyncMessage, Message
from ...resources.project.project import AsyncProject, Project
from ...resources.response.artifact import Artifact
from ...resources.response.response import Response
from ...resources.response.source import Source
from ...resources.tools.types import DeepResearchTool


class DeepResearchSources(str, Enum):
    """Selectable research groundings for Gemini Deep Research."""

    WEB = "web"
    CHAT = "chat"
    WEB_AND_CHAT = "web_and_chat"


@dataclass(frozen=True, slots=True)
class GeminiDeepResearchTool(DeepResearchTool):
    """Gemini-specific Deep Research tool with explicit source selection."""

    sources: DeepResearchSources = DeepResearchSources.WEB
    provider_type: ClassVar[str | None] = "gemini"

    def __post_init__(self) -> None:
        DeepResearchTool.__post_init__(self)
        if not isinstance(self.sources, DeepResearchSources):
            raise TypeError("sources must be a DeepResearchSources enum value")


class GeminiNotebooks:
    """Thin API facade for Gemini NotebookLM project listings over the native core."""

    def __init__(self, provider: Any) -> None:
        self._provider = provider

    def list(self, cursor: str | None = None) -> Any:
        return self._provider._list_projects_data(cursor=cursor)

    def get(self, notebook: str) -> Any:
        return self._provider._get_project_data(notebook)

    def chats(self, notebook: str, cursor: str | None = None) -> Any:
        return self._provider._list_project_chats_data(notebook, cursor=cursor)


class AsyncGeminiChat(AsyncBranchableChat):
    pass


class GeminiChat(BranchableChat):
    __slots__ = ()


class AsyncGeminiProject(AsyncProject):
    __slots__ = ()


class GeminiProject(Project):
    __slots__ = ()


class GeminiAttachment(Attachment):
    __slots__ = ()


class AsyncGeminiMessage(AsyncMessage):
    __slots__ = ()
    _attachment_type = GeminiAttachment


class GeminiMessage(Message):
    __slots__ = ()
    _attachment_type = GeminiAttachment


class GeminiResponse(Response):
    __slots__ = ()


class GeminiArtifact(Artifact):
    __slots__ = ()


class GeminiSource(Source):
    __slots__ = ()
