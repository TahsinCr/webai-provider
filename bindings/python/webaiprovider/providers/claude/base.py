from __future__ import annotations

from ...base import BaseWebAIProvider, Capability, WebAIProviderType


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
