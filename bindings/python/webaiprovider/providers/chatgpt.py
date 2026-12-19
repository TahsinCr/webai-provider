from __future__ import annotations

from typing import TYPE_CHECKING, Any, ClassVar, cast

from ..base import BaseWebAIProvider, Capability, WebAIProviderType
from ..errors import AuthenticationError, WebAIProviderError
from ..provider import WebAIProvider
from ..resources.audio.audio import AsyncAudio, Audio
from ..resources.chat.chat import (
    AsyncBranchableChat,
    AsyncMovableChat,
    BranchableChat,
    MovableChat,
)
from ..resources.chat.collections import ChatsCollection
from ..resources.message.attachment import Attachment
from ..resources.message.message import AsyncMessage, Message
from ..resources.model.model import EffortRef, EffortSet, ModelRef
from ..resources.model.types import StaticModelCatalog
from ..resources.project.collections import AsyncProjectsCollection, ProjectsCollection
from ..resources.project.project import AsyncProject, Project
from ..resources.response.artifact import Artifact
from ..resources.response.response import Response
from ..resources.response.source import Source
from . import resolve_lazy_export

if TYPE_CHECKING:
    from ..accounts.account import WebAIAccount
    from .async_providers import AsyncChatGPTWebAIProvider


class ChatGPTError(WebAIProviderError):
    code = "chatgpt_error"


class ChatGPTAuthenticationError(ChatGPTError, AuthenticationError):
    code = "chatgpt_authentication_error"


class SentinelCompatibilityError(ChatGPTError):
    code = "chatgpt_sentinel_incompatible"
    message_submitted = False


class GPT56ThinkingEfforts(EffortSet):
    MEDIUM: ClassVar[EffortRef] = EffortRef(
        "chatgpt", "gpt-5-6-thinking", "standard", "Medium", rank=0
    )
    HIGH: ClassVar[EffortRef] = EffortRef("chatgpt", "gpt-5-6-thinking", "extended", "High", rank=1)


class GPT6ThinkingEfforts(EffortSet):
    MEDIUM: ClassVar[EffortRef] = EffortRef(
        "chatgpt", "gpt-6-thinking", "standard", "Medium", rank=0
    )
    HIGH: ClassVar[EffortRef] = EffortRef("chatgpt", "gpt-6-thinking", "extended", "High", rank=1)


class GPT62ThinkingEfforts(EffortSet):
    MEDIUM: ClassVar[EffortRef] = EffortRef(
        "chatgpt", "gpt-6-2-thinking", "standard", "Medium", rank=0
    )
    HIGH: ClassVar[EffortRef] = EffortRef("chatgpt", "gpt-6-2-thinking", "extended", "High", rank=1)


class _ChatGPTWorkModeEfforts(EffortSet):
    """Typed effort set base for unified ChatGPT work-mode (`-wm`) models."""

    MIN: ClassVar[EffortRef]
    STANDARD: ClassVar[EffortRef]
    EXTENDED: ClassVar[EffortRef]
    XHIGH: ClassVar[EffortRef]
    MAX: ClassVar[EffortRef]


def _make_wm_efforts(model_id: str) -> type[_ChatGPTWorkModeEfforts]:
    cls_name = f"ChatGPT_{model_id.replace('-', '_').replace('.', '_')}_Efforts"
    return type(
        cls_name,
        (_ChatGPTWorkModeEfforts,),
        {
            "MIN": EffortRef("chatgpt", model_id, "min", "Min", rank=0),
            "STANDARD": EffortRef("chatgpt", model_id, "standard", "Standard", rank=1),
            "EXTENDED": EffortRef("chatgpt", model_id, "extended", "Extended", rank=2),
            "XHIGH": EffortRef("chatgpt", model_id, "xhigh", "Extra High", rank=3),
            "MAX": EffortRef("chatgpt", model_id, "max", "Max", rank=4),
        },
    )


GPT56SolWmEfforts = _make_wm_efforts("gpt-5.6-sol-wm")
GPT56TerraWmEfforts = _make_wm_efforts("gpt-5.6-terra-wm")
GPT56LunaWmEfforts = _make_wm_efforts("gpt-5.6-luna-wm")
GPT6AstraWmEfforts = _make_wm_efforts("gpt-6-astra-wm")
GPT6SolWmEfforts = _make_wm_efforts("gpt-6-sol-wm")
GPT6LunaWmEfforts = _make_wm_efforts("gpt-6-luna-wm")
GPT61SolWmEfforts = _make_wm_efforts("gpt-6.1-sol-wm")
GPT61TerraWmEfforts = _make_wm_efforts("gpt-6.1-terra-wm")
GPT62ThinkingWmEfforts = _make_wm_efforts("gpt-6-2-thinking-wm")
GPT62SolWmEfforts = _make_wm_efforts("gpt-6.2-sol-wm")
GPT62AstraWmEfforts = _make_wm_efforts("gpt-6.2-astra-wm")
GPT63AstraWmEfforts = _make_wm_efforts("gpt-6.3-astra-wm")


_STD_META: dict[str, bool] = {
    "work_mode": False,
    "supports_temporary": True,
    "supports_project_only": True,
}
_WM_META: dict[str, bool] = {
    "work_mode": True,
    "supports_temporary": False,
    "supports_project_only": False,
}


class ChatGPTModels(StaticModelCatalog):
    provider = "chatgpt"

    GPT_5_6_INSTANT: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "chatgpt", "gpt-5-6-instant", "GPT-5.6 Instant", efforts=EffortSet, metadata=_STD_META
    )
    GPT_5_6_THINKING: ClassVar[ModelRef[GPT56ThinkingEfforts]] = ModelRef(
        "chatgpt",
        "gpt-5-6-thinking",
        "GPT-5.6 Thinking",
        efforts=GPT56ThinkingEfforts,
        metadata=_STD_META,
    )
    GPT_5_6_THINKING_MINI: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "chatgpt",
        "gpt-5-6-t-mini",
        "GPT-5.6 Thinking Mini",
        efforts=EffortSet,
        metadata=_STD_META,
    )
    GPT_6_INSTANT: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "chatgpt", "gpt-6-instant", "GPT-6 Instant", efforts=EffortSet, metadata=_STD_META
    )
    GPT_6_THINKING: ClassVar[ModelRef[GPT6ThinkingEfforts]] = ModelRef(
        "chatgpt",
        "gpt-6-thinking",
        "GPT-6 Thinking",
        efforts=GPT6ThinkingEfforts,
        metadata=_STD_META,
    )
    GPT_6_THINKING_MINI: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "chatgpt", "gpt-6-t-mini", "GPT-6 Thinking Mini", efforts=EffortSet, metadata=_STD_META
    )
    GPT_6_2_AUTO: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "chatgpt", "gpt-6-2", "GPT-6.2 Auto", efforts=EffortSet, metadata=_STD_META
    )
    GPT_6_2_INSTANT: ClassVar[ModelRef[EffortSet]] = ModelRef(
        "chatgpt", "gpt-6-2-instant", "GPT-6.2 Instant", efforts=EffortSet, metadata=_STD_META
    )
    GPT_6_2_THINKING: ClassVar[ModelRef[GPT62ThinkingEfforts]] = ModelRef(
        "chatgpt",
        "gpt-6-2-thinking",
        "GPT-6.2 Thinking",
        efforts=GPT62ThinkingEfforts,
        metadata=_STD_META,
    )
    GPT_5_6_SOL_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt", "gpt-5.6-sol-wm", "GPT-5.6 Sol", efforts=GPT56SolWmEfforts, metadata=_WM_META
    )
    GPT_5_6_TERRA_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt",
        "gpt-5.6-terra-wm",
        "GPT-5.6 Terra",
        efforts=GPT56TerraWmEfforts,
        metadata=_WM_META,
    )
    GPT_5_6_LUNA_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt", "gpt-5.6-luna-wm", "GPT-5.6 Luna", efforts=GPT56LunaWmEfforts, metadata=_WM_META
    )
    GPT_6_ASTRA_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt", "gpt-6-astra-wm", "GPT-6 Astra", efforts=GPT6AstraWmEfforts, metadata=_WM_META
    )
    GPT_6_SOL_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt", "gpt-6-sol-wm", "GPT-6 Sol", efforts=GPT6SolWmEfforts, metadata=_WM_META
    )
    GPT_6_LUNA_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt", "gpt-6-luna-wm", "GPT-6 Luna", efforts=GPT6LunaWmEfforts, metadata=_WM_META
    )
    GPT_6_1_SOL_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt", "gpt-6.1-sol-wm", "GPT-6.1 Sol", efforts=GPT61SolWmEfforts, metadata=_WM_META
    )
    GPT_6_1_TERRA_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt",
        "gpt-6.1-terra-wm",
        "GPT-6.1 Terra",
        efforts=GPT61TerraWmEfforts,
        metadata=_WM_META,
    )
    GPT_6_2_THINKING_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt",
        "gpt-6-2-thinking-wm",
        "GPT-6.2",
        efforts=GPT62ThinkingWmEfforts,
        metadata=_WM_META,
    )
    GPT_6_2_SOL_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt", "gpt-6.2-sol-wm", "GPT-6.2 Sol", efforts=GPT62SolWmEfforts, metadata=_WM_META
    )
    GPT_6_2_ASTRA_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt",
        "gpt-6.2-astra-wm",
        "GPT-6.2 Astra",
        efforts=GPT62AstraWmEfforts,
        metadata=_WM_META,
    )
    GPT_6_3_ASTRA_WM: ClassVar[ModelRef[_ChatGPTWorkModeEfforts]] = ModelRef(
        "chatgpt",
        "gpt-6.3-astra-wm",
        "GPT-6.3 Astra",
        efforts=GPT63AstraWmEfforts,
        metadata=_WM_META,
    )


class AsyncChatGPTChat(AsyncBranchableChat, AsyncMovableChat):
    async def move_to(self, project: AsyncProject | str | None) -> AsyncChatGPTChat:
        """Assign, transfer, or detach this conversation."""
        return await self._move_to(project, allow_reassignment=True)


class ChatGPTChat(BranchableChat, MovableChat):
    __slots__ = ()

    def move_to(self, project: Project | str | None) -> ChatGPTChat:
        """Assign, transfer, or detach this conversation."""
        return self._move_to(project, allow_reassignment=True)


class AsyncChatGPTProject(AsyncProject):
    __slots__ = ()


class ChatGPTProject(Project):
    __slots__ = ()


class ChatGPTAttachment(Attachment):
    __slots__ = ()


class AsyncChatGPTMessage(AsyncMessage):
    __slots__ = ()
    _attachment_type = ChatGPTAttachment


class ChatGPTMessage(Message):
    __slots__ = ()
    _attachment_type = ChatGPTAttachment


class ChatGPTResponse(Response):
    __slots__ = ()


class ChatGPTArtifact(Artifact):
    __slots__ = ()


class ChatGPTSource(Source):
    __slots__ = ()


class AsyncChatGPTProjectsCollection(AsyncProjectsCollection[AsyncChatGPTProject]):
    async def create(
        self,
        title: str,
        *,
        instruction: str | None = None,
        memory_share: bool = True,
    ) -> AsyncChatGPTProject:
        """Create a project with shared default memory or project-only memory."""
        return await self._create_project(title, instruction, memory_share=memory_share)


class ChatGPTProjectsCollection(ProjectsCollection[ChatGPTProject]):
    def create(
        self,
        title: str,
        *,
        instruction: str | None = None,
        memory_share: bool = True,
    ) -> ChatGPTProject:
        """Create a project with shared default memory or project-only memory."""
        return self._create_project(title, instruction, memory_share=memory_share)


class ChatGPTAudio(Audio):
    """ChatGPT blocking dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "chatgpt")


class AsyncChatGPTAudio(AsyncAudio):
    """ChatGPT async dictation audio resource backed by ``libwebaiprovider``."""

    def __init__(self, provider: Any) -> None:
        super().__init__(provider, "chatgpt")


class BaseChatGPTWebAIProvider(BaseWebAIProvider):
    """Shared ChatGPT API metadata and capability declaration."""

    provider_type = WebAIProviderType.CHATGPT
    _capabilities = frozenset(
        {
            Capability.CHAT,
            Capability.DELETE,
            Capability.PROJECT_DELETE,
            Capability.ATTACHMENTS,
            Capability.TEMPORARY,
            Capability.HISTORY,
            Capability.RENAME,
            Capability.AUTH,
            Capability.PROJECTS,
            Capability.PROJECT_CREATE,
            Capability.PROJECT_UPDATE,
            Capability.RESOURCES,
            Capability.PROJECT_MEMBERSHIP,
            Capability.MODELS,
            Capability.EFFORT,
            Capability.MESSAGE_EDIT,
            Capability.MESSAGE_RETRY,
            Capability.CHAT_BRANCH,
            Capability.WEB_SEARCH,
            Capability.IMAGE_GENERATION,
            Capability.DEEP_RESEARCH,
            Capability.TRANSCRIBE,
        }
    )


class ChatGPTWebAIProvider(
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
    ) -> None:
        super().__init__(account, type=type or WebAIProviderType.CHATGPT)


def __getattr__(name: str) -> Any:
    return resolve_lazy_export(
        __package__ or __name__, {"AsyncChatGPTWebAIProvider": "async_providers"}, name, globals()
    )


__all__ = [
    "AsyncChatGPTAudio",
    "AsyncChatGPTChat",
    "AsyncChatGPTMessage",
    "AsyncChatGPTProject",
    "AsyncChatGPTProjectsCollection",
    "AsyncChatGPTWebAIProvider",
    "BaseChatGPTWebAIProvider",
    "ChatGPTArtifact",
    "ChatGPTAttachment",
    "ChatGPTAudio",
    "ChatGPTAuthenticationError",
    "ChatGPTChat",
    "ChatGPTError",
    "ChatGPTMessage",
    "ChatGPTModels",
    "ChatGPTProject",
    "ChatGPTProjectsCollection",
    "ChatGPTResponse",
    "ChatGPTSource",
    "ChatGPTWebAIProvider",
    "GPT56ThinkingEfforts",
    "GPT62ThinkingEfforts",
    "GPT6ThinkingEfforts",
    "SentinelCompatibilityError",
]
