"""Run offline tests first, then the opt-in live provider API matrix."""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import threading
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, replace
from pathlib import Path

_PROJECT_ROOT = Path(__file__).resolve().parent.parent
_PYTHON_BINDING_ROOT = _PROJECT_ROOT / "bindings" / "python"
_TOOLS_ROOT = _PROJECT_ROOT / "tools"
for _path in (_PYTHON_BINDING_ROOT, _TOOLS_ROOT):
    if _path.is_dir() and str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

from live_tests.support.actions import DEFAULT_COMBINED_RUN_LIMIT, DEFAULT_SINGLE_API_LIMIT  # noqa: E402
from live_tests.support.config import PROVIDERS, supports_process_credentials_lock  # noqa: E402
from live_tests.support.errors import SafetyError  # noqa: E402
from live_tests.support.journal import read_cleanup_journal  # noqa: E402


@dataclass(frozen=True)
class _PhaseOutcome:
    provider: str
    api: str
    returncode: int
    total: int = 0
    passed: int = 0
    partial: int = 0
    skipped_unsupported: int = 0
    skipped_rate_limited: int = 0
    skipped_setup_failed: int = 0
    failed: int = 0
    feature_skips: int = 0
    report_missing: bool = False
    cleanup_pending: bool = False

    @property
    def is_failure(self) -> bool:
        return (
            self.returncode != 0
            or self.failed > 0
            or self.skipped_setup_failed > 0
            or self.report_missing
            or self.cleanup_pending
            or self.passed + self.partial == 0
        )

    @property
    def has_skips(self) -> bool:
        return (
            self.partial > 0
            or self.skipped_unsupported > 0
            or self.skipped_rate_limited > 0
            or self.skipped_setup_failed > 0
            or self.feature_skips > 0
        )


def _provider_cleanup_pending(provider: str) -> bool:
    try:
        return read_cleanup_journal(provider) is not None
    except SafetyError:
        return True


def _selected_apis() -> tuple[str, ...] | None:
    raw = os.environ.get("WEBAI_LIVE_API", "").casefold().strip()
    if not raw:
        return ("async",)
    if raw == "all":
        return ("async", "sync")
    apis: list[str] = []
    for part in raw.split(","):
        token = part.strip()
        if token not in {"async", "sync"}:
            print("WEBAI_LIVE_API must be async, sync, or all.", file=sys.stderr)
            return None
        if token not in apis:
            apis.append(token)
    return tuple(apis)


def _matrix() -> tuple[tuple[str, str], ...] | None:
    provider = os.environ.get("WEBAI_LIVE_PROVIDER", "").casefold()
    recovering = os.environ.get("WEBAI_LIVE_RECOVER") == "1"

    if provider and provider not in PROVIDERS:
        print("WEBAI_LIVE_PROVIDER must be chatgpt, gemini, claude, or grok.", file=sys.stderr)
        return None
    if recovering and (not provider or not os.environ.get("WEBAI_LIVE_ACCOUNT")):
        print(
            "Recovery requires WEBAI_LIVE_PROVIDER and WEBAI_LIVE_ACCOUNT.",
            file=sys.stderr,
        )
        return None
    apis = _selected_apis()
    if apis is None:
        return None

    providers = (provider,) if provider else tuple(sorted(PROVIDERS))
    return tuple((current_provider, api) for current_provider in providers for api in apis)


def _live_command(recovering: bool) -> list[str]:
    if recovering:
        return [sys.executable, "-m", "unittest", "live_tests.test_cleanup", "-v", "-c"]
    return [
        sys.executable,
        "-m",
        "unittest",
        "discover",
        "-s",
        "tools/live_tests",
        "-t",
        "tools",
        "-p",
        "test_*.py",
        "-v",
        "-c",
    ]


def _read_phase_report(
    provider: str, api: str, report_path: Path, returncode: int
) -> _PhaseOutcome:
    if not report_path.exists() or report_path.is_symlink():
        return _PhaseOutcome(provider, api, returncode, report_missing=True)
    try:
        data = json.loads(report_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError):
        return _PhaseOutcome(provider, api, returncode, report_missing=True)
    tests = data.get("tests") if isinstance(data, dict) else None
    if not isinstance(tests, list):
        return _PhaseOutcome(provider, api, returncode, report_missing=True)

    counts = {
        "passed": 0,
        "partial": 0,
        "skipped_unsupported": 0,
        "skipped_rate_limited": 0,
        "skipped_setup_failed": 0,
        "failed": 0,
    }
    feature_skips = 0
    for item in tests:
        if not isinstance(item, dict):
            return _PhaseOutcome(provider, api, returncode, report_missing=True)
        status = item.get("status")
        if not isinstance(status, str) or status not in counts:
            return _PhaseOutcome(provider, api, returncode, report_missing=True)
        skips = item.get("feature_skips")
        if status == "passed" and skips:
            status = "partial"
        counts[status] += 1
        if isinstance(skips, list):
            feature_skips += len(skips)
    return _PhaseOutcome(
        provider=provider,
        api=api,
        returncode=returncode,
        total=len(tests),
        passed=counts["passed"],
        partial=counts["partial"],
        skipped_unsupported=counts["skipped_unsupported"],
        skipped_rate_limited=counts["skipped_rate_limited"],
        skipped_setup_failed=counts["skipped_setup_failed"],
        failed=counts["failed"],
        feature_skips=feature_skips,
        report_missing=False,
    )


def _run_provider(
    provider: str,
    api: str = "async",
    *,
    project_root: Path,
    runtime_dir: Path,
    recovering: bool,
    output_lock: threading.Lock,
    gate_limit: int = DEFAULT_SINGLE_API_LIMIT,
) -> _PhaseOutcome:
    command = _live_command(recovering)
    gate_file = runtime_dir / f"gate-{provider}.json"
    with output_lock:
        print(f"\n[{provider}] Live provider API: {provider} ({api})", flush=True)
    report_file = runtime_dir / f"report-{provider}-{api}.json"
    environment = os.environ.copy()
    environment["WEBAI_LIVE_TESTS"] = "1"
    environment["WEBAI_LIVE_PROVIDER"] = provider
    environment["WEBAI_LIVE_API"] = api
    environment["WEBAI_LIVE_GATE_FILE"] = str(gate_file)
    environment["WEBAI_LIVE_GATE_LIMIT"] = str(gate_limit)
    environment["WEBAI_LIVE_REPORT_FILE"] = str(report_file)
    environment["PYTHONUNBUFFERED"] = "1"
    python_binding_root = str(project_root / "bindings" / "python")
    tools_root = str(project_root / "tools")
    existing_pypath = environment.get("PYTHONPATH", "")
    pypath_parts = [python_binding_root, tools_root]
    if existing_pypath:
        pypath_parts.append(existing_pypath)
    environment["PYTHONPATH"] = os.pathsep.join(pypath_parts)
    process = subprocess.Popen(
        command,
        cwd=project_root,
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
    )
    assert process.stdout is not None
    try:
        for line in process.stdout:
            with output_lock:
                sys.stdout.write(f"[{provider}] {line}")
                sys.stdout.flush()
    finally:
        process.stdout.close()
    returncode = process.wait()
    cleanup_pending = _provider_cleanup_pending(provider)
    outcome = _read_phase_report(provider, api, report_file, returncode)
    if cleanup_pending:
        outcome = replace(outcome, cleanup_pending=True)
    if cleanup_pending:
        with output_lock:
            print(
                f"[{provider}] A cleanup journal remains; recover this account before another run.",
                file=sys.stderr,
                flush=True,
            )
    return outcome


def _offline_env() -> dict[str, str]:
    return {key: value for key, value in os.environ.items() if not key.startswith("WEBAI_LIVE_")}


def _skip_offline() -> bool:
    return os.environ.get("WEBAI_LIVE_SKIP_OFFLINE") == "1" or "--skip-offline" in sys.argv[1:]


def main() -> int:
    project_root = Path(__file__).resolve().parent.parent
    ran_offline = not _skip_offline()
    if ran_offline:
        normal = subprocess.run(
            [sys.executable, str(project_root / "scripts" / "run_tests.py")],
            cwd=project_root,
            env=_offline_env(),
            check=False,
        )
        if normal.returncode:
            return normal.returncode

    matrix = _matrix()
    if matrix is None:
        return 2

    recovering = os.environ.get("WEBAI_LIVE_RECOVER") == "1"
    providers: list[str] = []
    apis_by_provider: dict[str, list[str]] = {}
    for provider, api in matrix:
        if provider not in apis_by_provider:
            providers.append(provider)
            apis_by_provider[provider] = []
        apis_by_provider[provider].append(api)
    blocked = (
        []
        if recovering
        else [provider for provider in providers if _provider_cleanup_pending(provider)]
    )
    if blocked:
        print(
            "Live checks blocked by pending cleanup for: "
            + ", ".join(blocked)
            + ". Run cleanup recovery for these providers before testing them.",
            file=sys.stderr,
            flush=True,
        )
        providers = [provider for provider in providers if provider not in blocked]
        if not providers:
            return 2

    output_lock = threading.Lock()
    with tempfile.TemporaryDirectory() as runtime_raw:
        runtime_dir = Path(runtime_raw)
        options = {
            "project_root": project_root,
            "runtime_dir": runtime_dir,
            "recovering": recovering,
            "output_lock": output_lock,
        }

        def run_provider_apis(provider: str) -> list[_PhaseOutcome]:
            apis = apis_by_provider[provider]
            gate_limit = DEFAULT_COMBINED_RUN_LIMIT if len(apis) > 1 else DEFAULT_SINGLE_API_LIMIT
            return [_run_provider(provider, api, gate_limit=gate_limit, **options) for api in apis]

        workers = (
            len(providers) if len(providers) > 1 and supports_process_credentials_lock() else 1
        )
        with ThreadPoolExecutor(max_workers=workers) as pool:
            futures = [pool.submit(run_provider_apis, provider) for provider in providers]
            try:
                outcomes = [item for future in futures for item in future.result()]
            except KeyboardInterrupt:
                for future in futures:
                    future.cancel()
                print(
                    "\nLive run interrupted. Waiting for active scenarios and cleanup.",
                    file=sys.stderr,
                    flush=True,
                )
                return 130

    outcomes.sort(key=lambda item: (item.provider, item.api))
    print("\nLive API scenario summary:", flush=True)
    for item in outcomes:
        if item.report_missing:
            print(
                f"  {item.provider}/{item.api}: unverified (missing scenario report; rc={item.returncode})",
                flush=True,
            )
            continue
        extra = f" feature_skips={item.feature_skips}" if item.feature_skips else ""
        print(
            f"  {item.provider}/{item.api}: scenarios={item.total} passed={item.passed} partial={item.partial} "
            f"unsupported={item.skipped_unsupported} rate_limited={item.skipped_rate_limited} "
            f"setup_skipped={item.skipped_setup_failed} failed={item.failed}{extra}",
            flush=True,
        )

    failures = [item for item in outcomes if item.is_failure]
    if failures:
        failed = ", ".join(f"{item.provider}/{item.api}" for item in failures)
        print(f"\nLive API checks failed or were unverified: {failed}", file=sys.stderr)
        return failures[0].returncode or 1
    if blocked:
        print("\nLive API checks incomplete because cleanup is pending.", file=sys.stderr)
        return 2
    prefix = "Offline tests passed; " if ran_offline else "Offline tests skipped; "
    if any(item.has_skips for item in outcomes):
        print(
            f"\n{prefix}live API checks completed with skipped scenarios (partial verification only)."
        )
        return 0
    print(f"\n{prefix}all live scenarios passed without skips.")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        raise SystemExit(130) from None
