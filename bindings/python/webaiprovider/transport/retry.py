import math
import time
from datetime import timezone
from email.utils import parsedate_to_datetime
from typing import Any

from .._native_bridge import _core


def parse_retry_after(value: Any, *, now: float | None = None) -> float | None:
    if value is None:
        return None
    if isinstance(value, (int, float)):
        try:
            seconds = float(value)
        except OverflowError:
            return None
        return seconds if math.isfinite(seconds) and seconds >= 0 else None
    if not isinstance(value, str):
        return None
    if _core is not None and (
        now is None
        or (
            isinstance(now, (int, float))
            and not isinstance(now, bool)
            and math.isfinite(now)
            and float(now).is_integer()
            and now >= 0
        )
    ):
        now_sec = -1 if now is None else int(now)
        delay_ms = _core.parse_retry_after_ms(value, now_sec)
        if delay_ms is not None:
            return delay_ms / 1000.0
        return None
    stripped = value.strip()
    if not stripped:
        return None
    try:
        seconds = float(stripped)
        if math.isfinite(seconds) and seconds >= 0:
            return seconds
        return None
    except (ValueError, OverflowError):
        pass
    try:
        retry_at = parsedate_to_datetime(stripped)
        if retry_at.tzinfo is None:
            retry_at = retry_at.replace(tzinfo=timezone.utc)
        current_time = time.time() if now is None else now
        delay = retry_at.timestamp() - current_time
        if math.isfinite(delay) and delay >= 0:
            return delay
        return 0.0 if math.isfinite(delay) else None
    except (TypeError, ValueError, OverflowError, OSError):
        return None
