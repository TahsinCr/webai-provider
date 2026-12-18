from __future__ import annotations

import contextlib
import contextvars
import logging
import threading
from collections.abc import Generator, Iterator
from time import monotonic
from typing import TYPE_CHECKING, Any, TypeVar, cast
from weakref import WeakValueDictionary

from flowevent import ErrorPolicy, EventBus, EventEnvelope

from ._native import (
    _NativeClient,
    call_native,
    parse_chats_page,
    parse_conversation,
    parse_models_catalog,
    parse_project,
    parse_project_options,
    parse_projects_page,
    resolve_research_ids,
    response_from_research_json,
    sync_wait_research,
)
from .accounts.status import SessionStatus
from .base import (
    _OPENING_PROVIDERS,
    BaseWebAIProvider,
    Capability,
    WebAIProviderType,
    _construct_provider,
)
from .collections import _publish_collection_change
from .core.hooks import OperationHooks
from .core.state import (
    _LIFECYCLE_TERMINAL_STATES,
    _LIFECYCLE_TRANSITIONS,
    LifecycleState,
    StateMachine,
)
from .core.timing import _STREAM_PAUSED, _stream_deadline, _StreamPause
from .errors import AccountPaused, FeatureUnavailable, WebAIProviderError
from .resources.audio.collections import AudioCollection
from .resources.chat.chat import Chat
from .resources.chat.collections import ChatsCollection
from .resources.chat.types import Conversation
from .resources.message.attachment import Attachment
from .resources.message.message import Message
from .resources.message.protocol import ConversationBound
from .resources.message.request import build_message_request_pipeline, run_pipeline
from .resources.model.collections import ModelsCollection
from .resources.model.model import EffortRef, ModelCatalog, ModelRef, ModelSelection
from .resources.model.types import Models, _model_refs_from_catalog
from .resources.project.collections import ProjectsCollection
from .resources.project.project import Project
from .resources.project.types import ProjectData, ProjectOptions
from .resources.response.artifact import Artifact
from .resources.response.operation import StreamEvent, _close_iterator, _StreamEventTranslator
from .resources.response.research import ResearchStatus, with_research_status
from .resources.response.response import Response
from .resources.response.source import Source

if TYPE_CHECKING:
    from typing_extensions import TypeVar as DefaultTypeVar

    from .accounts.account import WebAIAccount
    from .resources.message.protocol import ProviderRequest, ProviderStreamEvent
    from .resources.response.operation import MessageOperation


if TYPE_CHECKING:
    _ChatsT = DefaultTypeVar(
        "_ChatsT", bound=ChatsCollection[Any], covariant=True, default=ChatsCollection[Chat]
    )
    _ProjectsT = DefaultTypeVar(
        "_ProjectsT",
        bound=ProjectsCollection[Any],
        covariant=True,
        default=ProjectsCollection[Project],
    )
else:
    _ChatsT = TypeVar("_ChatsT", covariant=True)
    _ProjectsT = TypeVar("_ProjectsT", covariant=True)


_ProviderT = TypeVar("_ProviderT", bound="WebAIProvider[Any, Any]")


_CLOSING_PROVIDER: contextvars.ContextVar[int | None] = contextvars.ContextVar(
    "webai_sync_closing_provider", default=None
)
_log = logging.getLogger(__name__)


class WebAIProvider(BaseWebAIProvider[_ChatsT, _ProjectsT, ModelsCollection]):
    """Native blocking provider session running all operations on the caller thread."""

    def __new__(cls: type[_ProviderT], *args: Any, **options: Any) -> _ProviderT:
        return _construct_provider(cls, WebAIProvider, args, options, asynchronous=False)

    _chat_page_size = 50
    _chat_initial_page_floor = 1
    _chat_followup_page_size: int | None = None
    _message_type = Message
    _response_type = Response
    _source_type = Source
    _artifact_type = Artifact
    _attachment_type = Attachment

    def __init__(
        self,
        account: WebAIAccount,
        *,
        type: WebAIProviderType | str | None = None,
    ) -> None:
        super().__init__(account, type=type)
        self._native = _NativeClient(account, self.type)
        self.events: EventBus[EventEnvelope[str]] = EventBus(error_policy=ErrorPolicy.ISOLATE)
        self._event_sequence = 0
        self._event_lock = threading.Lock()
        self.hooks: OperationHooks = OperationHooks()
        self.lifecycle = StateMachine(
            initial=LifecycleState.CREATED,
            transitions=_LIFECYCLE_TRANSITIONS,
            terminal=_LIFECYCLE_TERMINAL_STATES,
        )
        self._opened = False
        self._lifecycle_condition = threading.Condition()
        self._closing_in_progress = False
        self._close_error: BaseException | None = None
        self._active_operations = 0
        self._parked_sends: dict[MessageOperation, int] = {}
        self._locks_guard = threading.Lock()
        self._locks: WeakValueDictionary[tuple[str, str], threading.Lock] = WeakValueDictionary()
        self._chats = self._make_chats()
        self._projects = self._make_projects()
        self._audio = self._make_audio()
        self.models = ModelsCollection(self._load_models, provider=self)
        self._send_pipeline = build_message_request_pipeline(
            provider_id=self.id,
            account_id=self.account_id,
            model_resolver=self.models.resolve,
        )

    def _make_chats(self) -> _ChatsT:
        return cast("_ChatsT", ChatsCollection(self, Chat))

    def _make_projects(self) -> _ProjectsT:
        return cast("_ProjectsT", ProjectsCollection(self, Project))

    def _make_audio(self) -> AudioCollection:
        return AudioCollection(self)

    @property
    def audio(self) -> AudioCollection:
        return cast("AudioCollection", self._audio)

    def _ensure_native_client(self, *, opened: bool = False) -> Any:
        return self._native.ensure_client(opened=opened)

    def _lock(self, kind: str, remote_id: str) -> threading.Lock:
        key = (kind, remote_id)
        with self._locks_guard:
            lock = self._locks.get(key)
            if lock is None:
                lock = threading.Lock()
                self._locks[key] = lock
            return lock

    def _send_lock(self, conversation_id: str) -> threading.Lock:
        self._check_parked_send(conversation_id)
        return self._lock("chat", conversation_id)

    def _bind_send_lock(self, conversation_id: str, lock: threading.Lock) -> None:
        with self._locks_guard:
            self._locks["chat", conversation_id] = lock

    def _project_lock(self, project_id: str) -> threading.Lock:
        return self._lock("project", project_id)

    @contextlib.contextmanager
    def _activity(self, *, send_lock_id: int | None = None):
        if send_lock_id is not None and self._has_active_operation(send_lock_id=send_lock_id):
            raise WebAIProviderError(
                "A send hook cannot start another send in the same conversation"
            )
        nested = self._has_active_operation()
        with self._operation_marker(send_lock_id=send_lock_id):
            self._begin_activity(nested=nested)
            try:
                yield
            except AccountPaused:
                self.account._clear_verified_session()
                raise
            finally:
                self._end_activity()

    def _set_send_parked(self, operation: MessageOperation, parked: bool) -> bool:
        with self._lifecycle_condition:
            if not parked:
                self._parked_sends.pop(operation, None)
            elif self.closing or self.closed:
                return False
            else:
                self._parked_sends[operation] = threading.get_ident()
            return True

    def _begin_activity(self, *, nested: bool = False) -> None:
        with self._lifecycle_condition:
            if self.lifecycle_state == LifecycleState.OPENING:
                self._wait_for_opening()
            if self.lifecycle_state == LifecycleState.CLOSE_FAILED:
                raise WebAIProviderError("Provider cleanup failed; call close() again")
            if self.closed or (self.closing and not nested):
                raise WebAIProviderError("Provider is closing or is closed")
            self._active_operations += 1

    def _end_activity(self) -> None:
        with self._lifecycle_condition:
            self._active_operations -= 1
            if self._active_operations == 0:
                self._lifecycle_condition.notify_all()

    def _emit(
        self,
        name: str,
        *,
        operation_id: str | None = None,
        resource_id: str | None = None,
        payload: object | None = None,
    ) -> None:
        with self._event_lock:
            self._event_sequence += 1
            seq = self._event_sequence
        if not self.events.subscriber_count:
            return
        self.events.publish(
            self._next_event_envelope(
                seq,
                name,
                operation_id=operation_id,
                resource_id=resource_id,
                payload=payload,
            )
        )

    def _emit_safe(
        self,
        name: str,
        *,
        operation_id: str | None = None,
        resource_id: str | None = None,
        payload: object | None = None,
    ) -> None:
        try:
            self._emit(name, operation_id=operation_id, resource_id=resource_id, payload=payload)
        except Exception as error:
            _log.warning("Event dispatch failed: event=%s error=%s", name, type(error).__name__)

    def _load_models(self, refresh: bool = False) -> list[ModelRef]:
        with self._activity():
            catalog = self._load_catalog(force=refresh)
            return _model_refs_from_catalog(self.type.value, catalog)

    def _wait_for_opening(self) -> None:
        if self.lifecycle_state == LifecycleState.OPENING:
            if id(self) in _OPENING_PROVIDERS.get():
                raise WebAIProviderError(
                    "Cannot perform this operation from a provider opening callback"
                )
            self._lifecycle_condition.wait_for(
                lambda: self.lifecycle_state != LifecycleState.OPENING
            )

    def _open_session(self, *, reuse_open: bool = False) -> bool:
        with self._lifecycle_condition:
            self._wait_for_opening()
            if not self._begin_open_transition(reuse_open=reuse_open):
                return False

        token = _OPENING_PROVIDERS.set((*_OPENING_PROVIDERS.get(), id(self)))
        try:
            self._emit_safe("provider.opening")
            self._prepare_session()
        except BaseException as error:
            try:
                with contextlib.suppress(Exception):
                    self._close_session_resources()
            finally:
                with self._lifecycle_condition:
                    self._transition_open_failed()
                    self._lifecycle_condition.notify_all()
            self._emit_safe("provider.open_failed", payload={"error_type": type(error).__name__})
            raise
        else:
            with self._lifecycle_condition:
                self._transition_opened()
                self._lifecycle_condition.notify_all()
            self._emit_safe("provider.opened")
            return True
        finally:
            _OPENING_PROVIDERS.reset(token)

    def open(self: _ProviderT) -> _ProviderT:
        self._open_session()
        return self

    def _close_session_resources(self) -> None:
        self.models._clear()
        self._close_session()

    def close(self) -> None:
        if _CLOSING_PROVIDER.get() == id(self):
            raise WebAIProviderError(
                "close() cannot be called from a provider closing event callback"
            )
        if self._has_active_operation():
            raise WebAIProviderError("Cannot close a provider from one of its active operations")
        with self._lifecycle_condition:
            self._wait_for_opening()
            if self.closed:
                return
            if self._closing_in_progress:
                self._lifecycle_condition.wait_for(lambda: not self._closing_in_progress)
                if self._close_error is not None:
                    raise self._close_error
                return
            if self.lifecycle.can_transition(LifecycleState.CLOSING):
                self.lifecycle.transition(LifecycleState.CLOSING)
            self._closing_in_progress = True
            self._close_error = None
            parked = tuple(self._parked_sends)

        token = _CLOSING_PROVIDER.set(id(self))
        try:
            self._emit_safe("provider.closing")
            for operation in parked:
                operation.cancel()
            with self._lifecycle_condition:
                self._lifecycle_condition.wait_for(lambda: self._active_operations == 0)
            self._opened = False
            try:
                self._close_session_resources()
            except BaseException as error:
                self._transition_close_failed()
                self._close_error = error
                self._emit_safe(
                    "provider.close_failed", payload={"error_type": type(error).__name__}
                )
                raise
            self._transition_closed()
            self._emit_safe("provider.closed")
            self.events.close()
        finally:
            _CLOSING_PROVIDER.reset(token)
            with self._lifecycle_condition:
                self._closing_in_progress = False
                self._lifecycle_condition.notify_all()

    def _check_parked_send(self, conversation_id: str) -> None:
        caller = threading.get_ident()
        with self._lifecycle_condition:
            if any(
                owner == caller and (pending.chat.remote_id or pending.chat.id) == conversation_id
                for pending, owner in self._parked_sends.items()
            ):
                raise WebAIProviderError(
                    "Resume or cancel the paused send before reusing this chat"
                )

    def _prepare_chat(self, chat: Any) -> None:
        conversation_id = chat.remote_id or chat.id
        lock = self._send_lock(conversation_id)
        with self._activity(send_lock_id=id(lock)), lock:
            self._require_provider()
            self._warm_chat(chat)

    def _warm_chat(self, chat: Any) -> None:
        cid = getattr(chat, "remote_id", None) or getattr(chat, "id", "")
        if cid:
            client = self._ensure_native_client(opened=True)
            with contextlib.suppress(Exception):
                call_native(client.chats_prepare, cid)

    def _execute_stream(
        self, operation: MessageOperation
    ) -> Generator[StreamEvent | _StreamPause, None, None]:
        chat = operation.chat
        lock = self._send_lock(chat.remote_id or chat.id)
        # The operation releases this scope after publishing its terminal record.
        scope = operation._send_scope
        scope.enter_context(self._activity(send_lock_id=id(lock)))
        while (deadline := _stream_deadline.get()) is not None:
            remaining = deadline - monotonic()
            if remaining > 0 and lock.acquire(timeout=min(remaining, threading.TIMEOUT_MAX)):
                if monotonic() < deadline:
                    break
                lock.release()
            yield _STREAM_PAUSED
        else:
            lock.acquire()
        scope.callback(lock.release)

        events = self._execute_stream_events(operation, lock)
        try:
            yield from events
        finally:
            _close_iterator(events)

    def _execute_stream_events(
        self, operation: Any, send_lock: threading.Lock
    ) -> Generator[StreamEvent | _StreamPause, None, None]:
        prepared = run_pipeline(self._send_pipeline, self._build_send_prep_context(operation))
        translator = _StreamEventTranslator(self, operation)
        stream = self._stream_provider_events(prepared.request)
        try:
            for event in stream:
                if event is _STREAM_PAUSED:
                    yield event
                elif isinstance(event, ConversationBound):
                    publish_change, emit_created = self._apply_conversation_bound(
                        operation, event, send_lock
                    )
                    if publish_change:
                        _publish_collection_change(
                            self,
                            "chats",
                            "create",
                            operation.chat,
                            operation_id=getattr(operation, "operation_id", None),
                        )
                    if emit_created:
                        self._emit_safe(
                            "chat.created",
                            operation_id=getattr(operation, "operation_id", None),
                            resource_id=event.conversation_id,
                            payload={"title": operation.chat.title, "local_id": operation.chat.id},
                        )
                else:
                    yield from translator.feed(event)
            yield from translator.finish()
        except (WebAIProviderError, ValueError):
            raise
        except Exception as exc:
            raise WebAIProviderError("Provider request failed") from exc
        finally:
            _close_iterator(stream)

    def _prepare_session(self) -> None:
        fingerprint = self._account_fingerprint()
        cached = self._cached_verified_catalog(fingerprint)
        if cached is not None:
            self._prime_models(cached)
            return
        client = self._ensure_native_client(opened=True)
        catalog = self._load_catalog()
        self._store_verified_catalog(fingerprint, catalog)
        with contextlib.suppress(Exception):
            self._apply_native_audio_limits(self._native.provider_name, client.audio_limits())

    def _close_session(self) -> None:
        self._native.close()

    def _authenticate(self) -> SessionStatus:
        client = self._ensure_native_client(opened=True)
        call_native(client.account_verify)
        return self._native.session_status()

    def _session_status(self) -> SessionStatus:
        return self._native.session_status()

    def _forget_session(self) -> SessionStatus:
        self._close_session()
        self._native.delete_saved_session()
        return self._native.session_status()

    def _load_catalog(self, *, force: bool = False) -> ModelCatalog:
        client = self._ensure_native_client(opened=True)
        return parse_models_catalog(
            self._native.provider_name, call_native(client.models_list, force_refresh=force)
        )

    def _stream_provider_events(self, request: ProviderRequest) -> Iterator[ProviderStreamEvent]:
        client = self._ensure_native_client(opened=True)
        yield from self._native.stream_events(client, request)

    def _conversation_attachment_count(self, conversation_id: str) -> int | None:
        conv = self._get_chat_data(conversation_id)
        return sum(len(msg.attachments) for msg in conv.messages)

    def _upload_file(self, path: Any) -> dict[str, Any]:
        return self._native.upload_file_descriptor(path)

    def _resolve_download(
        self,
        url: str,
        conversation_id: str | None = None,
        message_id: str | None = None,
    ) -> Any | None:
        del message_id
        client = self._ensure_native_client(opened=True)
        data, _mime = call_native(client.chats_download_resource, conversation_id or "", url)
        return bytes(data)

    def _project_options(self, project_id: str | None = None) -> ProjectOptions:
        del project_id
        client = self._ensure_native_client(opened=True)
        return parse_project_options(call_native(client.projects_options))

    def _patch_project(
        self,
        project_id: str,
        *,
        name: str | None = None,
        instructions: str | None = None,
        current: ProjectData | None = None,
    ) -> ProjectData:
        del current
        client = self._ensure_native_client(opened=True)
        raw = call_native(
            client.projects_update,
            project_id,
            name=name or "",
            instructions=instructions or "",
        )
        return parse_project(raw)

    def _add_project_resource(
        self,
        project_id: str,
        kind: str,
        *,
        current: ProjectData | None = None,
        **values: Any,
    ) -> ProjectData:
        del current
        client = self._ensure_native_client(opened=True)
        return self._native.upload_project_resource(client, project_id, kind, **values)

    def _remove_project_resource(
        self,
        project_id: str,
        resource_id: str,
        *,
        current: ProjectData | None = None,
    ) -> ProjectData:
        del current
        client = self._ensure_native_client(opened=True)
        call_native(client.projects_attachments_delete, project_id, resource_id)
        return self._get_project_data(project_id)

    def authenticate(self) -> SessionStatus:
        return self._authenticate_session()

    def _account_fingerprint(self) -> str | None:
        from .accounts.account import credential_fingerprint
        from .accounts.credentials import read_session

        try:
            return credential_fingerprint(read_session(self.account.store()))
        except (AccountPaused, OSError, ValueError):
            return None

    def _authenticate_session(self, **options: Any) -> SessionStatus:
        with self._activity(), self.models._lock:
            try:
                return self._authenticate(**options)
            finally:
                self.models._clear()
                self.account._clear_verified_session()

    def session_status(self) -> SessionStatus:
        with self._activity():
            return self._session_status()

    def forget_session(self) -> SessionStatus:
        with self._activity(), self.models._lock:
            try:
                return self._forget_session()
            finally:
                self.models._clear()
                self.account._clear_verified_session()

    def conversation_attachment_count(self, conversation_id: str) -> int | None:
        with self._activity():
            return self._conversation_attachment_count(conversation_id)

    def upload_file(self, path: Any) -> dict[str, Any]:
        with self._activity():
            return self._upload_file(path)

    def project_options(self, project_id: str | None = None) -> ProjectOptions:
        with self._activity():
            return self._project_options(project_id)

    def update_project(self, project: ProjectData) -> ProjectData:
        with self._activity():
            updated = self._patch_project_data(
                project.id,
                name=project.name,
                instructions=project.instructions or "",
            )
        _publish_collection_change(self, "projects", "update", updated)
        return updated

    def _list_chats_data(self, *, cursor: str | None = None, limit: int = 50) -> Any:
        client = self._ensure_native_client(opened=True)
        return parse_chats_page(
            call_native(client.chats_list_page, cursor=cursor or "", limit=limit)
        )

    def _get_chat_data(self, conversation_id: str) -> Conversation:
        client = self._ensure_native_client(opened=True)
        return parse_conversation(call_native(client.chats_get, conversation_id), conversation_id)

    def _get_chat_metadata(self, conversation_id: str) -> Conversation:
        return self._get_chat_data(conversation_id)

    def _rename_chat_data(self, conversation_id: str, title: str) -> None:
        client = self._ensure_native_client(opened=True)
        call_native(client.chats_rename, conversation_id, title)

    def _delete_chat_data(self, conversation_id: str) -> None:
        client = self._ensure_native_client(opened=True)
        call_native(client.chats_delete, conversation_id)

    def _branch_chat_data(self, conversation_id: str, message_id: str) -> Conversation:
        client = self._ensure_native_client(opened=True)
        return parse_conversation(
            call_native(client.chats_branch, conversation_id, message_id), conversation_id
        )

    def _move_chat_data(
        self, conversation_id: str, project_id: str | None, *, source_project_id: str | None
    ) -> None:
        del source_project_id
        client = self._ensure_native_client(opened=True)
        call_native(client.chats_move_to_project, conversation_id, project_id or "")

    def _list_projects_data(self, *, cursor: str | None = None) -> Any:
        client = self._ensure_native_client(opened=True)
        return parse_projects_page(call_native(client.projects_list_page, cursor=cursor or ""))

    def _get_project_data(self, project_id: str) -> ProjectData:
        client = self._ensure_native_client(opened=True)
        return parse_project(call_native(client.projects_get, project_id))

    def _list_project_chats_data(
        self, project_id: str, *, cursor: str | None = None, limit: int | None = None
    ) -> Any:
        client = self._ensure_native_client(opened=True)
        return parse_chats_page(
            call_native(
                client.projects_list_chats, project_id, limit=limit or 50, cursor=cursor or ""
            )
        )

    def _create_project_data(
        self, name: str, instructions: str = "", **options: Any
    ) -> ProjectData:
        client = self._ensure_native_client(opened=True)
        return parse_project(
            call_native(
                client.projects_create,
                name,
                instructions=instructions,
                memory_share=bool(options.get("memory_share", True)),
            )
        )

    def _patch_project_data(
        self,
        project_id: str,
        *,
        name: str | None = None,
        instructions: str | None = None,
        current: ProjectData | None = None,
    ) -> ProjectData:
        with self._project_lock(project_id):
            return self._patch_project(
                project_id, name=name, instructions=instructions, current=current
            )

    def _delete_project_data(self, project_id: str) -> None:
        client = self._ensure_native_client(opened=True)
        call_native(client.projects_delete, project_id)

    def _resolve_download_data(
        self,
        url: str,
        conversation_id: str | None = None,
        message_id: str | None = None,
    ) -> Any | None:
        with self._activity():
            return self._resolve_download(
                url, conversation_id=conversation_id, message_id=message_id
            )

    def _start_research(
        self, chat: Any, response: Response, state: Any, *, timeout: float | None = None
    ) -> Response:
        del timeout
        client = self._ensure_native_client(opened=True)
        sid, cid = resolve_research_ids(chat, state)
        raw = call_native(client.research_approve, sid, chat_id=cid)
        return response_from_research_json(self, chat, response, state, raw)

    def _pause_research(self, chat: Any, response: Response, state: Any) -> Response:
        del chat, response, state
        raise FeatureUnavailable(Capability.DEEP_RESEARCH, "not_implemented")

    def _cancel_research(self, chat: Any, response: Response, state: Any) -> Response:
        client = self._ensure_native_client(opened=True)
        sid, _ = resolve_research_ids(chat, state)
        call_native(client.research_cancel, sid)
        return with_research_status(chat, response, state, ResearchStatus.CANCELLED)

    def _wait_research(
        self, chat: Any, response: Response, state: Any, *, timeout: float | None = None
    ) -> Response:
        client = self._ensure_native_client(opened=True)
        return sync_wait_research(self, client, chat, response, state, timeout)

    def ask(
        self,
        prompt: str,
        *,
        model: Models | EffortRef | ModelRef | ModelSelection | str | None = None,
        attachments: Any = None,
        tool: Any = None,
        tool_timeout: float | None = None,
    ) -> Response:
        self._validate_tool(tool, tool_timeout=tool_timeout)
        opened_here = False
        try:
            with self._activity():
                opened_here = self._open_session(reuse_open=True)
                chat = self.chats.create()
                return chat.responses.create(
                    prompt,
                    model=model,
                    attachments=attachments,
                    tool=tool,
                    tool_timeout=tool_timeout,
                ).start()
        finally:
            if opened_here:
                self.close()

    def __enter__(self: _ProviderT) -> _ProviderT:
        return self.open()

    def __exit__(self, exc_type: Any, exc_val: Any, exc_tb: Any) -> None:
        self.close()
