from __future__ import annotations

from ...base import BaseWebAIProvider, Capability, WebAIProviderType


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
