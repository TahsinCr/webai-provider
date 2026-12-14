"""Shared async and blocking WebSocket streaming session infrastructure for speech modules."""

from __future__ import annotations

import asyncio
import contextlib
import threading
import time
from collections.abc import AsyncIterator, Iterator
from typing import Any

from ...errors import TranscriptionError
from ...transport.audio import (
    AsyncWebSocketHandle,
    SyncWebSocketHandle,
    WSConnectionClosed,
    WSReceiveTimeout,
    open_async_ws,
    open_sync_ws,
)
from .collections import AsyncTranscriptionSession, TranscriptionSession
from .types import TranscriptionEvent, TranscriptionResult


class _BaseWSSessionMixin:
    """Common state and event buffering helpers shared by sync and async WS sessions."""

    _provider_name: str
    _language: str | None
    _duration_seconds: float | None
    _connect_timeout: float
    _finish_timeout: float
    _keepalive_interval: float | None
    _ws_factory: Any
    _history: list[TranscriptionEvent]
    _ended: bool
    _error: BaseException | None
    _metadata: dict[str, Any]

    def _init_common(
        self,
        *,
        provider_name: str,
        language: str | None,
        connect_timeout: float,
        finish_timeout: float,
        keepalive_interval: float | None = None,
        ws_factory: Any = None,
    ) -> None:
        self._provider_name = provider_name
        self._language = language
        self._duration_seconds = None
        self._connect_timeout = connect_timeout
        self._finish_timeout = finish_timeout
        self._keepalive_interval = keepalive_interval
        self._ws_factory = ws_factory
        self._history = []
        self._ended = False
        self._error = None
        self._metadata = {}
        self._max_replay_bytes = 640 * 1024
        self._replay_buffer = bytearray()
        self._replay_enabled = False
        self._redialed = False

    def _build_ws_spec(
        self, *, fallback: bool = False
    ) -> tuple[str, dict[str, str], dict[str, str]]:
        raise NotImplementedError

    def _process_ws_message(self, message: str | bytes) -> tuple[list[TranscriptionEvent], bool]:
        """Process a server frame; return (events, is_terminal)."""
        raise NotImplementedError

    def _current_text(self) -> str:
        raise NotImplementedError

    def _build_result(self) -> TranscriptionResult:
        return TranscriptionResult(
            text=self._current_text(),
            provider=self._provider_name,
            language=self._language,
            duration_seconds=self._duration_seconds,
            events=tuple(self._history),
            metadata=dict(self._metadata),
        )

    def _record_replay_chunk(self, chunk: bytes) -> None:
        if not self._replay_enabled or self._redialed:
            return
        if len(self._replay_buffer) + len(chunk) <= self._max_replay_bytes:
            self._replay_buffer.extend(chunk)
        else:
            self._replay_enabled = False
            self._replay_buffer.clear()

    def _disable_replay(self) -> None:
        self._replay_enabled = False
        self._replay_buffer.clear()

    def _handshake_timed_out(self) -> TranscriptionError:
        return TranscriptionError(
            f"{self._provider_name} audio session handshake timed out",
            provider=self._provider_name,
            code="timeout",
        )


def _remaining_timeout(deadline: float) -> float:
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise WSReceiveTimeout("Handshake deadline exceeded")
    return remaining


class BaseAsyncWSTranscriptionSession(AsyncTranscriptionSession, _BaseWSSessionMixin):
    """Reusable async WebSocket transcription session."""

    def __init__(
        self,
        *,
        provider_name: str,
        language: str | None = None,
        connect_timeout: float = 15.0,
        finish_timeout: float = 8.0,
        keepalive_interval: float | None = None,
        ws_factory: Any = None,
    ) -> None:
        super().__init__()
        self._init_common(
            provider_name=provider_name,
            language=language,
            connect_timeout=connect_timeout,
            finish_timeout=finish_timeout,
            keepalive_interval=keepalive_interval,
            ws_factory=ws_factory,
        )
        self._ctx: Any = None
        self._handle: AsyncWebSocketHandle | None = None
        self._queue: asyncio.Queue[TranscriptionEvent | BaseException | None] = asyncio.Queue()
        self._reader_task: asyncio.Task[None] | None = None
        self._keepalive_task: asyncio.Task[None] | None = None
        self._ended_event = asyncio.Event()
        self._send_lock = asyncio.Lock()

    async def _prepare_auth(self) -> None:
        return

    async def _on_connected(self, handle: AsyncWebSocketHandle) -> None:
        del handle

    async def _send_audio_frame(self, handle: AsyncWebSocketHandle, chunk: bytes) -> None:
        await handle.send_bytes(chunk)

    async def _send_keepalive(self, handle: AsyncWebSocketHandle) -> None:
        del handle

    async def _send_finish(self, handle: AsyncWebSocketHandle) -> None:
        del handle

    def _should_retry_close(self, code: int | None) -> bool:
        del code
        return False

    def _push_event(self, event: TranscriptionEvent) -> None:
        self._history.append(event)
        self._queue.put_nowait(event)

    def _finish_queue(self, error: BaseException | None = None) -> None:
        if error is not None and self._error is None:
            self._error = error
        if not self._ended_event.is_set():
            self._ended_event.set()
            self._queue.put_nowait(self._error if self._error is not None else None)

    async def _dial(self, *, fallback: bool = False) -> AsyncWebSocketHandle:
        url, headers, cookies = self._build_ws_spec(fallback=fallback)
        ctx = open_async_ws(
            url,
            headers=headers,
            cookies=cookies,
            timeout=self._connect_timeout,
            ws_factory=self._ws_factory,
        )
        handle = await ctx.__aenter__()
        self._ctx = ctx
        self._handle = handle
        return handle

    async def _close_transport(self) -> None:
        handle, self._handle = self._handle, None
        ctx, self._ctx = self._ctx, None
        if handle is not None:
            with contextlib.suppress(Exception):
                await handle.close()
        if ctx is not None:
            with contextlib.suppress(Exception):
                await ctx.__aexit__(None, None, None)

    async def _open(self) -> None:
        await self._prepare_auth()
        try:
            handle = await self._dial(fallback=False)
            await self._on_connected(handle)
        except WSReceiveTimeout as error:
            await self._close_transport()
            raise self._handshake_timed_out() from error
        except WSConnectionClosed as closed:
            await self._close_transport()
            if not self._redialed and self._should_retry_close(closed.code):
                self._redialed = True
                self._replay_enabled = False
                handle = await self._dial(fallback=True)
                try:
                    await self._on_connected(handle)
                except WSReceiveTimeout as timeout_err:
                    await self._close_transport()
                    raise self._handshake_timed_out() from timeout_err
            else:
                raise
        except BaseException:
            await self._close_transport()
            raise

        if self._ended:
            self._finish_queue()
            return
        self._reader_task = asyncio.create_task(self._read_loop())
        if self._keepalive_interval is not None and self._keepalive_interval > 0:
            self._keepalive_task = asyncio.create_task(self._keepalive_loop())

    async def _keepalive_loop(self) -> None:
        interval = self._keepalive_interval or 4.0
        try:
            while not self._closed and not self._ended_event.is_set():
                await asyncio.sleep(interval)
                handle = self._handle
                if handle is None or self._closed or self._ended_event.is_set():
                    break
                async with self._send_lock:
                    if self._handle is handle and not self._closed:
                        await self._send_keepalive(handle)
        except asyncio.CancelledError:
            raise
        except Exception:
            return

    async def _read_loop(self) -> None:
        try:
            while True:
                handle = self._handle
                if handle is None:
                    break
                try:
                    message = await handle.recv_message()
                except WSConnectionClosed as closed:
                    if not self._redialed and self._should_retry_close(closed.code):
                        self._redialed = True
                        buffered = bytes(self._replay_buffer)
                        self._disable_replay()
                        async with self._send_lock:
                            await self._close_transport()
                            new_handle = await self._dial(fallback=True)
                            await self._on_connected(new_handle)
                            if buffered:
                                await self._send_audio_frame(new_handle, buffered)
                            if self._finished:
                                await self._send_finish(new_handle)
                        continue
                    self._ended = True
                    self._finish_queue()
                    break

                events, terminal = self._process_ws_message(message)
                for event in events:
                    self._push_event(event)
                if terminal:
                    self._ended = True
                    self._finish_queue()
                    break
        except asyncio.CancelledError:
            self._finish_queue()
            raise
        except BaseException as error:
            self._ended = True
            self._finish_queue(error)

    async def send(self, chunk: bytes) -> None:
        if self._closed or self._finished:
            raise RuntimeError("Transcription session is already closed or finished")
        if self._error is not None:
            raise self._error
        if not chunk:
            return
        data = bytes(chunk)
        async with self._send_lock:
            handle = self._handle
            if handle is None:
                if self._error is not None:
                    raise self._error
                raise RuntimeError("Transcription session is not connected")
            self._record_replay_chunk(data)
            await self._send_audio_frame(handle, data)

    async def finish(self) -> TranscriptionResult:
        if self._closed:
            raise RuntimeError("Transcription session is already closed")
        self._finished = True
        try:
            async with self._send_lock:
                handle = self._handle
                if handle is not None and not self._ended:
                    await self._send_finish(handle)
            if not self._ended_event.is_set() and self._reader_task is not None:
                with contextlib.suppress(TimeoutError):
                    await asyncio.wait_for(self._ended_event.wait(), timeout=self._finish_timeout)
        finally:
            await self._stop_tasks_and_transport()
        if self._error is not None:
            raise self._error
        return self._build_result()

    async def _stop_tasks_and_transport(self) -> None:
        self._closed = True
        for task in (self._keepalive_task, self._reader_task):
            if task is not None and not task.done():
                task.cancel()
                with contextlib.suppress(BaseException):
                    await task
        self._keepalive_task = None
        self._reader_task = None
        await self._close_transport()
        self._finish_queue()

    async def cancel(self) -> None:
        await self._stop_tasks_and_transport()

    async def events(self) -> AsyncIterator[TranscriptionEvent]:
        while True:
            item = await self._queue.get()
            if item is None:
                break
            if isinstance(item, BaseException):
                raise item
            yield item


class BaseSyncWSTranscriptionSession(TranscriptionSession, _BaseWSSessionMixin):
    """Single-thread-safe blocking WebSocket transcription session."""

    def __init__(
        self,
        *,
        provider_name: str,
        language: str | None = None,
        connect_timeout: float = 15.0,
        finish_timeout: float = 8.0,
        keepalive_interval: float | None = None,
        ws_factory: Any = None,
    ) -> None:
        super().__init__()
        self._init_common(
            provider_name=provider_name,
            language=language,
            connect_timeout=connect_timeout,
            finish_timeout=finish_timeout,
            keepalive_interval=keepalive_interval,
            ws_factory=ws_factory,
        )
        self._lock = threading.RLock()
        self._ctx: Any = None
        self._handle: SyncWebSocketHandle | None = None
        self._yield_cursor = 0
        self._last_keepalive = 0.0

    def _prepare_auth(self) -> None:
        return

    def _on_connected(self, handle: SyncWebSocketHandle) -> None:
        del handle

    def _send_audio_frame(self, handle: SyncWebSocketHandle, chunk: bytes) -> None:
        handle.send_bytes(chunk)

    def _send_keepalive(self, handle: SyncWebSocketHandle) -> None:
        del handle

    def _send_finish(self, handle: SyncWebSocketHandle) -> None:
        del handle

    def _should_retry_close(self, code: int | None) -> bool:
        del code
        return False

    def _push_event(self, event: TranscriptionEvent) -> None:
        self._history.append(event)

    def _dial(self, *, fallback: bool = False) -> SyncWebSocketHandle:
        url, headers, cookies = self._build_ws_spec(fallback=fallback)
        ctx = open_sync_ws(
            url,
            headers=headers,
            cookies=cookies,
            timeout=self._connect_timeout,
            ws_factory=self._ws_factory,
        )
        handle = ctx.__enter__()
        self._ctx = ctx
        self._handle = handle
        self._last_keepalive = time.monotonic()
        return handle

    def _close_transport(self) -> None:
        handle, self._handle = self._handle, None
        ctx, self._ctx = self._ctx, None
        if handle is not None:
            with contextlib.suppress(Exception):
                handle.close()
        if ctx is not None:
            with contextlib.suppress(Exception):
                ctx.__exit__(None, None, None)

    def _open(self) -> None:
        with self._lock:
            self._prepare_auth()
            try:
                handle = self._dial(fallback=False)
                self._on_connected(handle)
            except WSReceiveTimeout as error:
                self._close_transport()
                raise self._handshake_timed_out() from error
            except WSConnectionClosed as closed:
                self._close_transport()
                if not self._redialed and self._should_retry_close(closed.code):
                    self._redialed = True
                    self._replay_enabled = False
                    handle = self._dial(fallback=True)
                    try:
                        self._on_connected(handle)
                    except WSReceiveTimeout as timeout_err:
                        self._close_transport()
                        raise self._handshake_timed_out() from timeout_err
                else:
                    raise
            except BaseException:
                self._close_transport()
                raise

    def _drain_frames(self, *, deadline: float | None = None, step_timeout: float = 0.0) -> None:
        while not self._ended and self._handle is not None:
            wait = step_timeout
            if deadline is not None:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    break
                wait = min(step_timeout, remaining) if step_timeout > 0 else remaining
            try:
                message = self._handle.recv_message(timeout=wait)
            except WSReceiveTimeout:
                if deadline is None:
                    break
                continue
            except WSConnectionClosed as closed:
                if not self._redialed and self._should_retry_close(closed.code):
                    self._redialed = True
                    buffered = bytes(self._replay_buffer)
                    self._disable_replay()
                    self._close_transport()
                    new_handle = self._dial(fallback=True)
                    self._on_connected(new_handle)
                    if buffered:
                        self._send_audio_frame(new_handle, buffered)
                    if self._finished:
                        self._send_finish(new_handle)
                    continue
                self._ended = True
                break
            except BaseException as error:
                self._error = error
                self._ended = True
                break

            try:
                events, terminal = self._process_ws_message(message)
            except BaseException as error:
                self._error = error
                self._ended = True
                break
            for event in events:
                self._push_event(event)
            if terminal:
                self._ended = True
                break

    def send(self, chunk: bytes) -> None:
        if self._closed or self._finished:
            raise RuntimeError("Transcription session is already closed or finished")
        if not chunk:
            return
        data = bytes(chunk)
        with self._lock:
            if self._error is not None:
                raise self._error
            if self._handle is None:
                raise RuntimeError("Transcription session is not connected")
            self._record_replay_chunk(data)
            self._send_audio_frame(self._handle, data)
            if (
                self._keepalive_interval is not None
                and self._keepalive_interval > 0
                and (time.monotonic() - self._last_keepalive) >= self._keepalive_interval
            ):
                self._send_keepalive(self._handle)
                self._last_keepalive = time.monotonic()
            self._drain_frames(deadline=None, step_timeout=0.0)
            if self._error is not None:
                raise self._error

    def finish(self) -> TranscriptionResult:
        with self._lock:
            if self._closed:
                raise RuntimeError("Transcription session is already closed")
            self._finished = True
            try:
                if self._handle is not None and not self._ended:
                    self._send_finish(self._handle)
                    deadline = time.monotonic() + self._finish_timeout
                    self._drain_frames(deadline=deadline, step_timeout=0.05)
            finally:
                self._closed = True
                self._close_transport()
            if self._error is not None:
                raise self._error
            return self._build_result()

    def cancel(self) -> None:
        with self._lock:
            self._closed = True
            self._ended = True
            self._close_transport()

    def events(self) -> Iterator[TranscriptionEvent]:
        with self._lock:
            if self._handle is not None and not self._ended and not self._closed:
                self._drain_frames(deadline=None, step_timeout=0.0)
            start = self._yield_cursor
            pending = self._history[start:]
            self._yield_cursor = len(self._history)
        yield from pending
        if self._error is not None:
            raise self._error


__all__ = [
    "BaseAsyncWSTranscriptionSession",
    "BaseSyncWSTranscriptionSession",
    "_remaining_timeout",
]
