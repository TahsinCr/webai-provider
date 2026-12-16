from __future__ import annotations

from typing import TYPE_CHECKING, Any, cast

from ..._native_adapter import NativeAudioCollection, NativeProviderMixin
from ...base import WebAIProviderType
from ...provider import WebAIProvider
from ...resources.chat.collections import ChatsCollection
from ...resources.project.collections import ProjectsCollection
from .base import BaseGeminiWebAIProvider
from .resources import (
    GeminiArtifact,
    GeminiAttachment,
    GeminiChat,
    GeminiMessage,
    GeminiNotebooks,
    GeminiProject,
    GeminiResponse,
    GeminiSource,
)

if TYPE_CHECKING:
    from ...accounts.account import WebAIAccount


class GeminiAudio(NativeAudioCollection):
    """Gemini blocking dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "gemini")


class GeminiWebAIProvider(
    NativeProviderMixin,
    WebAIProvider[ChatsCollection[GeminiChat], ProjectsCollection[GeminiProject]],
    BaseGeminiWebAIProvider,
):
    _chat_followup_page_size = 100
    _message_type = GeminiMessage
    _response_type = GeminiResponse
    _source_type = GeminiSource
    _artifact_type = GeminiArtifact
    _attachment_type = GeminiAttachment

    def _make_chats(self) -> ChatsCollection[GeminiChat]:
        return ChatsCollection(self, GeminiChat)

    def _make_projects(self) -> ProjectsCollection[GeminiProject]:
        return ProjectsCollection(self, GeminiProject)

    def _make_audio(self) -> GeminiAudio:
        return GeminiAudio(self)

    @property
    def audio(self) -> GeminiAudio:
        return cast("GeminiAudio", self._audio)

    def __init__(
        self,
        account: WebAIAccount,
        *,
        type: WebAIProviderType | str | None = None,
        transport: Any = None,
    ) -> None:
        del transport
        super().__init__(account, type=type or WebAIProviderType.GEMINI)
        self._init_native(account, WebAIProviderType.GEMINI)
        self.notebooks = GeminiNotebooks(self)
