"""Asynchronous concrete WebAIProvider implementations."""

from __future__ import annotations

from typing import TYPE_CHECKING, cast

from ..async_provider import AsyncWebAIProvider
from ..base import WebAIProviderType
from ..resources.chat.collections import AsyncChatsCollection
from ..resources.project.collections import AsyncProjectsCollection
from .chatgpt import (
    AsyncChatGPTAudio,
    AsyncChatGPTChat,
    AsyncChatGPTMessage,
    AsyncChatGPTProject,
    AsyncChatGPTProjectsCollection,
    BaseChatGPTWebAIProvider,
    ChatGPTArtifact,
    ChatGPTAttachment,
    ChatGPTResponse,
    ChatGPTSource,
)
from .claude import (
    AsyncClaudeAudio,
    AsyncClaudeChat,
    AsyncClaudeMessage,
    AsyncClaudeProject,
    BaseClaudeWebAIProvider,
    ClaudeArtifact,
    ClaudeAttachment,
    ClaudeResponse,
    ClaudeSource,
)
from .gemini import (
    AsyncGeminiAudio,
    AsyncGeminiChat,
    AsyncGeminiMessage,
    AsyncGeminiProject,
    BaseGeminiWebAIProvider,
    GeminiArtifact,
    GeminiAttachment,
    GeminiNotebooks,
    GeminiResponse,
    GeminiSource,
)
from .grok import (
    AsyncGrokAudio,
    AsyncGrokChat,
    AsyncGrokMessage,
    AsyncGrokProject,
    BaseGrokWebAIProvider,
    GrokArtifact,
    GrokAttachment,
    GrokResponse,
    GrokSource,
)

if TYPE_CHECKING:
    from ..accounts.account import WebAIAccount


class AsyncChatGPTWebAIProvider(
    AsyncWebAIProvider[AsyncChatsCollection[AsyncChatGPTChat], AsyncChatGPTProjectsCollection],
    BaseChatGPTWebAIProvider,
):
    _chat_page_size = 100
    _chat_initial_page_floor = 100
    _message_type = AsyncChatGPTMessage
    _response_type = ChatGPTResponse
    _source_type = ChatGPTSource
    _artifact_type = ChatGPTArtifact
    _attachment_type = ChatGPTAttachment

    def _make_chats(self) -> AsyncChatsCollection[AsyncChatGPTChat]:
        return AsyncChatsCollection(self, AsyncChatGPTChat)

    def _make_projects(self) -> AsyncChatGPTProjectsCollection:
        return AsyncChatGPTProjectsCollection(self, AsyncChatGPTProject)

    def _make_audio(self) -> AsyncChatGPTAudio:
        return AsyncChatGPTAudio(self)

    @property
    def audio(self) -> AsyncChatGPTAudio:
        return cast("AsyncChatGPTAudio", self._audio)

    def __init__(
        self,
        account: WebAIAccount,
        *,
        type: WebAIProviderType | str | None = None,
    ) -> None:
        super().__init__(account, type=type or WebAIProviderType.CHATGPT)


class AsyncClaudeWebAIProvider(
    AsyncWebAIProvider[
        AsyncChatsCollection[AsyncClaudeChat], AsyncProjectsCollection[AsyncClaudeProject]
    ],
    BaseClaudeWebAIProvider,
):
    _message_type = AsyncClaudeMessage
    _response_type = ClaudeResponse
    _source_type = ClaudeSource
    _artifact_type = ClaudeArtifact
    _attachment_type = ClaudeAttachment

    def _make_chats(self) -> AsyncChatsCollection[AsyncClaudeChat]:
        return AsyncChatsCollection(self, AsyncClaudeChat)

    def _make_projects(self) -> AsyncProjectsCollection[AsyncClaudeProject]:
        return AsyncProjectsCollection(self, AsyncClaudeProject)

    def _make_audio(self) -> AsyncClaudeAudio:
        return AsyncClaudeAudio(self)

    @property
    def audio(self) -> AsyncClaudeAudio:
        return cast("AsyncClaudeAudio", self._audio)

    def __init__(
        self,
        account: WebAIAccount,
        *,
        type: WebAIProviderType | str | None = None,
    ) -> None:
        super().__init__(account, type=type or WebAIProviderType.CLAUDE)


class AsyncGeminiWebAIProvider(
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
    ) -> None:
        super().__init__(account, type=type or WebAIProviderType.GEMINI)
        self.notebooks = GeminiNotebooks(self)


class AsyncGrokWebAIProvider(
    AsyncWebAIProvider[
        AsyncChatsCollection[AsyncGrokChat], AsyncProjectsCollection[AsyncGrokProject]
    ],
    BaseGrokWebAIProvider,
):
    _chat_page_size = 100
    _message_type = AsyncGrokMessage
    _response_type = GrokResponse
    _source_type = GrokSource
    _artifact_type = GrokArtifact
    _attachment_type = GrokAttachment

    def _make_chats(self) -> AsyncChatsCollection[AsyncGrokChat]:
        return AsyncChatsCollection(self, AsyncGrokChat)

    def _make_projects(self) -> AsyncProjectsCollection[AsyncGrokProject]:
        return AsyncProjectsCollection(self, AsyncGrokProject)

    def _make_audio(self) -> AsyncGrokAudio:
        return AsyncGrokAudio(self)

    @property
    def audio(self) -> AsyncGrokAudio:
        return cast("AsyncGrokAudio", self._audio)

    def __init__(
        self,
        account: WebAIAccount,
        *,
        type: WebAIProviderType | str | None = None,
    ) -> None:
        super().__init__(account, type=type or WebAIProviderType.GROK)


__all__ = [
    "AsyncChatGPTWebAIProvider",
    "AsyncClaudeWebAIProvider",
    "AsyncGeminiWebAIProvider",
    "AsyncGrokWebAIProvider",
]
