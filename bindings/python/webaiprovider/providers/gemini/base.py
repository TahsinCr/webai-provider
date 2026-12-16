from __future__ import annotations

from ...base import BaseWebAIProvider, Capability, WebAIProviderType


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
