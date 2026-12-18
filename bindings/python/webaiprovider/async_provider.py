from __future__ import annotations

import asyncio
import contextlib
import contextvars
import logging
from collections.abc import AsyncGenerator, AsyncIterator
from typing import TYPE_CHECKING, Any, TypeVar, cast
from weakref import WeakValueDictionary

from flowevent import AsyncEventBus, ErrorPolicy, EventEnvelope

from ._native import (
    _NativeClient,
    async_wait_research,
    call_native,
    parse_chats_page,
    parse_conversation,
    parse_models_catalog,
    parse_project,
    parse_project_options,
    parse_projects_page,
    resolve_research_ids,
    response_from_research_json,
)
from .accounts.status import SessionStatus
from .base import (
    _OPENING_PROVIDERS,
    BaseWebAIProvider,
    Capability,
    WebAIProviderType,
    _construct_provider,
)
from .collections import _async_publish_collection_change
from .core.async_hooks import AsyncOperationHooks
from .core.state import (
    _LIFECYCLE_TERMINAL_STATES,
    _LIFECYCLE_TRANSITIONS,
    LifecycleState,
    StateMachine,
)
from .errors import AccountPaused, FeatureUnavailable, WebAIProviderError
from .resources.audio.collections import AsyncAudioCollection
from .resources.chat.chat import AsyncChat
from .resources.chat.collections import AsyncChatsCollection
from .resources.chat.types import Conversation
from .resources.message.attachment import Attachment
from .resources.message.message import AsyncMessage
from .resources.message.protocol import ConversationBound
from .resources.message.request import async_build_message_request_pipeline, async_run_pipeline
from .resources.model.collections import AsyncModelsCollection
from .resources.model.model import EffortRef, ModelCatalog, ModelRef, ModelSelection
from .resources.model.types import Models, _model_refs_from_catalog
from .resources.project.collections import AsyncProjectsCollection
from .resources.project.project import AsyncProject
from .resources.project.types import ProjectData, ProjectOptions
from .resources.response.artifact import Artifact
from .resources.response.operation import StreamEvent, _async_close_iterator, _StreamEventTranslator
from .resources.response.research import ResearchStatus, with_research_status
from .resources.response.response import Response
from .resources.response.source import Source

if TYPE_CHECKING:
    from typing_extensions import TypeVar as DefaultTypeVar

    from .accounts.account import WebAIAccount
    from .resources.message.protocol import ProviderRequest, ProviderStreamEvent
    from .resources.response.operation import AsyncMessageOperation


if TYPE_CHECKING:
    _ChatsT = DefaultTypeVar(
        "_ChatsT",
        bound=AsyncChatsCollection[Any],
        covariant=True,
        default=AsyncChatsCollection[AsyncChat],
    )
    _ProjectsT = DefaultTypeVar(
        "_ProjectsT",
        bound=AsyncProjectsCollection[Any],
        covariant=True,
        default=AsyncProjectsCollection[AsyncProject],
    )
else:
    _ChatsT = TypeVar("_ChatsT", covariant=True)
    _ProjectsT = TypeVar("_ProjectsT", covariant=True)


_ProviderT = TypeVar("_ProviderT", bound="AsyncWebAIProvider[Any, Any]")


_CLOSING_PROVIDER: contextvars.ContextVar[int | None] = contextvars.ContextVar(
    "webai_closing_provider", default=None
)
_log = logging.getLogger(__name__)


class AsyncWebAIProvider(BaseWebAIProvider[_ChatsT, _ProjectsT, AsyncModelsCollection]):
    """Native asynchronous provider session owning its lifecycle, locks, hooks, and events."""

    def __new__(cls: type[_ProviderT], *args: Any, **options: Any) -> _ProviderT:
        return _construct_provider(cls, AsyncWebAIProvider, args, options, asynchronous=True)

    _chat_page_size = 50
    _chat_initial_page_floor = 1
    _chat_followup_page_size: int | None = None
    _message_type = AsyncMessage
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
        self.events: AsyncEventBus[EventEnvelope[str]] = AsyncEventBus(
            error_policy=ErrorPolicy.ISOLATE
        )
        self._event_sequence = 0
        self.hooks: AsyncOperationHooks = AsyncOperationHooks()
        self.lifecycle = StateMachine(
            initial=LifecycleState.CREATED,
            transitions=_LIFECYCLE_TRANSITIONS,
            terminal=_LIFECYCLE_TERMINAL_STATES,
        )
        self._opened = False
        self._lifecycle_condition = asyncio.Condition()
        self._close_task: asyncio.Task[None] | None = None
        self._active_operations = 0
        self._locks: WeakValueDictionary[tuple[str, str], asyncio.Lock] = WeakValueDictionary()
        self._chats = self._make_chats()
        self._projects = self._make_projects()
        self._audio = self._make_audio()
        self.models = AsyncModelsCollection(self._load_models, provider=self)
        self._send_pipeline = async_build_message_request_pipeline(
            provider_id=self.id,
            account_id=self.account_id,
            model_resolver=self.models.resolve,
        )

    def _make_chats(self) -> _ChatsT:
        return cast("_ChatsT", AsyncChatsCollection(self, AsyncChat))

    def _make_projects(self) -> _ProjectsT:
        return cast("_ProjectsT", AsyncProjectsCollection(self, AsyncProject))

    def _make_audio(self) -> AsyncAudioCollection:
        return AsyncAudioCollection(self)

    @property
    def audio(self) -> AsyncAudioCollection:
        return cast("AsyncAudioCollection", self._audio)

    def _ensure_native_client(self, *, opened: bool = False) -> Any:
        return self._native.ensure_client(opened=opened)

    async def _ensure_native_client_async(self, *, opened: bool = False) -> tuple[Any, Any]:
        if (
            type(self)._ensure_native_client is not AsyncWebAIProvider._ensure_native_client
            or "_ensure_native_client" in self.__dict__
        ):
            client = await asyncio.to_thread(self._ensure_native_client, opened=opened)
            return client, None
        return await self._native.ensure_client_async(opened=opened)

    @staticmethod
    async def _call_async_value(
        reactor: Any,
        async_fn: Any,
        sync_fn: Any,
        *args: Any,
        **kwargs: Any,
    ) -> Any:
        if reactor is not None:
            return await reactor.call_value(async_fn, *args, **kwargs)
        return await asyncio.to_thread(call_native, sync_fn, *args, **kwargs)

    @staticmethod
    async def _call_async_status(
        reactor: Any,
        async_fn: Any,
        sync_fn: Any,
        *args: Any,
        **kwargs: Any,
    ) -> None:
        if reactor is not None:
            await reactor.call_status(async_fn, *args, **kwargs)
            return
        await asyncio.to_thread(call_native, sync_fn, *args, **kwargs)

    def _lock(self, kind: str, remote_id: str) -> asyncio.Lock:
        key = (kind, remote_id)
        lock = self._locks.get(key)
        if lock is None:
            lock = asyncio.Lock()
            self._locks[key] = lock
        return lock

    def _send_lock(self, conversation_id: str) -> asyncio.Lock:
        return self._lock("chat", conversation_id)

    def _bind_send_lock(self, conversation_id: str, lock: asyncio.Lock) -> None:
        self._locks["chat", conversation_id] = lock

    def _project_lock(self, project_id: str) -> asyncio.Lock:
        return self._lock("project", project_id)

    @contextlib.asynccontextmanager
    async def _activity(self, *, send_lock_id: int | None = None):
        if send_lock_id is not None and self._has_active_operation(send_lock_id=send_lock_id):
            raise WebAIProviderError(
                "A send hook cannot await another send in the same conversation"
            )
        nested = self._has_active_operation()
        with self._operation_marker(send_lock_id=send_lock_id):
            await self._begin_activity(nested=nested)
            try:
                yield
            except AccountPaused:
                self.account._clear_verified_session()
                raise
            finally:
                await self._end_activity()

    async def _begin_activity(self, *, nested: bool = False) -> None:
        async with self._lifecycle_condition:
            if self.lifecycle_state == LifecycleState.OPENING:
                await self._wait_for_opening()
            if self.lifecycle_state == LifecycleState.CLOSE_FAILED:
                raise WebAIProviderError("Provider cleanup failed; call close() again")
            if self.closed or (self.closing and not nested):
                raise WebAIProviderError("Provider is closing or is closed")
            self._active_operations += 1

    async def _end_activity(self) -> None:
        async with self._lifecycle_condition:
            self._active_operations -= 1
            self._lifecycle_condition.notify_all()

    async def _emit(
        self,
        name: str,
        *,
        operation_id: str | None = None,
        resource_id: str | None = None,
        payload: object | None = None,
    ) -> None:
        """Publish an observer event to async subscribers."""
        self._event_sequence += 1
        if not self.events.subscriber_count:
            return
        await self.events.publish(
            self._next_event_envelope(
                self._event_sequence,
                name,
                operation_id=operation_id,
                resource_id=resource_id,
                payload=payload,
            )
        )

    async def _emit_safe(
        self,
        name: str,
        *,
        operation_id: str | None = None,
        resource_id: str | None = None,
        payload: object | None = None,
    ) -> None:
        """Publish an observer event without letting a dispatch failure affect the caller."""
        try:
            await self._emit(
                name, operation_id=operation_id, resource_id=resource_id, payload=payload
            )
        except Exception as error:
            _log.warning("Event dispatch failed: event=%s error=%s", name, type(error).__name__)

    async def _load_models(self, refresh: bool = False) -> list[ModelRef]:
        async with self._activity():
            catalog = await self._load_catalog(force=refresh)
            return _model_refs_from_catalog(self.type.value, catalog)

    async def _wait_for_opening(self) -> None:
        if self.lifecycle_state == LifecycleState.OPENING:
            if id(self) in _OPENING_PROVIDERS.get():
                raise WebAIProviderError(
                    "Cannot perform this operation from a provider opening callback"
                )
            await self._lifecycle_condition.wait_for(
                lambda: self.lifecycle_state != LifecycleState.OPENING
            )

    async def _open_session(self, *, reuse_open: bool = False) -> bool:
        async with self._lifecycle_condition:
            await self._wait_for_opening()
            if not self._begin_open_transition(reuse_open=reuse_open):
                return False

        token = _OPENING_PROVIDERS.set((*_OPENING_PROVIDERS.get(), id(self)))
        try:
            await self._emit_safe("provider.opening")
            await self._prepare_session()
        except BaseException as error:
            try:
                with contextlib.suppress(Exception):
                    await self._close_session_resources()
            finally:
                async with self._lifecycle_condition:
                    self._transition_open_failed()
                    self._lifecycle_condition.notify_all()
            await self._emit_safe(
                "provider.open_failed", payload={"error_type": type(error).__name__}
            )
            raise
        else:
            async with self._lifecycle_condition:
                self._transition_opened()
                self._lifecycle_condition.notify_all()
            await self._emit_safe("provider.opened")
            return True
        finally:
            _OPENING_PROVIDERS.reset(token)

    async def open(self: _ProviderT) -> _ProviderT:
        await self._open_session()
        return self

    async def _close_session_resources(self) -> None:
        self.models._clear()
        await self._close_session()

    async def close(self) -> None:
        if _CLOSING_PROVIDER.get() == id(self):
            raise WebAIProviderError(
                "close() cannot be awaited from a provider closing event callback"
            )
        if self._has_active_operation():
            raise WebAIProviderError("Cannot close a provider from one of its active operations")
        async with self._lifecycle_condition:
            await self._wait_for_opening()
            if self.closed:
                return
            if self._close_task is None:
                if self.lifecycle.can_transition(LifecycleState.CLOSING):
                    self.lifecycle.transition(LifecycleState.CLOSING)
                self._close_task = asyncio.create_task(self._finish_close())
            task = self._close_task

        cancelled = False
        while not task.done():
            try:
                await asyncio.shield(task)
            except asyncio.CancelledError:
                cancelled = True
        task.result()
        if cancelled:
            raise asyncio.CancelledError

    async def _finish_close(self) -> None:
        token = _CLOSING_PROVIDER.set(id(self))
        try:
            await self._emit_safe("provider.closing")
            async with self._lifecycle_condition:
                await self._lifecycle_condition.wait_for(lambda: self._active_operations == 0)
            self._opened = False
            try:
                await self._close_session_resources()
            except BaseException as error:
                self._transition_close_failed()
                await self._emit_safe(
                    "provider.close_failed", payload={"error_type": type(error).__name__}
                )
                raise
            self._transition_closed()
            await self._emit_safe("provider.closed")
            await self.events.close()
        finally:
            _CLOSING_PROVIDER.reset(token)
            self._close_task = None

    async def _prepare_chat(self, chat: Any) -> None:
        lock = self._send_lock(chat.remote_id or chat.id)
        async with self._activity(send_lock_id=id(lock)), lock:
            self._require_provider()
            await self._warm_chat(chat)

    async def _warm_chat(self, chat: Any) -> None:
        """Prepare provider-specific continuation data while the chat is locked."""
        cid = getattr(chat, "remote_id", None) or getattr(chat, "id", "")
        if cid:
            client, reactor = await self._ensure_native_client_async(opened=True)
            with contextlib.suppress(Exception):
                await self._call_async_value(
                    reactor, client.chats_prepare_async, client.chats_prepare, cid
                )

    async def _execute_stream(
        self, operation: AsyncMessageOperation
    ) -> AsyncGenerator[StreamEvent, None]:
        chat = operation.chat
        lock = self._send_lock(chat.remote_id or chat.id)
        # The operation releases this scope after publishing its terminal record.
        scope = operation._send_scope
        await scope.enter_async_context(self._activity(send_lock_id=id(lock)))
        await scope.enter_async_context(lock)
        events = self._execute_stream_events(operation, lock)
        try:
            async for event in events:
                yield event
        finally:
            await _async_close_iterator(events)

    async def _execute_stream_events(
        self, operation: Any, send_lock: asyncio.Lock
    ) -> AsyncGenerator[StreamEvent, None]:
        prepared = await async_run_pipeline(
            self._send_pipeline, self._build_send_prep_context(operation)
        )
        translator = _StreamEventTranslator(self, operation)
        stream = self._stream_provider_events(prepared.request)
        try:
            async for event in stream:
                if isinstance(event, ConversationBound):
                    publish_change, emit_created = self._apply_conversation_bound(
                        operation, event, send_lock
                    )
                    if publish_change:
                        await _async_publish_collection_change(
                            self,
                            "chats",
                            "create",
                            operation.chat,
                            operation_id=getattr(operation, "operation_id", None),
                        )
                    if emit_created:
                        await self._emit_safe(
                            "chat.created",
                            operation_id=getattr(operation, "operation_id", None),
                            resource_id=event.conversation_id,
                            payload={"title": operation.chat.title, "local_id": operation.chat.id},
                        )
                else:
                    for item in translator.feed(event):
                        yield item
            for item in translator.finish():
                yield item
        except (WebAIProviderError, ValueError):
            raise
        except Exception as exc:
            raise WebAIProviderError("Provider request failed") from exc
        finally:
            await _async_close_iterator(stream)

    async def _prepare_session(self) -> None:
        fingerprint = await self._account_fingerprint()
        cached = self._cached_verified_catalog(fingerprint)
        if cached is not None:
            self._prime_models(cached)
            return
        client, _reactor = await self._ensure_native_client_async(opened=True)
        catalog = await self._load_catalog()
        self._store_verified_catalog(fingerprint, catalog)
        with contextlib.suppress(Exception):
            raw_limits = client.audio_limits()
            self._apply_native_audio_limits(self._native.provider_name, raw_limits)

    async def _close_session(self) -> None:
        await self._native.close_async()

    async def _authenticate(self) -> SessionStatus:
        client, reactor = await self._ensure_native_client_async(opened=True)
        await self._call_async_value(reactor, client.account_verify_async, client.account_verify)
        return self._native.session_status()

    def _session_status(self) -> SessionStatus:
        return self._native.session_status()

    async def _forget_session(self) -> SessionStatus:
        await self._close_session()
        await asyncio.to_thread(self._native.delete_saved_session)
        return self._native.session_status()

    async def _load_catalog(self, *, force: bool = False) -> ModelCatalog:
        client, reactor = await self._ensure_native_client_async(opened=True)
        raw = await self._call_async_value(
            reactor, client.models_list_async, client.models_list, force_refresh=force
        )
        return parse_models_catalog(self._native.provider_name, raw)

    def _stream_provider_events(
        self, request: ProviderRequest
    ) -> AsyncIterator[ProviderStreamEvent]:
        return self._native.stream_events_async(self._ensure_native_client_async, request)

    async def _conversation_attachment_count(self, conversation_id: str) -> int | None:
        conv = await self._get_chat_data(conversation_id)
        return sum(len(msg.attachments) for msg in conv.messages)

    async def _upload_file(self, path: Any) -> dict[str, Any]:
        return self._native.upload_file_descriptor(path)

    async def _resolve_download(
        self,
        url: str,
        conversation_id: str | None = None,
        message_id: str | None = None,
    ) -> Any | None:
        del message_id
        client, reactor = await self._ensure_native_client_async(opened=True)
        data, _mime = await self._call_async_value(
            reactor,
            client.chats_download_resource_async,
            client.chats_download_resource,
            conversation_id or "",
            url,
        )
        return bytes(data)

    async def _project_options(self, project_id: str | None = None) -> ProjectOptions:
        del project_id
        client, reactor = await self._ensure_native_client_async(opened=True)
        raw = await self._call_async_value(
            reactor, client.projects_options_async, client.projects_options
        )
        return parse_project_options(raw)

    async def _patch_project(
        self,
        project_id: str,
        *,
        name: str | None = None,
        instructions: str | None = None,
        current: ProjectData | None = None,
    ) -> ProjectData:
        del current
        client, reactor = await self._ensure_native_client_async(opened=True)
        if reactor is not None:
            raw = await reactor.call_value(
                client.projects_update_async, project_id, name or "", instructions or ""
            )
        else:
            raw = await asyncio.to_thread(
                call_native,
                client.projects_update,
                project_id,
                name=name or "",
                instructions=instructions or "",
            )
        return parse_project(raw)

    async def _add_project_resource(
        self,
        project_id: str,
        kind: str,
        *,
        current: ProjectData | None = None,
        **values: Any,
    ) -> ProjectData:
        del current
        client, reactor = await self._ensure_native_client_async(opened=True)
        if reactor is not None:
            return await self._native.upload_project_resource_async(
                client, reactor, project_id, kind, **values
            )
        return await asyncio.to_thread(
            self._native.upload_project_resource, client, project_id, kind, **values
        )

    async def _remove_project_resource(
        self,
        project_id: str,
        resource_id: str,
        *,
        current: ProjectData | None = None,
    ) -> ProjectData:
        del current
        client, reactor = await self._ensure_native_client_async(opened=True)
        await self._call_async_status(
            reactor,
            client.projects_attachments_delete_async,
            client.projects_attachments_delete,
            project_id,
            resource_id,
        )
        return await self._get_project_data(project_id)

    async def authenticate(self) -> SessionStatus:
        return await self._authenticate_session()

    async def _account_fingerprint(self) -> str | None:
        from .accounts.account import credential_fingerprint
        from .accounts.credentials import async_read_session

        try:
            return credential_fingerprint(await async_read_session(self.account.store()))
        except (AccountPaused, OSError, ValueError):
            return None

    async def _authenticate_session(self, **options: Any) -> SessionStatus:
        async with self._activity(), self.models._lock:
            try:
                return await self._authenticate(**options)
            finally:
                self.models._clear()
                self.account._clear_verified_session()

    async def session_status(self) -> SessionStatus:
        async with self._activity():
            return self._session_status()

    async def forget_session(self) -> SessionStatus:
        async with self._activity(), self.models._lock:
            try:
                return await self._forget_session()
            finally:
                self.models._clear()
                self.account._clear_verified_session()

    async def conversation_attachment_count(self, conversation_id: str) -> int | None:
        async with self._activity():
            return await self._conversation_attachment_count(conversation_id)

    async def upload_file(self, path: Any) -> dict[str, Any]:
        async with self._activity():
            return await self._upload_file(path)

    async def project_options(self, project_id: str | None = None) -> ProjectOptions:
        async with self._activity():
            return await self._project_options(project_id)

    async def update_project(self, project: ProjectData) -> ProjectData:
        async with self._activity():
            updated = await self._patch_project_data(
                project.id,
                name=project.name,
                instructions=project.instructions or "",
            )
        await _async_publish_collection_change(self, "projects", "update", updated)
        return updated

    async def _list_chats_data(self, *, cursor: str | None = None, limit: int = 50) -> Any:
        client, reactor = await self._ensure_native_client_async(opened=True)
        raw = await self._call_async_value(
            reactor,
            client.chats_list_page_async,
            client.chats_list_page,
            cursor=cursor or "",
            limit=limit,
        )
        return parse_chats_page(raw)

    async def _get_chat_data(self, conversation_id: str) -> Conversation:
        client, reactor = await self._ensure_native_client_async(opened=True)
        raw = await self._call_async_value(
            reactor, client.chats_get_async, client.chats_get, conversation_id
        )
        return parse_conversation(raw, conversation_id)

    async def _get_chat_metadata(self, conversation_id: str) -> Conversation:
        return await self._get_chat_data(conversation_id)

    async def _rename_chat_data(self, conversation_id: str, title: str) -> None:
        client, reactor = await self._ensure_native_client_async(opened=True)
        await self._call_async_status(
            reactor, client.chats_rename_async, client.chats_rename, conversation_id, title
        )

    async def _delete_chat_data(self, conversation_id: str) -> None:
        client, reactor = await self._ensure_native_client_async(opened=True)
        await self._call_async_status(
            reactor, client.chats_delete_async, client.chats_delete, conversation_id
        )

    async def _branch_chat_data(self, conversation_id: str, message_id: str) -> Conversation:
        client, reactor = await self._ensure_native_client_async(opened=True)
        raw = await self._call_async_value(
            reactor,
            client.chats_branch_async,
            client.chats_branch,
            conversation_id,
            message_id,
        )
        return parse_conversation(raw, conversation_id)

    async def _move_chat_data(
        self, conversation_id: str, project_id: str | None, *, source_project_id: str | None
    ) -> None:
        del source_project_id
        client, reactor = await self._ensure_native_client_async(opened=True)
        await self._call_async_status(
            reactor,
            client.chats_move_to_project_async,
            client.chats_move_to_project,
            conversation_id,
            project_id or "",
        )

    async def _list_projects_data(self, *, cursor: str | None = None) -> Any:
        client, reactor = await self._ensure_native_client_async(opened=True)
        raw = await self._call_async_value(
            reactor,
            client.projects_list_page_async,
            client.projects_list_page,
            cursor=cursor or "",
        )
        return parse_projects_page(raw)

    async def _get_project_data(self, project_id: str) -> ProjectData:
        client, reactor = await self._ensure_native_client_async(opened=True)
        raw = await self._call_async_value(
            reactor, client.projects_get_async, client.projects_get, project_id
        )
        return parse_project(raw)

    async def _list_project_chats_data(
        self, project_id: str, *, cursor: str | None = None, limit: int | None = None
    ) -> Any:
        client, reactor = await self._ensure_native_client_async(opened=True)
        raw = await self._call_async_value(
            reactor,
            client.projects_list_chats_async,
            client.projects_list_chats,
            project_id,
            limit=limit or 50,
            cursor=cursor or "",
        )
        return parse_chats_page(raw)

    async def _create_project_data(
        self, name: str, instructions: str = "", **options: Any
    ) -> ProjectData:
        memory_share = bool(options.get("memory_share", True))
        client, reactor = await self._ensure_native_client_async(opened=True)
        if reactor is not None:
            raw = await reactor.call_value(
                client.projects_create_async,
                name,
                instructions,
                memory_share=memory_share,
            )
        else:
            raw = await asyncio.to_thread(
                call_native,
                client.projects_create,
                name,
                instructions=instructions,
                memory_share=memory_share,
            )
        return parse_project(raw)

    async def _patch_project_data(
        self,
        project_id: str,
        *,
        name: str | None = None,
        instructions: str | None = None,
        current: ProjectData | None = None,
    ) -> ProjectData:
        async with self._project_lock(project_id):
            return await self._patch_project(
                project_id, name=name, instructions=instructions, current=current
            )

    async def _delete_project_data(self, project_id: str) -> None:
        client, reactor = await self._ensure_native_client_async(opened=True)
        await self._call_async_status(
            reactor, client.projects_delete_async, client.projects_delete, project_id
        )

    async def _resolve_download_data(
        self,
        url: str,
        conversation_id: str | None = None,
        message_id: str | None = None,
    ) -> Any | None:
        async with self._activity():
            return await self._resolve_download(
                url, conversation_id=conversation_id, message_id=message_id
            )

    async def _start_research(
        self, chat: Any, response: Response, state: Any, *, timeout: float | None = None
    ) -> Response:
        del timeout
        client, reactor = await self._ensure_native_client_async(opened=True)
        sid, cid = resolve_research_ids(chat, state)
        raw = await self._call_async_value(
            reactor, client.research_approve_async, client.research_approve, sid, chat_id=cid
        )
        return response_from_research_json(self, chat, response, state, raw)

    async def _pause_research(self, chat: Any, response: Response, state: Any) -> Response:
        del chat, response, state
        raise FeatureUnavailable(Capability.DEEP_RESEARCH, "not_implemented")

    async def _cancel_research(self, chat: Any, response: Response, state: Any) -> Response:
        client, reactor = await self._ensure_native_client_async(opened=True)
        sid, _ = resolve_research_ids(chat, state)
        await self._call_async_status(
            reactor, client.research_cancel_async, client.research_cancel, sid
        )
        return with_research_status(chat, response, state, ResearchStatus.CANCELLED)

    async def _wait_research(
        self, chat: Any, response: Response, state: Any, *, timeout: float | None = None
    ) -> Response:
        return await async_wait_research(
            self, self._ensure_native_client_async, chat, response, state, timeout
        )

    async def ask(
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
            async with self._activity():
                opened_here = await self._open_session(reuse_open=True)
                chat = await self.chats.create()
                return await chat.responses.create(
                    prompt,
                    model=model,
                    attachments=attachments,
                    tool=tool,
                    tool_timeout=tool_timeout,
                ).start()
        finally:
            if opened_here:
                await self.close()

    async def __aenter__(self: _ProviderT) -> _ProviderT:
        return await self.open()

    async def __aexit__(self, exc_type: Any, exc_val: Any, exc_tb: Any) -> None:
        await self.close()
