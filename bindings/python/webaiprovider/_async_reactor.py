"""CPython asyncio bridge over the C99 A2 ``_core.Reactor`` and ``_core.Operation`` ABI.

This module MUST only be imported lazily from asynchronous code paths so that
sync ``WebAIProvider`` usage never pulls in ``asyncio``.
"""

from __future__ import annotations

import asyncio
import contextlib
import json
import sys
import threading
from collections.abc import AsyncIterator, Callable
from typing import Any
from weakref import WeakKeyDictionary

from ._native import (
    _attachment_dicts,
    _record_native_timing,
    _StreamTranslatorState,
    _to_action_code,
    _to_tool_code,
    require_core,
)
from ._native_bridge import _core, default_runtime, translate_core_error
from .resources.message.protocol import ProviderRequest, ProviderStreamEvent

_LOOP_REACTORS: WeakKeyDictionary[asyncio.AbstractEventLoop, AsyncioReactor] = WeakKeyDictionary()


class AsyncioReactor:
    """Adapter binding a C99 ``wp_reactor_t`` onto an ``asyncio`` event loop."""

    def __init__(self, loop: asyncio.AbstractEventLoop) -> None:
        core = require_core()
        self.loop = loop
        self._loop_thread_id = threading.get_ident()
        self._watched: dict[int, int] = {}
        self._timer_handle: asyncio.TimerHandle | None = None
        self._wakeup_scheduled = False
        self._closed = False
        self._poll_read = int(core.WP_POLL_READ)
        self._poll_write = int(core.WP_POLL_WRITE)
        self._poll_none = int(core.WP_POLL_NONE)

        rt = default_runtime()
        # Windows ProactorEventLoop inherits BaseEventLoop.add_reader/add_writer stubs
        # that raise NotImplementedError, so only use an external fd reactor on POSIX
        # loops with real reader/writer registration.
        can_watch_fds = (
            sys.platform != "win32"
            and callable(getattr(loop, "add_reader", None))
            and callable(getattr(loop, "add_writer", None))
            and getattr(type(loop), "add_reader", None) is not asyncio.BaseEventLoop.add_reader
            and getattr(type(loop), "add_writer", None) is not asyncio.BaseEventLoop.add_writer
        )
        if can_watch_fds:
            self.is_shared = False
            self.raw = core.Reactor.create_external(
                rt,
                self._watch_socket,
                self._set_timer,
                self._wakeup,
            )
        else:
            self.is_shared = True
            self.raw = core.Reactor.create_shared(rt)

    @property
    def closed(self) -> bool:
        return self._closed

    def _watch_socket(self, sock_fd: int, mask: int) -> None:
        fd = int(sock_fd)
        new_mask = int(mask)
        prev_mask = self._watched.get(fd, self._poll_none)

        if self._closed or new_mask == self._poll_none:
            if prev_mask & self._poll_read:
                with contextlib.suppress(Exception):
                    self.loop.remove_reader(fd)
            if prev_mask & self._poll_write:
                with contextlib.suppress(Exception):
                    self.loop.remove_writer(fd)
            self._watched.pop(fd, None)
            return

        want_read = bool(new_mask & self._poll_read)
        had_read = bool(prev_mask & self._poll_read)
        if want_read and not had_read:
            self.loop.add_reader(fd, self._on_socket, fd, self._poll_read)
        elif not want_read and had_read:
            with contextlib.suppress(Exception):
                self.loop.remove_reader(fd)

        want_write = bool(new_mask & self._poll_write)
        had_write = bool(prev_mask & self._poll_write)
        if want_write and not had_write:
            self.loop.add_writer(fd, self._on_socket, fd, self._poll_write)
        elif not want_write and had_write:
            with contextlib.suppress(Exception):
                self.loop.remove_writer(fd)

        self._watched[fd] = new_mask

    def _set_timer(self, timeout_ms: int) -> None:
        if self._timer_handle is not None:
            self._timer_handle.cancel()
            self._timer_handle = None
        if self._closed or timeout_ms < 0:
            return
        delay = max(0.0, float(timeout_ms) / 1000.0)
        self._timer_handle = self.loop.call_later(delay, self._on_timer)

    def _wakeup(self) -> None:
        if self._closed or self._wakeup_scheduled:
            return
        self._wakeup_scheduled = True
        with contextlib.suppress(RuntimeError):
            self.loop.call_soon_threadsafe(self._drain_wakeups)

    def _on_socket(self, sock_fd: int, mask: int) -> None:
        if self._closed:
            return
        self.raw.on_socket(sock_fd, mask)

    def _on_timer(self) -> None:
        self._timer_handle = None
        if self._closed:
            return
        self.raw.on_timer()

    def _drain_wakeups(self) -> None:
        self._wakeup_scheduled = False
        if self._closed:
            return
        self.raw.drain_wakeups()

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        if self._timer_handle is not None:
            self._timer_handle.cancel()
            self._timer_handle = None
        if not self.is_shared:
            for fd, mask in list(self._watched.items()):
                if mask & self._poll_read:
                    with contextlib.suppress(Exception):
                        self.loop.remove_reader(fd)
                if mask & self._poll_write:
                    with contextlib.suppress(Exception):
                        self.loop.remove_writer(fd)
        self._watched.clear()
        with contextlib.suppress(Exception):
            self.raw.close()

    def _needs_threadsafe(self) -> bool:
        return self.is_shared or threading.get_ident() != self._loop_thread_id

    async def call_status(self, fn: Callable[..., Any], *args: Any, **kwargs: Any) -> None:
        fut: asyncio.Future[None] = self.loop.create_future()

        def finish(err: Any) -> None:
            if fut.done():
                return
            if err is not None:
                fut.set_exception(translate_core_error(err))
            else:
                fut.set_result(None)

        def on_done(err: Any) -> None:
            if self._needs_threadsafe():
                with contextlib.suppress(RuntimeError):
                    self.loop.call_soon_threadsafe(finish, err)
            else:
                finish(err)

        try:
            fn(*args, on_done=on_done, reactor=self.raw, **kwargs)
        except Exception as exc:
            if _core is not None and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise
        await fut

    async def call_value(self, fn: Callable[..., Any], *args: Any, **kwargs: Any) -> Any:
        fut: asyncio.Future[Any] = self.loop.create_future()

        def finish(val: Any, err: Any) -> None:
            if fut.done():
                return
            if err is not None:
                fut.set_exception(translate_core_error(err))
            else:
                fut.set_result(val)

        def on_done(val: Any, err: Any) -> None:
            if self._needs_threadsafe():
                with contextlib.suppress(RuntimeError):
                    self.loop.call_soon_threadsafe(finish, val, err)
            else:
                finish(val, err)

        try:
            fn(*args, on_done=on_done, reactor=self.raw, **kwargs)
        except Exception as exc:
            if _core is not None and isinstance(exc, _core.CoreError):
                raise translate_core_error(exc) from None
            raise
        return await fut


def get_asyncio_reactor(loop: asyncio.AbstractEventLoop | None = None) -> AsyncioReactor:
    """Return the cached ``AsyncioReactor`` for the given (or running) event loop."""
    target = loop if loop is not None else asyncio.get_running_loop()
    existing = _LOOP_REACTORS.get(target)
    if existing is not None and not existing.closed and not existing.loop.is_closed():
        return existing
    created = AsyncioReactor(target)
    _LOOP_REACTORS[target] = created
    return created


async def stream_operation_async(
    client: Any,
    reactor: AsyncioReactor,
    request: ProviderRequest,
) -> AsyncIterator[ProviderStreamEvent]:
    """Stream a send request over ``_core.Operation`` bound to ``reactor`` (zero OS threads)."""
    core = require_core()
    cancel_token = core.CancelToken()
    op = core.Operation(
        client,
        request.prompt,
        chat_id=request.conversation_id or "",
        model=request.model or "",
        effort=request.effort or "",
        tool=_to_tool_code(request.tool),
        tool_timeout_ms=int((request.tool_timeout or 0) * 1000),
        temporary=bool(request.temporary),
        cancel_token=cancel_token,
        action=_to_action_code(request.action),
        target_message_id=request.message_id or "",
        project_id=request.project_id or "",
        attachments=_attachment_dicts(request.attachments),
    )
    translator = _StreamTranslatorState()
    obs_id = op.register_observer()
    wake = asyncio.Event()
    loop = reactor.loop
    loop_thread_id = threading.get_ident()

    def notify(_state: int, _latest_seq: int) -> None:
        if reactor.is_shared or threading.get_ident() != loop_thread_id:
            with contextlib.suppress(RuntimeError):
                loop.call_soon_threadsafe(wake.set)
        else:
            wake.set()

    notify_id = op.subscribe_notify(notify)
    seq = 0
    try:
        try:
            op.start(reactor.raw)
        except Exception as exc:
            if isinstance(exc, core.CoreError):
                raise translate_core_error(exc) from None
            raise

        while True:
            raw_json, next_seq, eof = op.poll_events(from_seq=seq, max_events=64)
            events = json.loads(raw_json) if raw_json else []
            if events:
                for ev in events:
                    for mapped in translator.convert(ev):
                        yield mapped
                if next_seq > seq:
                    seq = int(next_seq)
                    with contextlib.suppress(Exception):
                        op.ack_events(obs_id, seq)
                if eof:
                    break
                continue
            if eof or op.is_done():
                break
            wake.clear()
            raw_json, next_seq, eof = op.poll_events(from_seq=seq, max_events=64)
            events = json.loads(raw_json) if raw_json else []
            if events:
                for ev in events:
                    for mapped in translator.convert(ev):
                        yield mapped
                if next_seq > seq:
                    seq = int(next_seq)
                    with contextlib.suppress(Exception):
                        op.ack_events(obs_id, seq)
                if eof:
                    break
                continue
            if eof or op.is_done():
                break
            await wake.wait()

        with contextlib.suppress(Exception):
            _record_native_timing(op.timing())
        try:
            op.error()
        except Exception as exc:
            if isinstance(exc, core.CoreError):
                raise translate_core_error(exc) from None
            raise
    finally:
        cancel_token.cancel()
        with contextlib.suppress(Exception):
            op.cancel()
        with contextlib.suppress(Exception):
            op.unsubscribe_notify(notify_id)
        with contextlib.suppress(Exception):
            op.unregister_observer(obs_id)
        with contextlib.suppress(Exception):
            op.close()
