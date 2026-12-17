from __future__ import annotations

from typing import TYPE_CHECKING, Any, ClassVar, cast

from ..base import BaseWebAIProvider, Capability, WebAIProviderType
from ..provider import WebAIProvider
from ..resources.audio.collections import AsyncAudioCollection, AudioCollection
from ..resources.chat.chat import AsyncMovableChat, MovableChat
from ..resources.chat.collections import ChatsCollection
from ..resources.message.attachment import Attachment
from ..resources.message.message import AsyncMessage, Message
from ..resources.model.model import EffortSet, ModelRef
from ..resources.model.types import StaticModelCatalog
from ..resources.project.collections import ProjectsCollection
from ..resources.project.project import AsyncProject, Project
from ..resources.response.artifact import Artifact
from ..resources.response.response import Response
from ..resources.response.source import Source
from . import resolve_lazy_export

if TYPE_CHECKING:
    from ..accounts.account import WebAIAccount
    from .async_providers import AsyncGrokWebAIProvider


class GrokModels(StaticModelCatalog):
    provider = "grok"

    AUTO: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "grok", "auto", "Grok Auto", efforts=EffortSet, metadata={"modelMode": "MODEL_MODE_AUTO"}
    )
    GROK_3: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "grok",
        "fast",
        "Grok 3",
        efforts=EffortSet,
        metadata={"modelName": "grok-3", "modelMode": "MODEL_MODE_FAST"},
    )
    GROK_4_7_EXPERT: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "grok",
        "expert",
        "Grok 4.7 Expert",
        efforts=EffortSet,
        metadata={"modelMode": "MODEL_MODE_EXPERT"},
    )
    GROK_4_7_HEAVY: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "grok",
        "heavy",
        "Grok 4.7 Heavy",
        efforts=EffortSet,
        metadata={"modelMode": "MODEL_MODE_HEAVY"},
    )


class AsyncGrokChat(AsyncMovableChat):
    pass


class GrokChat(MovableChat):
    __slots__ = ()


class AsyncGrokProject(AsyncProject):
    __slots__ = ()


class GrokProject(Project):
    __slots__ = ()


class GrokAttachment(Attachment):
    __slots__ = ()


class AsyncGrokMessage(AsyncMessage):
    __slots__ = ()
    _attachment_type = GrokAttachment


class GrokMessage(Message):
    __slots__ = ()
    _attachment_type = GrokAttachment


class GrokResponse(Response):
    __slots__ = ()


class GrokArtifact(Artifact):
    __slots__ = ()


class GrokSource(Source):
    __slots__ = ()


class GrokAudio(AudioCollection):
    """Grok blocking dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "grok")


class AsyncGrokAudio(AsyncAudioCollection):
    """Grok async dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "grok")


class BaseGrokWebAIProvider(BaseWebAIProvider):
    """Shared Grok API metadata and capability declaration."""

    provider_type = WebAIProviderType.GROK
    _capabilities = frozenset(
        {
            Capability.CHAT,
            Capability.TEMPORARY,
            Capability.AUTH,
            Capability.ATTACHMENTS,
            Capability.HISTORY,
            Capability.RENAME,
            Capability.DELETE,
            Capability.MODELS,
            Capability.PROJECTS,
            Capability.PROJECT_CREATE,
            Capability.PROJECT_UPDATE,
            Capability.PROJECT_DELETE,
            Capability.PROJECT_MEMBERSHIP,
            Capability.RESOURCES,
            Capability.MESSAGE_RETRY,
            Capability.MESSAGE_EDIT,
            Capability.WEB_SEARCH,
            Capability.IMAGE_GENERATION,
            Capability.TRANSCRIBE,
        }
    )


class GrokWebAIProvider(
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
    ) -> None:
        super().__init__(account, type=type or WebAIProviderType.GROK)


def __getattr__(name: str) -> Any:
    return resolve_lazy_export(
        __package__ or __name__, {"AsyncGrokWebAIProvider": "async_providers"}, name, globals()
    )


__all__ = [
    "AsyncGrokAudio",
    "AsyncGrokChat",
    "AsyncGrokMessage",
    "AsyncGrokProject",
    "AsyncGrokWebAIProvider",
    "BaseGrokWebAIProvider",
    "GrokArtifact",
    "GrokAttachment",
    "GrokAudio",
    "GrokChat",
    "GrokMessage",
    "GrokModels",
    "GrokProject",
    "GrokResponse",
    "GrokSource",
    "GrokWebAIProvider",
]
