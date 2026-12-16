from __future__ import annotations

from typing import TYPE_CHECKING, Any, cast

from ..._native_adapter import NativeAudioCollection, NativeProviderMixin
from ...base import WebAIProviderType
from ...provider import WebAIProvider
from ...resources.chat.collections import ChatsCollection
from ...resources.project.collections import ProjectsCollection
from .base import BaseGrokWebAIProvider
from .resources import (
    GrokArtifact,
    GrokAttachment,
    GrokChat,
    GrokMessage,
    GrokProject,
    GrokResponse,
    GrokSource,
)

if TYPE_CHECKING:
    from ...accounts.account import WebAIAccount


class GrokAudio(NativeAudioCollection):
    """Grok blocking dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "grok")


class GrokWebAIProvider(
    NativeProviderMixin,
    WebAIProvider[ChatsCollection[GrokChat], ProjectsCollection[GrokProject]],
    BaseGrokWebAIProvider,
):
    _chat_page_size = 100
    _message_type = GrokMessage
    _response_type = GrokResponse
    _source_type = GrokSource
    _artifact_type = GrokArtifact
    _attachment_type = GrokAttachment

    def _make_chats(self) -> ChatsCollection[GrokChat]:
        return ChatsCollection(self, GrokChat)

    def _make_projects(self) -> ProjectsCollection[GrokProject]:
        return ProjectsCollection(self, GrokProject)

    def _make_audio(self) -> GrokAudio:
        return GrokAudio(self)

    @property
    def audio(self) -> GrokAudio:
        return cast("GrokAudio", self._audio)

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
