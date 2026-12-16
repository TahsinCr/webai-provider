from __future__ import annotations

from typing import TYPE_CHECKING, Any, cast

from ..._native_adapter import AsyncNativeAudioCollection, AsyncNativeProviderMixin
from ...async_provider import AsyncWebAIProvider
from ...base import WebAIProviderType
from ...resources.chat.collections import AsyncChatsCollection
from ...resources.project.collections import AsyncProjectsCollection
from .base import BaseClaudeWebAIProvider
from .resources import (
    AsyncClaudeChat,
    AsyncClaudeMessage,
    AsyncClaudeProject,
    ClaudeArtifact,
    ClaudeAttachment,
    ClaudeResponse,
    ClaudeSource,
)

if TYPE_CHECKING:
    from ...accounts.account import WebAIAccount


class AsyncClaudeAudio(AsyncNativeAudioCollection):
    """Claude async dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "claude")


class AsyncClaudeWebAIProvider(
    AsyncNativeProviderMixin,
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
        transport: Any = None,
    ) -> None:
        del transport
        super().__init__(account, type=type or WebAIProviderType.CLAUDE)
        self._init_native(account, WebAIProviderType.CLAUDE)
