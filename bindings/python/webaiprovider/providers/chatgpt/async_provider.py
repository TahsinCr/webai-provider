from __future__ import annotations

from typing import TYPE_CHECKING, Any, cast

from ..._native_adapter import AsyncNativeAudioCollection, AsyncNativeProviderMixin
from ...async_provider import AsyncWebAIProvider
from ...base import WebAIProviderType
from ...resources.chat.collections import AsyncChatsCollection
from .base import BaseChatGPTWebAIProvider
from .collections import AsyncChatGPTProjectsCollection
from .resources import (
    AsyncChatGPTChat,
    AsyncChatGPTMessage,
    AsyncChatGPTProject,
    ChatGPTArtifact,
    ChatGPTAttachment,
    ChatGPTResponse,
    ChatGPTSource,
)

if TYPE_CHECKING:
    from ...accounts.account import WebAIAccount


class AsyncChatGPTAudio(AsyncNativeAudioCollection):
    """ChatGPT async dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "chatgpt")


class AsyncChatGPTWebAIProvider(
    AsyncNativeProviderMixin,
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
        transport: Any = None,
    ) -> None:
        del transport
        super().__init__(account, type=type or WebAIProviderType.CHATGPT)
        self._init_native(account, WebAIProviderType.CHATGPT)
