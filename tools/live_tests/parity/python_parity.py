#!/usr/bin/env python3
"""Stage 2 Python full-path parity runner against wp_replay_server (0 remote requests)."""

from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "bindings" / "python"))

from webaiprovider import _core  # noqa: E402


def _dummy_cookie(provider: str) -> dict[str, str]:
    return {
        "chatgpt": {"__Secure-next-auth.session-token": "parity_dummy_cookie"},
        "claude": {"sessionKey": "sk-ant-parity-dummy"},
        "gemini": {"__Secure-1PSID": "parity_dummy_psid"},
        "grok": {"sso": "parity_dummy_sso"},
    }.get(provider, {"__Secure-next-auth.session-token": "parity_dummy_cookie"})


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--origin", required=True)
    parser.add_argument("--provider", default="chatgpt")
    args = parser.parse_args()

    checks: list[dict[str, object]] = []
    passed = 0
    failed = 0

    def rec(name: str, ok: bool, t0: float, note: str = "") -> None:
        nonlocal passed, failed
        ms = int((time.monotonic() - t0) * 1000)
        if ok:
            passed += 1
        else:
            failed += 1
        entry: dict[str, object] = {"name": name, "ok": ok, "ms": ms}
        if note:
            entry["note"] = note
        checks.append(entry)

    rt = _core.Runtime()
    acc = _core.Account(rt, args.provider, _dummy_cookie(args.provider), id="parity", name="parity")
    cli = _core.Client(
        rt, acc, origin_override=args.origin, allow_private_ips=True, verify_tls=False
    )

    t0 = time.monotonic()
    try:
        cli.open()
        rec("client.open", bool(cli.capabilities()), t0)
    except Exception as exc:
        rec("client.open", False, t0, str(exc))
        print(
            json.dumps(
                {
                    "binding": "python",
                    "provider": args.provider,
                    "passed": passed,
                    "failed": failed,
                    "checks": checks,
                }
            )
        )
        return 1

    t1 = time.monotonic()
    try:
        models_raw = cli.models_list(False)
        rec("models.list", len(models_raw) > 2, t1)
    except Exception as exc:
        rec("models.list", False, t1, str(exc))

    t2 = time.monotonic()
    try:
        cli.chats_list_page("", 10)
        rec("chats.list", True, t2)
    except Exception as exc:
        rec("chats.list", False, t2, str(exc))

    t2p = time.monotonic()
    try:
        cli.projects_list_page("", 10)
        rec("projects.list", True, t2p)
    except Exception as exc:
        rec("projects.list", False, t2p, str(exc))

    t2a = time.monotonic()
    try:
        lim = cli.audio_limits()
        rec("audio.limits", len(str(lim)) > 2, t2a)
    except Exception as exc:
        rec("audio.limits", False, t2a, str(exc))

    t2ai = time.monotonic()
    try:
        wav = (ROOT / "fixtures" / "audio" / "sample_en.wav").read_bytes()
        info = str(_core.audio_inspect(wav, "sample_en.wav", 2, 16000, 1))
        ok = "wav" in info.lower()
        rec("audio.inspect", ok, t2ai, "" if ok else info)
    except Exception as exc:
        rec("audio.inspect", False, t2ai, str(exc))

    t2av = time.monotonic()
    try:
        wav = (ROOT / "fixtures" / "audio" / "sample_en.wav").read_bytes()
        vinfo = str(_core.audio_validate(args.provider, wav, "sample_en.wav", 2, 16000, 1))
        ok = "wav" in vinfo.lower()
        rec("audio.validate", ok, t2av, "" if ok else vinfo)
    except Exception as exc:
        rec("audio.validate", False, t2av, str(exc))

    t2s = time.monotonic()
    try:
        chunks: list[str] = []
        done = False

        def _on_ev(ev: dict[str, object]) -> int:
            nonlocal done
            kind = ev.get("kind")
            if kind == 6:  # WP_EVENT_OUTPUT_DELTA
                txt = ev.get("text")
                if isinstance(txt, str) and txt:
                    chunks.append(txt)
            elif kind in (9, 17):  # GENERATION_END / STATUS_TERMINAL
                done = True
            return True

        cli.chats_send_stream(
            chat_id="",
            prompt="parity stream",
            temporary=True,
            on_event=_on_ev,
        )
        ok = done and bool("".join(chunks))
        rec("messages.send_stream", ok, t2s, "" if ok else "empty/incomplete stream")
    except Exception as exc:
        rec("messages.send_stream", False, t2s, str(exc))

    if args.provider == "chatgpt":
        t3 = time.monotonic()
        try:
            raw = cli.projects_attachments_list("proj_fb")
            ok = "file_fb_1" in raw
            rec("projects.att_404_fallback", ok, t3, "" if ok else "missing file_fb_1")
        except Exception as exc:
            rec("projects.att_404_fallback", False, t3, str(exc))

    t4 = time.monotonic()
    try:
        cli.projects_get("fault_404")
        rec("errors.not_found", False, t4, "expected not found error")
    except Exception as exc:
        msg = f"{type(exc).__name__}: {exc}".lower()
        ok = "not found" in msg or "notfound" in msg or "404" in msg
        rec("errors.not_found", ok, t4, "" if ok else msg)

    t5 = time.monotonic()
    try:
        cli.projects_get("fault_501")
        rec("errors.unsupported_501", False, t5, "expected unsupported error")
    except Exception as exc:
        msg = f"{type(exc).__name__}: {exc}".lower()
        ok = "unsupported" in msg or "501" in msg
        rec("errors.unsupported_501", ok, t5, "" if ok else msg)

    cli.close()
    rec("client.close", True, time.monotonic())
    print(
        json.dumps(
            {
                "binding": "python",
                "provider": args.provider,
                "passed": passed,
                "failed": failed,
                "checks": checks,
            }
        )
    )
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
