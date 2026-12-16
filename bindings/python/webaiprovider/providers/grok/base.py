from __future__ import annotations

from ...base import BaseWebAIProvider, Capability, WebAIProviderType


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
