from __future__ import annotations

from typing import TYPE_CHECKING, Any, cast

from ..._native_adapter import AsyncNativeAudioCollection, AsyncNativeProviderMixin
from ...async_provider import AsyncWebAIProvider
from ...base import WebAIProviderType
from ...resources.chat.collections import AsyncChatsCollection
from ...resources.project.collections import AsyncProjectsCollection
from .base import BaseGeminiWebAIProvider
from .resources import (
    AsyncGeminiChat,
    AsyncGeminiMessage,
    AsyncGeminiProject,
    GeminiArtifact,
    GeminiAttachment,
    GeminiNotebooks,
    GeminiResponse,
    GeminiSource,
)

if TYPE_CHECKING:
    from ...accounts.account import WebAIAccount


class AsyncGeminiAudio(AsyncNativeAudioCollection):
    """Gemini async dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "gemini")


class AsyncGeminiWebAIProvider(
    AsyncNativeProviderMixin,
    AsyncWebAIProvider[
        AsyncChatsCollection[AsyncGeminiChat], AsyncProjectsCollection[AsyncGeminiProject]
    ],
    BaseGeminiWebAIProvider,
):
    _chat_followup_page_size = 100
    _message_type = AsyncGeminiMessage
    _response_type = GeminiResponse
    _source_type = GeminiSource
    _artifact_type = GeminiArtifact
    _attachment_type = GeminiAttachment

    def _make_chats(self) -> AsyncChatsCollection[AsyncGeminiChat]:
        return AsyncChatsCollection(self, AsyncGeminiChat)

    def _make_projects(self) -> AsyncProjectsCollection[AsyncGeminiProject]:
        return AsyncProjectsCollection(self, AsyncGeminiProject)

    def _make_audio(self) -> AsyncGeminiAudio:
        return AsyncGeminiAudio(self)

    @property
    def audio(self) -> AsyncGeminiAudio:
        return cast("AsyncGeminiAudio", self._audio)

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
