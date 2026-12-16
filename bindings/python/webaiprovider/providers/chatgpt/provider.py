from __future__ import annotations

from typing import TYPE_CHECKING, Any, cast

from ..._native_adapter import NativeAudioCollection, NativeProviderMixin
from ...base import WebAIProviderType
from ...provider import WebAIProvider
from ...resources.chat.collections import ChatsCollection
from .base import BaseChatGPTWebAIProvider
from .collections import ChatGPTProjectsCollection
from .resources import (
    ChatGPTArtifact,
    ChatGPTAttachment,
    ChatGPTChat,
    ChatGPTMessage,
    ChatGPTProject,
    ChatGPTResponse,
    ChatGPTSource,
)

if TYPE_CHECKING:
    from ...accounts.account import WebAIAccount


class ChatGPTAudio(NativeAudioCollection):
    """ChatGPT blocking dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "chatgpt")


class ChatGPTWebAIProvider(
    NativeProviderMixin,
    WebAIProvider[ChatsCollection[ChatGPTChat], ChatGPTProjectsCollection],
    BaseChatGPTWebAIProvider,
):
    _chat_page_size = 100
    _chat_initial_page_floor = 100
    _message_type = ChatGPTMessage
    _response_type = ChatGPTResponse
    _source_type = ChatGPTSource
    _artifact_type = ChatGPTArtifact
    _attachment_type = ChatGPTAttachment

    def _make_chats(self) -> ChatsCollection[ChatGPTChat]:
        return ChatsCollection(self, ChatGPTChat)

    def _make_projects(self) -> ChatGPTProjectsCollection:
        return ChatGPTProjectsCollection(self, ChatGPTProject)

    def _make_audio(self) -> ChatGPTAudio:
        return ChatGPTAudio(self)

    @property
    def audio(self) -> ChatGPTAudio:
        return cast("ChatGPTAudio", self._audio)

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
