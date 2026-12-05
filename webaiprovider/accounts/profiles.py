from __future__ import annotations

import configparser
import json
import os
import plistlib
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import uuid
from contextlib import closing
from dataclasses import dataclass
from pathlib import Path

from ..errors import (
    ProfileDatabaseError,
    ProfileDecryptionError,
    ProfileDependencyError,
    ProfileError,
    ProfileInvalidResultError,
    ProfileKeyringError,
    ProfileNotFoundError,
    ProfilePermissionError,
    ProfileSessionNotFoundError,
    ProfileTimeoutError,
)

__all__ = [
    "BrowserProfile",
    "default_browser",
    "default_profile",
    "list_all_profiles",
    "list_profiles",
    "snapshot_sqlite_file",
    "ProfileError",
    "ProfileNotFoundError",
    "ProfilePermissionError",
    "ProfileSessionNotFoundError",
    "ProfileDependencyError",
    "ProfileDatabaseError",
    "ProfileKeyringError",
    "ProfileDecryptionError",
    "ProfileTimeoutError",
    "ProfileInvalidResultError",
]

_PROFILE_ERROR_MAP = {
    2: ProfileSessionNotFoundError,
    3: ProfileDependencyError,
    4: ProfilePermissionError,
    5: ProfileDatabaseError,
    6: ProfileKeyringError,
    7: ProfileDecryptionError,
}


def _failure_code(error):
    if isinstance(error, ImportError):
        return 3
    if isinstance(error, PermissionError):
        return 4
    if isinstance(error, sqlite3.Error):
        return 5
    message = str(error).lower()
    if any(
        token in message
        for token in (
            "unable to read database",
            "not a chromium",
            "not a firefox",
            "not a safari",
        )
    ):
        return 5
    if type(error).__module__.startswith(("jeepney", "dbus", "secretstorage")) or any(
        token in message
        for token in (
            "can not find secret",
            "kde wallet",
            "dbus_session_bus_address",
            "org.freedesktop.secret",
        )
    ):
        return 6
    if any(token in message for token in ("decrypt", "dpapi", "app-bound", "encrypted key")):
        return 7
    return 1


@dataclass(frozen=True)
class BrowserProfile:
    family: str
    cookie_backend: str | None
    cookies: Path
    key_file: Path | None = None
    id: str = "default"
    name: str = ""
    browser: str = ""
    is_default: bool = False


@dataclass(frozen=True)
class _BrowserSource:
    family: str
    cookie_backend: str | None
    location: str


_BROWSER_SOURCES = (
    (("brave-origin", "brave.origin"), _BrowserSource("chromium", "brave", "brave-origin")),
    (("brave",), _BrowserSource("chromium", "brave", "brave")),
    (("zen",), _BrowserSource("firefox", None, "zen")),
    (("firefox",), _BrowserSource("firefox", None, "firefox")),
    (
        ("msedge", "microsoft-edge", "com.microsoft.edge", "edg."),
        _BrowserSource("chromium", "edge", "edge"),
    ),
    (("chromium",), _BrowserSource("chromium", "chromium", "chromium")),
    (("chrome",), _BrowserSource("chromium", "chrome", "chrome")),
    (("arc", "company.thebrowser.browser"), _BrowserSource("chromium", "arc", "arc")),
    (("vivaldi",), _BrowserSource("chromium", "vivaldi", "vivaldi")),
    (("safari",), _BrowserSource("safari", "safari", "safari")),
)

_CHROMIUM_PROFILE_ROOTS = {
    "arc": {
        "win32": "Arc/User Data",
        "darwin": "Arc/User Data",
        "linux": "arc",
    },
    "chrome": {
        "win32": "Google/Chrome/User Data",
        "darwin": "Google/Chrome",
        "linux": "google-chrome",
    },
    "chromium": {
        "win32": "Chromium/User Data",
        "darwin": "Chromium",
        "linux": "chromium",
    },
    "brave": {
        "win32": "BraveSoftware/Brave-Browser/User Data",
        "darwin": "BraveSoftware/Brave-Browser",
        "linux": "BraveSoftware/Brave-Browser",
    },
    "brave-origin": {
        "win32": "BraveSoftware/Brave-Origin/User Data",
        "darwin": "BraveSoftware/Brave-Origin",
        "linux": "BraveSoftware/Brave-Origin",
    },
    "edge": {
        "win32": "Microsoft/Edge/User Data",
        "darwin": "Microsoft Edge",
        "linux": "microsoft-edge",
    },
    "vivaldi": {
        "win32": "Vivaldi/User Data",
        "darwin": "Vivaldi",
        "linux": "vivaldi",
    },
}


def _read_json(path):
    try:
        limit = 8 * 1024 * 1024
        with path.open("rb") as stream:
            size = os.fstat(stream.fileno()).st_size
            if size > limit:
                return {}
            data = stream.read(size)
            if stream.read(1):
                return {}
        value = json.loads(data.decode("utf-8"))
        return value if isinstance(value, dict) else {}
    except (OSError, ValueError):
        return {}


def _default_id():
    if sys.platform == "win32":
        import winreg

        with winreg.OpenKey(
            winreg.HKEY_CURRENT_USER,
            r"Software\Microsoft\Windows\Shell\Associations\UrlAssociations\https\UserChoice",
        ) as key:
            return winreg.QueryValueEx(key, "ProgId")[0].lower()
    if sys.platform == "darwin":
        result = subprocess.run(
            ["defaults", "export", "com.apple.LaunchServices/com.apple.launchservices.secure", "-"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            timeout=5,
            check=True,
        )
        for item in plistlib.loads(result.stdout).get("LSHandlers", []):
            if item.get("LSHandlerURLScheme") == "https":
                return item.get("LSHandlerRoleAll", "").lower()
        return ""
    result = subprocess.run(
        ["xdg-settings", "get", "default-web-browser"],
        capture_output=True,
        text=True,
        timeout=5,
        check=True,
    )
    return result.stdout.strip().lower()


def _safari_cookie_file(home):
    library = home / "Library/Containers/com.apple.Safari/Data/Library"
    try:
        result = subprocess.run(
            ["defaults", "read", "com.apple.Safari", "SafariProfilesLastActiveProfileUUIDString"],
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        result = None

    active_profile = result.stdout.strip() if result and result.returncode == 0 else ""
    if active_profile and active_profile.casefold() != "defaultprofile":
        try:
            profile_id = str(uuid.UUID(active_profile)).lower()
        except ValueError:
            raise ProfileNotFoundError(
                "The most recently used Safari profile could not be determined"
            ) from None
        cookies = library / "WebKit/WebsiteDataStore" / profile_id / "Cookies/Cookies.binarycookies"
        if cookies.is_file():
            return cookies
        raise ProfileNotFoundError(
            "The cookie file for the most recently used Safari profile was not found"
        )

    if not active_profile:
        profile_store = library / "WebKit/WebsiteDataStore"
        try:
            has_named_profiles = any(
                path.is_dir()
                for path in profile_store.glob("*")
                if _is_safari_profile_id(path.name)
            )
        except OSError:
            raise ProfileError(
                "Could not identify the Safari profile; open the profile you want to use in Safari."
            ) from None
        if has_named_profiles:
            raise ProfileError(
                "Could not identify the Safari profile; open the profile you want to use in Safari."
            )

    cookie_files = (
        library / "Cookies/Cookies.binarycookies",
        home / "Library/Cookies/Cookies.binarycookies",
    )
    cookies = next((path for path in cookie_files if path.is_file()), None)
    if cookies is None:
        raise ProfileNotFoundError("The default browser profile was not found")
    return cookies


def _is_safari_profile_id(value):
    try:
        uuid.UUID(value)
    except (AttributeError, ValueError):
        return False
    return True


def _browser_source(name):
    if any(
        channel in name
        for channel in (
            "-beta",
            "-nightly",
            "-dev",
            ".beta",
            ".nightly",
            "technologypreview",
        )
    ):
        raise ProfileError("The default browser profile is not supported")
    return next(
        (
            source
            for tokens, source in _BROWSER_SOURCES
            if name == source.location or any(token in name for token in tokens)
        ),
        None,
    )


def _chromium_root(location, browser_name, home):
    roots = _CHROMIUM_PROFILE_ROOTS[location]
    if sys.platform == "win32":
        base = Path(os.environ.get("LOCALAPPDATA", home / "AppData/Local"))
        return base / roots["win32"]
    if sys.platform == "darwin":
        base = home / "Library/Application Support"
        return base / roots["darwin"]
    if location == "chrome" and browser_name.startswith("com.google.chrome"):
        return home / ".var/app/com.google.Chrome/config/google-chrome"
    base = Path(os.environ.get("XDG_CONFIG_HOME", home / ".config"))
    return base / roots["linux"]


def _firefox_root(location, browser_name, home):
    if sys.platform == "win32":
        base = Path(os.environ.get("APPDATA", home / "AppData/Roaming"))
        return base / ("Mozilla/Firefox" if location == "firefox" else "zen")
    if sys.platform == "darwin":
        base = home / "Library/Application Support"
        return base / ("Firefox" if location == "firefox" else "zen")

    config = Path(os.environ.get("XDG_CONFIG_HOME", home / ".config"))
    if location == "firefox":
        roots = [home / ".mozilla/firefox", home / "snap/firefox/common/.mozilla/firefox"]
        flatpak = home / ".var/app/org.mozilla.firefox/.mozilla/firefox"
        if "flatpak" in browser_name or browser_name.startswith("org.mozilla."):
            roots.insert(0, flatpak)
        if "firefox_firefox" in browser_name:
            roots.reverse()
    else:
        roots = [config / "zen", home / ".zen"]
        if "app.zen_browser" in browser_name:
            sandbox = home / ".var/app/app.zen_browser.zen"
            roots = [sandbox / "config/zen", sandbox / ".zen", sandbox / "zen"]
    return next((root for root in roots if (root / "profiles.ini").is_file()), roots[0])


def _safe_mtime_ns(path: Path) -> int:
    try:
        return path.stat().st_mtime_ns
    except OSError:
        return 0


def _valid_chromium_dir_name(name: str) -> bool:
    return (
        isinstance(name, str)
        and bool(name)
        and name not in (".", "..")
        and "/" not in name
        and "\\" not in name
    )


def _chromium_cookie_file(directory: Path) -> Path | None:
    for rel in ("Network/Cookies", "Cookies"):
        candidate = directory / rel
        if candidate.is_file():
            return candidate
    return None


def _chromium_profiles(root: Path, source: _BrowserSource) -> list[BrowserProfile]:
    key = root / "Local State"
    state = _read_json(key)
    if key.is_file() and not state:
        raise ProfileNotFoundError("The default browser profile was not found")
    profile_obj = state.get("profile", {})
    selected = (
        profile_obj.get("last_used", "Default") if isinstance(profile_obj, dict) else "Default"
    )
    if not _valid_chromium_dir_name(selected):
        raise ProfileNotFoundError("The default browser profile was not found")

    info_cache = profile_obj.get("info_cache", {}) if isinstance(profile_obj, dict) else {}
    if not isinstance(info_cache, dict):
        info_cache = {}

    dir_names: list[str] = [selected]
    for name in info_cache:
        if _valid_chromium_dir_name(name) and name not in dir_names:
            dir_names.append(name)
    if root.is_dir():
        try:
            for entry in sorted(root.iterdir(), key=lambda p: p.name):
                if (
                    entry.is_dir()
                    and _valid_chromium_dir_name(entry.name)
                    and entry.name not in dir_names
                ):
                    dir_names.append(entry.name)
        except OSError:
            pass

    found: list[BrowserProfile] = []
    for dirname in dir_names:
        cookies = _chromium_cookie_file(root / dirname)
        if cookies is None:
            continue
        info = info_cache.get(dirname, {})
        raw_name = info.get("name") if isinstance(info, dict) else None
        user_name = info.get("user_name") if isinstance(info, dict) else None
        display = raw_name.strip() if isinstance(raw_name, str) and raw_name.strip() else dirname
        if isinstance(user_name, str) and user_name.strip() and user_name.strip() not in display:
            display = f"{display} ({user_name.strip()})"
        found.append(
            BrowserProfile(
                source.family,
                source.cookie_backend,
                cookies,
                key,
                id=dirname,
                name=display,
                browser=source.location,
                is_default=(dirname == selected),
            )
        )
    found.sort(key=lambda p: (0 if p.is_default else 1, -_safe_mtime_ns(p.cookies), p.id))
    return found


def _firefox_profiles(root: Path, source: _BrowserSource) -> list[BrowserProfile]:
    parser = configparser.ConfigParser(interpolation=None)
    installs = configparser.ConfigParser(interpolation=None)
    try:
        parser.read(root / "profiles.ini", encoding="utf-8")
        installs.read(root / "installs.ini", encoding="utf-8")
    except (OSError, configparser.Error):
        return []

    preferred: set[str] = set()
    for section in parser.sections():
        if section.startswith("Install") and parser[section].get("Default"):
            preferred.add(parser[section]["Default"])
    if not preferred:
        for section in installs.sections():
            if installs[section].get("Default"):
                preferred.add(installs[section]["Default"])
    if not preferred:
        for section in parser.sections():
            if section.startswith("Profile") and parser[section].get("Default") == "1":
                path_val = parser[section].get("Path")
                if path_val:
                    preferred.add(path_val)

    found: list[BrowserProfile] = []
    seen_paths: set[Path] = set()
    for section in parser.sections():
        if not section.startswith("Profile"):
            continue
        raw_path = parser[section].get("Path")
        if not raw_path:
            continue
        is_rel = parser[section].get("IsRelative", "1") != "0"
        prof_dir = (root / raw_path) if is_rel else Path(raw_path)
        cookies = prof_dir / "cookies.sqlite"
        if not cookies.is_file() or cookies in seen_paths:
            continue
        seen_paths.add(cookies)
        prof_name = (parser[section].get("Name") or prof_dir.name).strip()
        found.append(
            BrowserProfile(
                source.family,
                source.cookie_backend,
                cookies,
                None,
                id=prof_dir.name,
                name=prof_name,
                browser=source.location,
                is_default=(raw_path in preferred),
            )
        )
    found.sort(key=lambda p: (0 if p.is_default else 1, -_safe_mtime_ns(p.cookies), p.name))
    return found


def _safari_profiles(home: Path) -> list[BrowserProfile]:
    library = home / "Library/Containers/com.apple.Safari/Data/Library"
    active_profile = ""
    try:
        result = subprocess.run(
            ["defaults", "read", "com.apple.Safari", "SafariProfilesLastActiveProfileUUIDString"],
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        if result.returncode == 0:
            active_profile = result.stdout.strip()
    except (OSError, subprocess.SubprocessError):
        pass

    active_uuid = ""
    if active_profile and active_profile.casefold() != "defaultprofile":
        try:
            active_uuid = str(uuid.UUID(active_profile)).lower()
        except ValueError:
            active_uuid = ""

    found: list[BrowserProfile] = []
    profile_store = library / "WebKit/WebsiteDataStore"
    if profile_store.is_dir():
        try:
            for entry in sorted(profile_store.iterdir(), key=lambda p: p.name):
                if not entry.is_dir() or not _is_safari_profile_id(entry.name):
                    continue
                cookies = entry / "Cookies/Cookies.binarycookies"
                if cookies.is_file():
                    pid = entry.name.lower()
                    found.append(
                        BrowserProfile(
                            "safari",
                            "safari",
                            cookies,
                            None,
                            id=pid,
                            name=pid,
                            browser="safari",
                            is_default=(pid == active_uuid),
                        )
                    )
        except OSError:
            pass

    for default_cookies in (
        library / "Cookies/Cookies.binarycookies",
        home / "Library/Cookies/Cookies.binarycookies",
    ):
        if default_cookies.is_file():
            found.append(
                BrowserProfile(
                    "safari",
                    "safari",
                    default_cookies,
                    None,
                    id="default",
                    name="Default",
                    browser="safari",
                    is_default=(not active_uuid),
                )
            )
            break

    found.sort(key=lambda p: (0 if p.is_default else 1, -_safe_mtime_ns(p.cookies), p.id))
    return found


def _match_profile(profiles_list: list[BrowserProfile], selector: str) -> BrowserProfile:
    needle = selector.strip().casefold()
    if not needle:
        raise ProfileNotFoundError("The browser profile was not found")
    matches: list[list[BrowserProfile]] = [[], [], [], []]
    for profile in profiles_list:
        profile_id, name = profile.id.casefold(), profile.name.casefold()
        if needle == profile_id:
            matches[0].append(profile)
        elif needle == name:
            matches[1].append(profile)
        elif profile_id.startswith(needle) or name.startswith(needle):
            matches[2].append(profile)
        elif needle in profile_id or needle in name:
            matches[3].append(profile)
    for candidates in matches:
        if len(candidates) == 1:
            return candidates[0]
        if candidates:
            raise ProfileNotFoundError(
                "The browser profile selector is ambiguous; use a profile ID"
            )
    raise ProfileNotFoundError(f"Browser profile not found: {selector}")


def _resolve_browser(browser: str | None) -> tuple[str, _BrowserSource]:
    try:
        name = (browser or _default_id()).lower()
    except (OSError, ValueError, subprocess.SubprocessError):
        raise ProfileError("The default browser could not be determined") from None
    source = _browser_source(name)
    if source is None:
        raise ProfileError(f"The browser profile is not supported: {name}")
    return name, source


def list_profiles(browser: str | None = None) -> list[BrowserProfile]:
    name, source = _resolve_browser(browser)
    home = Path.home()
    if source.family == "safari":
        if sys.platform != "darwin":
            raise ProfileError("Safari profiles are supported only on macOS")
        return _safari_profiles(home)
    if source.family == "firefox":
        root = _firefox_root(source.location, name, home)
        return _firefox_profiles(root, source)
    root = _chromium_root(source.location, name, home)
    return _chromium_profiles(root, source)


def list_all_profiles() -> list[BrowserProfile]:
    seen_locations: set[str] = set()
    all_found: list[BrowserProfile] = []
    for _tokens, source in _BROWSER_SOURCES:
        if source.location in seen_locations:
            continue
        seen_locations.add(source.location)
        if source.family == "safari" and sys.platform != "darwin":
            continue
        try:
            all_found.extend(list_profiles(source.location))
        except ProfileError:
            continue
    return all_found


def default_browser() -> str | None:
    """Return the canonical browser name of the OS default browser, or None if unknown."""
    try:
        name = _default_id().lower()
    except (OSError, ValueError, subprocess.SubprocessError):
        return None
    source = _browser_source(name)
    return source.location if source is not None else None


def default_profile(browser: str | None = None, profile: str | None = None) -> BrowserProfile:
    found = list_profiles(browser)
    if not found:
        raise ProfileNotFoundError("The default browser profile was not found")
    if profile is not None:
        return _match_profile(found, profile)
    return found[0]


def snapshot_sqlite_file(
    source_path: Path, prefix: str = "webai-profile-"
) -> tuple[Path, tempfile.TemporaryDirectory]:
    source = Path(source_path)
    sidecars = [source.with_name(source.name + suffix) for suffix in ("-wal", "-journal")]
    for _ in range(3):
        temp_dir = tempfile.TemporaryDirectory(prefix=prefix)
        folder = Path(temp_dir.name)
        try:
            files = [source] + [path for path in sidecars if path.is_file()]
            before = [(p.stat().st_size, p.stat().st_mtime_ns) for p in files]
            target = folder / source.name
            for path in files:
                shutil.copyfile(path, folder / path.name)
            after = [(p.stat().st_size, p.stat().st_mtime_ns) for p in files]
            if before != after or any(path.is_file() and path not in files for path in sidecars):
                temp_dir.cleanup()
                continue
            return target, temp_dir
        except FileNotFoundError:
            temp_dir.cleanup()
            continue
    raise sqlite3.OperationalError("Cookie snapshot changed during copy")


def _firefox_rows(cookie_file, provider):
    from .cookie_policy import PROVIDER_COOKIE_POLICIES

    source = Path(cookie_file)

    def read(path, private=False):
        uri = path.resolve().as_uri() + ("?mode=rw" if private else "?mode=ro")
        with closing(sqlite3.connect(uri, uri=True, timeout=0.25)) as database:
            columns = {row[1] for row in database.execute("PRAGMA table_info(moz_cookies)")}
            scope = (
                " AND COALESCE(originAttributes, '') = ''" if "originAttributes" in columns else ""
            )
            policy = PROVIDER_COOKIE_POLICIES[provider]
            domains = {policy.host, "." + policy.host}
            if policy.browser_domain is not None:
                domains.update({policy.browser_domain, "." + policy.browser_domain})
            query = (
                "SELECT host,path,isSecure,expiry,name,value,isHttpOnly FROM moz_cookies WHERE host IN ("
                + ",".join("?" for _ in domains)
                + ")"
                + scope
            )
            return list(database.execute(query, tuple(domains)))

    try:
        return read(source)
    except sqlite3.OperationalError:
        pass
    sidecars = [source.with_name(source.name + suffix) for suffix in ("-wal", "-journal")]
    for _ in range(3):
        with tempfile.TemporaryDirectory(prefix="webai-profile-") as folder:
            try:
                files = [source] + [path for path in sidecars if path.is_file()]
                before = [(p.stat().st_size, p.stat().st_mtime_ns) for p in files]
                target = Path(folder) / source.name
                for path in files:
                    shutil.copyfile(path, Path(folder) / path.name)
                after = [(p.stat().st_size, p.stat().st_mtime_ns) for p in files]
                if before != after or any(
                    path.is_file() and path not in files for path in sidecars
                ):
                    continue
                return read(target, private=True)
            except FileNotFoundError:
                continue
    raise sqlite3.OperationalError("Cookie snapshot changed during copy")


def _decompress_lz4_block(data: bytes, expected_size: int, *, max_size: int) -> bytes:
    """Decompress a raw LZ4 block with strict output and bounds checks."""
    if expected_size < 0 or expected_size > max_size:
        raise ValueError("Invalid LZ4 uncompressed size")
    if expected_size == 0:
        return b""
    src_len = len(data)
    pos = 0
    out = bytearray()
    while pos < src_len:
        token = data[pos]
        pos += 1
        literal_len = token >> 4
        if literal_len == 15:
            while True:
                if pos >= src_len:
                    raise ValueError("Truncated LZ4 literal length")
                extra = data[pos]
                pos += 1
                literal_len += extra
                if literal_len > expected_size - len(out):
                    raise ValueError("LZ4 literal length exceeds expected size")
                if extra != 255:
                    break
        if pos + literal_len > src_len:
            raise ValueError("Truncated LZ4 literal payload")
        if len(out) + literal_len > expected_size:
            raise ValueError("LZ4 output exceeds expected size")
        if literal_len:
            out.extend(data[pos : pos + literal_len])
            pos += literal_len
        if pos >= src_len:
            break
        if pos + 2 > src_len:
            raise ValueError("Truncated LZ4 match offset")
        offset = data[pos] | (data[pos + 1] << 8)
        pos += 2
        if offset == 0 or offset > len(out):
            raise ValueError("Invalid LZ4 match offset")
        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            while True:
                if pos >= src_len:
                    raise ValueError("Truncated LZ4 match length")
                extra = data[pos]
                pos += 1
                match_len += extra
                if match_len > expected_size - len(out):
                    raise ValueError("LZ4 match length exceeds expected size")
                if extra != 255:
                    break
        if len(out) + match_len > expected_size:
            raise ValueError("LZ4 match exceeds expected size")
        start = len(out) - offset
        if offset >= match_len:
            out.extend(out[start : start + match_len])
        else:
            chunk = bytes(out[start:])
            full, rem = divmod(match_len, offset)
            out.extend(chunk * full)
            if rem:
                out.extend(chunk[:rem])
    if len(out) != expected_size:
        raise ValueError("LZ4 output size mismatch")
    return bytes(out)


def _firefox_session_cookies(directory, provider):
    from .cookie_policy import PROVIDER_COOKIE_POLICIES

    candidates = [
        directory / "sessionstore-backups/recovery.jsonlz4",
        directory / "sessionstore.jsonlz4",
        directory / "sessionstore.js",
    ]
    limit = 64 * 1024 * 1024
    try:
        existing = [path for path in candidates if path.is_file()]
        if not existing:
            return []
        path = max(existing, key=lambda item: item.stat().st_mtime_ns)
        with path.open("rb") as stream:
            raw = stream.read(limit + 1)
        if len(raw) > limit:
            return []
        if path.suffix == ".jsonlz4":
            if not raw.startswith(b"mozLz40\0") or len(raw) < 12:
                return []
            expected_size = int.from_bytes(raw[8:12], "little")
            if expected_size > limit:
                return []
            raw = _decompress_lz4_block(raw[12:], expected_size, max_size=limit)
        data = json.loads(raw)
        if not isinstance(data, dict):
            return []
        cookies = list(data.get("cookies") or [])
        for window in data.get("windows") or []:
            if isinstance(window, dict):
                cookies.extend(window.get("cookies") or [])
    except (OSError, ValueError, RuntimeError):
        return []
    policy = PROVIDER_COOKIE_POLICIES[provider]
    domains = {policy.host, "." + policy.host}
    if policy.browser_domain is not None:
        domains.update({policy.browser_domain, "." + policy.browser_domain})
    return [
        cookie
        for cookie in cookies
        if isinstance(cookie, dict)
        and cookie.get("host") in domains
        and not cookie.get("originAttributes")
        and not cookie.get("userContextId")
        and not cookie.get("privateBrowsingId")
    ]
