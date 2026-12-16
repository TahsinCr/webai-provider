from __future__ import annotations

from typing import TYPE_CHECKING, Any, cast

from ..._native_adapter import NativeAudioCollection, NativeProviderMixin
from ...base import WebAIProviderType
from ...provider import WebAIProvider
from ...resources.chat.collections import ChatsCollection
from ...resources.project.collections import ProjectsCollection
from .base import BaseClaudeWebAIProvider
from .resources import (
    ClaudeArtifact,
    ClaudeAttachment,
    ClaudeChat,
    ClaudeMessage,
    ClaudeProject,
    ClaudeResponse,
    ClaudeSource,
)

if TYPE_CHECKING:
    from ...accounts.account import WebAIAccount


class ClaudeAudio(NativeAudioCollection):
    """Claude blocking dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "claude")


class ClaudeWebAIProvider(
    NativeProviderMixin,
    WebAIProvider[ChatsCollection[ClaudeChat], ProjectsCollection[ClaudeProject]],
    BaseClaudeWebAIProvider,
):
    _message_type = ClaudeMessage
    _response_type = ClaudeResponse
    _source_type = ClaudeSource
    _artifact_type = ClaudeArtifact
    _attachment_type = ClaudeAttachment

    def _make_chats(self) -> ChatsCollection[ClaudeChat]:
        return ChatsCollection(self, ClaudeChat)

    def _make_projects(self) -> ProjectsCollection[ClaudeProject]:
        return ProjectsCollection(self, ClaudeProject)

    def _make_audio(self) -> ClaudeAudio:
        return ClaudeAudio(self)

    @property
    def audio(self) -> ClaudeAudio:
        return cast("ClaudeAudio", self._audio)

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
