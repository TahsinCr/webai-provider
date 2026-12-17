from __future__ import annotations

from dataclasses import dataclass
from enum import Enum
from typing import TYPE_CHECKING, Any, ClassVar, cast

from ..base import BaseWebAIProvider, Capability, WebAIProviderType
from ..errors import (
    AccountPaused,
    CompatibilityError,
    RemoteNotFound,
    StreamError,
    WebAIProviderError,
)
from ..provider import WebAIProvider
from ..resources.audio.collections import AsyncAudioCollection, AudioCollection
from ..resources.chat.chat import AsyncBranchableChat, BranchableChat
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
from ..resources.tools.types import DeepResearchTool
from . import resolve_lazy_export

if TYPE_CHECKING:
    from ..accounts.account import WebAIAccount
    from .async_providers import AsyncGeminiWebAIProvider


class GeminiError(WebAIProviderError):
    code = "gemini_error"


class GeminiSignInRequired(AccountPaused, GeminiError):
    code = "gemini_sign_in_required"


class GeminiGenerationRejected(GeminiError):
    code = "gemini_generation_rejected"


class GeminiNotFoundError(RemoteNotFound, GeminiError):
    code = "gemini_not_found"


class GeminiCompatibilityError(CompatibilityError, GeminiError):
    code = "gemini_compatibility"


class GeminiStreamError(StreamError, GeminiError):
    code = "gemini_stream_error"


class GeminiHydrogenEfforts(EffortSet):
    STANDARD: ClassVar[EffortRef] = effort_ref("gemini", "gemini-hydrogen", "standard")
    MEDIUM: ClassVar[EffortRef] = effort_ref("gemini", "gemini-hydrogen", "medium")
    EXTENDED: ClassVar[EffortRef] = effort_ref("gemini", "gemini-hydrogen", "extended")


class GeminiNeonEfforts(EffortSet):
    STANDARD: ClassVar[EffortRef] = effort_ref("gemini", "gemini-neon", "standard")
    MEDIUM: ClassVar[EffortRef] = effort_ref("gemini", "gemini-neon", "medium")
    EXTENDED: ClassVar[EffortRef] = effort_ref("gemini", "gemini-neon", "extended")


class GeminiCarbonEfforts(EffortSet):
    STANDARD: ClassVar[EffortRef] = effort_ref("gemini", "gemini-carbon", "standard")
    MEDIUM: ClassVar[EffortRef] = effort_ref("gemini", "gemini-carbon", "medium")
    EXTENDED: ClassVar[EffortRef] = effort_ref("gemini", "gemini-carbon", "extended")


class GeminiModels(StaticModelCatalog):
    provider = "gemini"

    HYDROGEN: ClassVar[ModelRef[GeminiHydrogenEfforts]] = ModelRef(
        "gemini", "gemini-hydrogen", "Gemini 4 Hydrogen", efforts=GeminiHydrogenEfforts
    )
    NEON: ClassVar[ModelRef[GeminiNeonEfforts]] = ModelRef(
        "gemini", "gemini-neon", "Gemini 4 Neon", efforts=GeminiNeonEfforts
    )
    CARBON: ClassVar[ModelRef[GeminiCarbonEfforts]] = ModelRef(
        "gemini", "gemini-carbon", "Gemini 4 Carbon", efforts=GeminiCarbonEfforts
    )


class DeepResearchSources(str, Enum):
    """Selectable research groundings for Gemini Deep Research."""

    WEB = "web"
    CHAT = "chat"
    WEB_AND_CHAT = "web_and_chat"


@dataclass(frozen=True, slots=True)
class GeminiDeepResearchTool(DeepResearchTool):
    """Gemini-specific Deep Research tool with explicit source selection."""

    sources: DeepResearchSources = DeepResearchSources.WEB
    provider_type: ClassVar[str | None] = "gemini"

    def __post_init__(self) -> None:
        DeepResearchTool.__post_init__(self)
        if not isinstance(self.sources, DeepResearchSources):
            raise TypeError("sources must be a DeepResearchSources enum value")


class GeminiNotebooks:
    """Thin API facade for Gemini NotebookLM project listings over the native core."""

    def __init__(self, provider: Any) -> None:
        self._provider = provider

    def list(self, cursor: str | None = None) -> Any:
        return self._provider._list_projects_data(cursor=cursor)

    def get(self, notebook: str) -> Any:
        return self._provider._get_project_data(notebook)

    def chats(self, notebook: str, cursor: str | None = None) -> Any:
        return self._provider._list_project_chats_data(notebook, cursor=cursor)


class AsyncGeminiChat(AsyncBranchableChat):
    pass


class GeminiChat(BranchableChat):
    __slots__ = ()


class AsyncGeminiProject(AsyncProject):
    __slots__ = ()


class GeminiProject(Project):
    __slots__ = ()


class GeminiAttachment(Attachment):
    __slots__ = ()


class AsyncGeminiMessage(AsyncMessage):
    __slots__ = ()
    _attachment_type = GeminiAttachment


class GeminiMessage(Message):
    __slots__ = ()
    _attachment_type = GeminiAttachment


class GeminiResponse(Response):
    __slots__ = ()


class GeminiArtifact(Artifact):
    __slots__ = ()


class GeminiSource(Source):
    __slots__ = ()


class GeminiAudio(AudioCollection):
    """Gemini blocking dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "gemini")


class AsyncGeminiAudio(AsyncAudioCollection):
    """Gemini async dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "gemini")


class BaseGeminiWebAIProvider(BaseWebAIProvider):
    """Shared Gemini API metadata and capability declaration."""

    provider_type = WebAIProviderType.GEMINI
    _capabilities = frozenset(
        {
            Capability.CHAT,
            Capability.HISTORY,
            Capability.DELETE,
            Capability.AUTH,
            Capability.MODELS,
            Capability.EFFORT,
            Capability.ATTACHMENTS,
            Capability.TEMPORARY,
            Capability.MESSAGE_EDIT,
            Capability.MESSAGE_RETRY,
            Capability.CHAT_BRANCH,
            Capability.RENAME,
            Capability.PROJECTS,
            Capability.PROJECT_CREATE,
            Capability.PROJECT_UPDATE,
            Capability.PROJECT_DELETE,
            Capability.RESOURCES,
            Capability.WEB_SEARCH,
            Capability.IMAGE_GENERATION,
            Capability.DEEP_RESEARCH,
            Capability.TRANSCRIBE,
        }
    )


class GeminiWebAIProvider(
    WebAIProvider[ChatsCollection[GeminiChat], ProjectsCollection[GeminiProject]],
    BaseGeminiWebAIProvider,
):
    _chat_followup_page_size = 100
    _message_type = GeminiMessage
    _response_type = GeminiResponse
    _source_type = GeminiSource
    _artifact_type = GeminiArtifact
    _attachment_type = GeminiAttachment

    def _make_chats(self) -> ChatsCollection[GeminiChat]:
        return ChatsCollection(self, GeminiChat)

    def _make_projects(self) -> ProjectsCollection[GeminiProject]:
        return ProjectsCollection(self, GeminiProject)

    def _make_audio(self) -> GeminiAudio:
        return GeminiAudio(self)

    @property
    def audio(self) -> GeminiAudio:
        return cast("GeminiAudio", self._audio)

    def __init__(
        self,
        account: WebAIAccount,
        *,
        type: WebAIProviderType | str | None = None,
    ) -> None:
        super().__init__(account, type=type or WebAIProviderType.GEMINI)
        self.notebooks = GeminiNotebooks(self)


def __getattr__(name: str) -> Any:
    return resolve_lazy_export(
        __package__ or __name__, {"AsyncGeminiWebAIProvider": "async_providers"}, name, globals()
    )


__all__ = [
    "AsyncGeminiAudio",
    "AsyncGeminiChat",
    "AsyncGeminiMessage",
    "AsyncGeminiProject",
    "AsyncGeminiWebAIProvider",
    "BaseGeminiWebAIProvider",
    "DeepResearchSources",
    "GeminiArtifact",
    "GeminiAttachment",
    "GeminiAudio",
    "GeminiCarbonEfforts",
    "GeminiChat",
    "GeminiCompatibilityError",
    "GeminiDeepResearchTool",
    "GeminiError",
    "GeminiGenerationRejected",
    "GeminiHydrogenEfforts",
    "GeminiMessage",
    "GeminiModels",
    "GeminiNeonEfforts",
    "GeminiNotFoundError",
    "GeminiNotebooks",
    "GeminiProject",
    "GeminiResponse",
    "GeminiSignInRequired",
    "GeminiSource",
    "GeminiStreamError",
    "GeminiWebAIProvider",
]
