from __future__ import annotations

from typing import TYPE_CHECKING, Any, cast

from ..._native_adapter import AsyncNativeAudioCollection, AsyncNativeProviderMixin
from ...async_provider import AsyncWebAIProvider
from ...base import WebAIProviderType
from ...resources.chat.collections import AsyncChatsCollection
from ...resources.project.collections import AsyncProjectsCollection
from .base import BaseGrokWebAIProvider
from .resources import (
    AsyncGrokChat,
    AsyncGrokMessage,
    AsyncGrokProject,
    GrokArtifact,
    GrokAttachment,
    GrokResponse,
    GrokSource,
)

if TYPE_CHECKING:
    from ...accounts.account import WebAIAccount


class AsyncGrokAudio(AsyncNativeAudioCollection):
    """Grok async dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "grok")


class AsyncGrokWebAIProvider(
    AsyncNativeProviderMixin,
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
        transport: Any = None,
    ) -> None:
        del transport
        super().__init__(account, type=type or WebAIProviderType.GROK)
        self._init_native(account, WebAIProviderType.GROK)
