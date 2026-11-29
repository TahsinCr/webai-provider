from __future__ import annotations

from dataclasses import dataclass, field
from enum import Enum
from typing import Any

from ...base import Capability
from .attachment import Attachment


class MessageAction(str, Enum):
    EDIT = "edit"
    RETRY = "retry"
    BRANCH = "branch"

    @property
    def capability(self) -> Capability:
        return {
            self.EDIT: Capability.MESSAGE_EDIT,
            self.RETRY: Capability.MESSAGE_RETRY,
            self.BRANCH: Capability.CHAT_BRANCH,
        }[self]


_EDIT_ACTIONS = (MessageAction.EDIT.value,)
_RETRY_ACTIONS = (MessageAction.RETRY.value,)
_BRANCH_ACTIONS = (MessageAction.BRANCH.value,)
_RETRY_BRANCH_ACTIONS = _RETRY_ACTIONS + _BRANCH_ACTIONS


def actions_for(
    role: str, *, final: bool = True, latest: bool = True, branch: bool = False
) -> tuple[str, ...]:
    if not final:
        return ()
    if role == "user":
        return _EDIT_ACTIONS
    if role != "assistant":
        return ()
    if latest:
        return _RETRY_BRANCH_ACTIONS if branch else _RETRY_ACTIONS
    return _BRANCH_ACTIONS if branch else ()


def target_message(
    messages: tuple[MessageData, ...] | list[MessageData], message_id: str, role: str
) -> tuple[int, MessageData]:
    for index, message in enumerate(messages):
        if message.id == message_id:
            if message.role != role or message.channel == "analysis":
                break
            return index, message
    from ...errors import WebAIProviderError

    raise WebAIProviderError("The selected message is no longer on the active conversation path")


@dataclass(frozen=True)
class Content:
    kind: str
    text: str | None = None
    resource: Attachment | None = None
    metadata: dict[str, Any] = field(default_factory=dict, repr=False)


@dataclass(frozen=True)
class MessageData:
    id: str
    role: str
    content: tuple[Content, ...]
    channel: str | None = None
    metadata: dict[str, Any] = field(default_factory=dict, repr=False)
    actions: tuple[str, ...] = ()
