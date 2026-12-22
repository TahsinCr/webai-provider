from __future__ import annotations

from typing import TYPE_CHECKING, Any, ClassVar, cast

from ..base import BaseWebAIProvider, Capability, WebAIProviderType
from ..errors import CompatibilityError, RequestNotSentError, StreamError, WebAIProviderError
from ..provider import WebAIProvider
from ..resources.audio.audio import AsyncAudio, Audio
from ..resources.chat.chat import AsyncMovableChat, MovableChat
from ..resources.chat.collections import ChatsCollection
from ..resources.message.attachment import Attachment
from ..resources.message.message import AsyncMessage, Message
from ..resources.model.model import EffortRef, EffortSet, ModelRef
from ..resources.model.types import StaticModelCatalog, effort_ref
from ..resources.project.collections import ProjectsCollection
from ..resources.project.project import AsyncProject, Project
from ..resources.response.artifact import Artifact
from ..resources.response.response import Response
from ..resources.response.source import Source
from . import resolve_lazy_export

if TYPE_CHECKING:
    from ..accounts.account import WebAIAccount
    from .async_providers import AsyncClaudeWebAIProvider


class ClaudeError(WebAIProviderError):
    code = "claude_error"


class ClaudeCompatibilityError(CompatibilityError, ClaudeError):
    code = "claude_compatibility"


class ClaudeRequestNotSent(RequestNotSentError, ClaudeError):
    code = "claude_request_not_sent"


class ClaudeStreamError(StreamError, ClaudeError):
    code = "claude_stream_error"


def _effort(model_id: str, effort_id: str, name: str | None = None) -> EffortRef:
    return effort_ref("claude", model_id, effort_id, name)


class ClaudeOpus46Efforts(EffortSet):
    LOW: ClassVar[EffortRef] = _effort("claude-opus-4-6", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-opus-4-6", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-opus-4-6", "high")
    MAX: ClassVar[EffortRef] = _effort("claude-opus-4-6", "max")


class ClaudeOpus47Efforts(EffortSet):
    LOW: ClassVar[EffortRef] = _effort("claude-opus-4-7", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-opus-4-7", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-opus-4-7", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-opus-4-7", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-opus-4-7", "max")


class ClaudeOpus48Efforts(EffortSet):
    LOW: ClassVar[EffortRef] = _effort("claude-opus-4-8", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-opus-4-8", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-opus-4-8", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-opus-4-8", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-opus-4-8", "max")


class ClaudeOpus5Efforts(EffortSet):
    LOW: ClassVar[EffortRef] = _effort("claude-opus-5", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-opus-5", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-opus-5", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-opus-5", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-opus-5", "max")


class ClaudeOpus55Efforts(EffortSet):
    LOW: ClassVar[EffortRef] = _effort("claude-opus-5-5", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-opus-5-5", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-opus-5-5", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-opus-5-5", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-opus-5-5", "max")


class ClaudeFable52Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "medium"
    LOW: ClassVar[EffortRef] = _effort("claude-fable-5-2", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-fable-5-2", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-fable-5-2", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-fable-5-2", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-fable-5-2", "max")


class ClaudeFable51Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "medium"
    LOW: ClassVar[EffortRef] = _effort("claude-fable-5-1", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-fable-5-1", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-fable-5-1", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-fable-5-1", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-fable-5-1", "max")


class ClaudeFable5Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "medium"
    LOW: ClassVar[EffortRef] = _effort("claude-fable-5", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-fable-5", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-fable-5", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-fable-5", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-fable-5", "max")


class ClaudeSonnet56Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "medium"
    LOW: ClassVar[EffortRef] = _effort("claude-sonnet-5-6", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-sonnet-5-6", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-sonnet-5-6", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-sonnet-5-6", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-sonnet-5-6", "max")


class ClaudeSonnet55Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "medium"
    LOW: ClassVar[EffortRef] = _effort("claude-sonnet-5-5", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-sonnet-5-5", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-sonnet-5-5", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-sonnet-5-5", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-sonnet-5-5", "max")


class ClaudeHaiku55Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "medium"
    LOW: ClassVar[EffortRef] = _effort("claude-haiku-5-5", "low")
    MEDIUM: ClassVar[EffortRef] = _effort("claude-haiku-5-5", "medium")
    HIGH: ClassVar[EffortRef] = _effort("claude-haiku-5-5", "high")
    XHIGH: ClassVar[EffortRef] = _effort("claude-haiku-5-5", "xhigh")
    MAX: ClassVar[EffortRef] = _effort("claude-haiku-5-5", "max")


class ClaudeSonnet5Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "medium:auto"
    LOW_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-5", "low:auto")
    LOW_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-5", "low:off")
    MEDIUM_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-5", "medium:auto")
    MEDIUM_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-5", "medium:off")
    HIGH_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-5", "high:auto")
    HIGH_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-5", "high:off")
    XHIGH_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-5", "xhigh:auto", "Extra High Auto")
    XHIGH_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-5", "xhigh:off", "Extra High Off")
    MAX_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-5", "max:auto")
    MAX_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-5", "max:off")


class ClaudeSonnet46Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "medium:auto"
    LOW_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-4-6", "low:auto")
    LOW_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-4-6", "low:off")
    MEDIUM_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-4-6", "medium:auto")
    MEDIUM_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-4-6", "medium:off")
    HIGH_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-4-6", "high:auto")
    HIGH_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-4-6", "high:off")
    MAX_AUTO: ClassVar[EffortRef] = _effort("claude-sonnet-4-6", "max:auto")
    MAX_OFF: ClassVar[EffortRef] = _effort("claude-sonnet-4-6", "max:off")


class ClaudeOpus45Efforts(EffortSet):
    DEFAULT_EFFORT_ID: ClassVar[str | None] = "high:extended"
    LOW_EXTENDED: ClassVar[EffortRef] = _effort("claude-opus-4-5-20251101", "low:extended")
    LOW_OFF: ClassVar[EffortRef] = _effort("claude-opus-4-5-20251101", "low:off")
    MEDIUM_EXTENDED: ClassVar[EffortRef] = _effort("claude-opus-4-5-20251101", "medium:extended")
    MEDIUM_OFF: ClassVar[EffortRef] = _effort("claude-opus-4-5-20251101", "medium:off")
    HIGH_EXTENDED: ClassVar[EffortRef] = _effort("claude-opus-4-5-20251101", "high:extended")
    HIGH_OFF: ClassVar[EffortRef] = _effort("claude-opus-4-5-20251101", "high:off")


class ClaudeOpus41Efforts(EffortSet):
    EXTENDED: ClassVar[EffortRef] = _effort("claude-opus-4-1-20250805-claude-ai", "extended")
    OFF: ClassVar[EffortRef] = _effort("claude-opus-4-1-20250805-claude-ai", "off")


class ClaudeModels(StaticModelCatalog):
    provider = "claude"

    FABLE_5_2: ClassVar[ModelRef[ClaudeFable52Efforts]] = ModelRef(
        "claude", "claude-fable-5-2", "Claude Fable 5.2", efforts=ClaudeFable52Efforts
    )
    OPUS_5_5: ClassVar[ModelRef[ClaudeOpus55Efforts]] = ModelRef(
        "claude", "claude-opus-5-5", "Claude Opus 5.5", efforts=ClaudeOpus55Efforts
    )
    SONNET_5_6: ClassVar[ModelRef[ClaudeSonnet56Efforts]] = ModelRef(
        "claude", "claude-sonnet-5-6", "Claude Sonnet 5.6", efforts=ClaudeSonnet56Efforts
    )
    SONNET_5_5: ClassVar[ModelRef[ClaudeSonnet55Efforts]] = ModelRef(
        "claude", "claude-sonnet-5-5", "Claude Sonnet 5.5", efforts=ClaudeSonnet55Efforts
    )
    HAIKU_5_5: ClassVar[ModelRef[ClaudeHaiku55Efforts]] = ModelRef(
        "claude", "claude-haiku-5-5", "Claude Haiku 5.5", efforts=ClaudeHaiku55Efforts
    )
    FABLE_5_1: ClassVar[ModelRef[ClaudeFable51Efforts]] = ModelRef(
        "claude", "claude-fable-5-1", "Claude Fable 5.1", efforts=ClaudeFable51Efforts
    )
    FABLE_5: ClassVar[ModelRef[ClaudeFable5Efforts]] = ModelRef(
        "claude", "claude-fable-5", "Claude Fable 5", efforts=ClaudeFable5Efforts
    )
    OPUS_5: ClassVar[ModelRef[ClaudeOpus5Efforts]] = ModelRef(
        "claude", "claude-opus-5", "Claude Opus 5", efforts=ClaudeOpus5Efforts
    )
    OPUS_4_8: ClassVar[ModelRef[ClaudeOpus48Efforts]] = ModelRef(
        "claude", "claude-opus-4-8", "Claude Opus 4.8", efforts=ClaudeOpus48Efforts
    )
    OPUS_4_7: ClassVar[ModelRef[ClaudeOpus47Efforts]] = ModelRef(
        "claude", "claude-opus-4-7", "Claude Opus 4.7", efforts=ClaudeOpus47Efforts
    )
    OPUS_4_6: ClassVar[ModelRef[ClaudeOpus46Efforts]] = ModelRef(
        "claude", "claude-opus-4-6", "Claude Opus 4.6", efforts=ClaudeOpus46Efforts
    )
    OPUS_4_5: ClassVar[ModelRef[ClaudeOpus45Efforts]] = ModelRef(
        "claude", "claude-opus-4-5-20251101", "Claude Opus 4.5", efforts=ClaudeOpus45Efforts
    )
    OPUS_4_1: ClassVar[ModelRef[ClaudeOpus41Efforts]] = ModelRef(
        "claude",
        "claude-opus-4-1-20250805-claude-ai",
        "Claude Opus 4.1",
        efforts=ClaudeOpus41Efforts,
    )
    OPUS_3: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "claude", "claude-3-opus-20240229", "Claude Opus 3", efforts=EffortSet
    )
    SONNET_5: ClassVar[ModelRef[ClaudeSonnet5Efforts]] = ModelRef(
        "claude", "claude-sonnet-5", "Claude Sonnet 5", efforts=ClaudeSonnet5Efforts
    )
    SONNET_4_6: ClassVar[ModelRef[ClaudeSonnet46Efforts]] = ModelRef(
        "claude", "claude-sonnet-4-6", "Claude Sonnet 4.6", efforts=ClaudeSonnet46Efforts
    )


class AsyncClaudeChat(AsyncMovableChat):
    pass


class ClaudeChat(MovableChat):
    __slots__ = ()


class AsyncClaudeProject(AsyncProject):
    __slots__ = ()


class ClaudeProject(Project):
    __slots__ = ()


class ClaudeAttachment(Attachment):
    __slots__ = ()


class AsyncClaudeMessage(AsyncMessage):
    __slots__ = ()
    _attachment_type = ClaudeAttachment


class ClaudeMessage(Message):
    __slots__ = ()
    _attachment_type = ClaudeAttachment


class ClaudeResponse(Response):
    __slots__ = ()


class ClaudeArtifact(Artifact):
    __slots__ = ()


class ClaudeSource(Source):
    __slots__ = ()


class ClaudeAudio(Audio):
    """Claude blocking dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "claude")


class AsyncClaudeAudio(AsyncAudio):
    """Claude async dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "claude")


class BaseClaudeWebAIProvider(BaseWebAIProvider):
    """Shared Claude API metadata and capability declaration."""

    provider_type = WebAIProviderType.CLAUDE
    _capabilities = frozenset(
        {
            Capability.CHAT,
            Capability.TEMPORARY,
            Capability.AUTH,
            Capability.HISTORY,
            Capability.MODELS,
            Capability.EFFORT,
            Capability.PROJECTS,
            Capability.PROJECT_CREATE,
            Capability.PROJECT_UPDATE,
            Capability.RESOURCES,
            Capability.PROJECT_DELETE,
            Capability.PROJECT_MEMBERSHIP,
            Capability.DELETE,
            Capability.RENAME,
            Capability.ATTACHMENTS,
            Capability.MESSAGE_EDIT,
            Capability.MESSAGE_RETRY,
            Capability.WEB_SEARCH,
            Capability.TRANSCRIBE,
        }
    )


class ClaudeWebAIProvider(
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
    ) -> None:
        super().__init__(account, type=type or WebAIProviderType.CLAUDE)


def __getattr__(name: str) -> Any:
    return resolve_lazy_export(
        __package__ or __name__, {"AsyncClaudeWebAIProvider": "async_providers"}, name, globals()
    )


__all__ = [
    "AsyncClaudeAudio",
    "AsyncClaudeChat",
    "AsyncClaudeMessage",
    "AsyncClaudeProject",
    "AsyncClaudeWebAIProvider",
    "BaseClaudeWebAIProvider",
    "ClaudeArtifact",
    "ClaudeAttachment",
    "ClaudeAudio",
    "ClaudeChat",
    "ClaudeCompatibilityError",
    "ClaudeError",
    "ClaudeFable51Efforts",
    "ClaudeFable52Efforts",
    "ClaudeFable5Efforts",
    "ClaudeHaiku55Efforts",
    "ClaudeMessage",
    "ClaudeModels",
    "ClaudeOpus41Efforts",
    "ClaudeOpus45Efforts",
    "ClaudeOpus46Efforts",
    "ClaudeOpus47Efforts",
    "ClaudeOpus48Efforts",
    "ClaudeOpus55Efforts",
    "ClaudeOpus5Efforts",
    "ClaudeProject",
    "ClaudeRequestNotSent",
    "ClaudeResponse",
    "ClaudeSonnet46Efforts",
    "ClaudeSonnet55Efforts",
    "ClaudeSonnet56Efforts",
    "ClaudeSonnet5Efforts",
    "ClaudeSource",
    "ClaudeStreamError",
    "ClaudeWebAIProvider",
]
