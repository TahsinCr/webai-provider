from __future__ import annotations

import base64
import hashlib
import importlib.util
import json
import sqlite3
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

from webaiprovider.errors import ProfileNotFoundError


def _load_browser_auth_addon() -> Any:
    try:
        import webaiprovider_browser_auth

        return webaiprovider_browser_auth
    except ModuleNotFoundError:
        addon_dir = Path(__file__).resolve().parents[1] / "browser-auth"
        init_py = addon_dir / "__init__.py"
        if not init_py.is_file():
            return None
        spec = importlib.util.spec_from_file_location(
            "webaiprovider_browser_auth",
            init_py,
            submodule_search_locations=[str(addon_dir)],
        )
        if spec is None or spec.loader is None:
            return None
        mod = importlib.util.module_from_spec(spec)
        sys.modules["webaiprovider_browser_auth"] = mod
        spec.loader.exec_module(mod)
        return mod


_browser_auth = _load_browser_auth_addon()


def _ws_text_frame(payload: bytes) -> bytes:
    n = len(payload)
    if n < 126:
        return bytes([0x81, n]) + payload
    return bytes([0x81, 126, (n >> 8) & 0xFF, n & 0xFF]) + payload


@unittest.skipUnless(
    _browser_auth is not None and _browser_auth.has_native_addon(),
    "Compiled webaiprovider_browser_auth addon is not present",
)
class BrowserAuthAddonTests(unittest.TestCase):
    def test_firefox_sqlite_extraction_and_profile_not_found(self) -> None:
        assert _browser_auth is not None
        self.assertEqual(_browser_auth.abi_version(), 1)
        with tempfile.TemporaryDirectory() as tmp:
            db_path = Path(tmp) / "cookies.sqlite"
            conn = sqlite3.connect(db_path)
            conn.execute(
                "CREATE TABLE moz_cookies(name TEXT, value TEXT, host TEXT, path TEXT, expiry INTEGER, isSecure INTEGER)"
            )
            conn.execute(
                "INSERT INTO moz_cookies VALUES('sessionKey', 'sk-py-addon', '.claude.ai', '/', 1893456000, 1)"
            )
            conn.commit()
            conn.close()

            cookies = _browser_auth.extract_cookies_from_profile("claude", "firefox", str(db_path))
            self.assertEqual(len(cookies), 1)
            self.assertEqual(cookies[0].name, "sessionKey")
            self.assertEqual(cookies[0].value, "sk-py-addon")

            with self.assertRaises(ProfileNotFoundError):
                _browser_auth.extract_cookies_from_profile(
                    "claude", "firefox", str(Path(tmp) / "missing.sqlite")
                )

    def test_cdp_extract_cookies_loopback(self) -> None:
        assert _browser_auth is not None
        magic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
        ws_sock_holder: list[Any] = []

        class CDPHandler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
                return

            def do_GET(self) -> None:  # noqa: N802
                if self.path == "/json/version":
                    body = json.dumps(
                        {
                            "webSocketDebuggerUrl": f"ws://127.0.0.1:{self.server.server_port}/devtools/browser/1"
                        }
                    ).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.send_header("Connection", "close")
                    self.end_headers()
                    self.wfile.write(body)
                    return

                key = self.headers.get("Sec-WebSocket-Key", "")
                accept = base64.b64encode(
                    hashlib.sha1((key + magic).encode("ascii")).digest()
                ).decode("ascii")
                self.wfile.write(
                    (
                        "HTTP/1.1 101 Switching Protocols\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
                    ).encode("ascii")
                )
                self.wfile.flush()
                ws_sock_holder.append(self.connection)
                _ = self.connection.recv(1024)
                msg = json.dumps(
                    {
                        "id": 1,
                        "result": {
                            "cookies": [
                                {
                                    "name": "__Secure-next-auth.session-token",
                                    "value": "gpt-py-cdp",
                                    "domain": ".chatgpt.com",
                                    "path": "/",
                                    "expires": 1893456000,
                                    "secure": True,
                                }
                            ]
                        },
                    }
                ).encode("utf-8")
                self.connection.sendall(_ws_text_frame(msg))
                try:
                    _ = self.connection.recv(256)
                except OSError:
                    pass

        server = ThreadingHTTPServer(("127.0.0.1", 0), CDPHandler)
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()
        try:
            cookies = _browser_auth.cdp_extract_cookies(
                "chatgpt", f"http://127.0.0.1:{server.server_port}", 5000
            )
            self.assertEqual(len(cookies), 1)
            self.assertEqual(cookies[0].name, "__Secure-next-auth.session-token")
            self.assertEqual(cookies[0].value, "gpt-py-cdp")
        finally:
            server.shutdown()
            server.server_close()

    def test_cdp_extract_cookies_network_fallback_and_chunked(self) -> None:
        assert _browser_auth is not None
        magic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
        seen_ws_paths: list[str] = []

        class FallbackCDPHandler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
                return

            def do_GET(self) -> None:  # noqa: N802
                if self.path == "/json/version":
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.send_header("Connection", "close")
                    self.end_headers()
                    return
                if self.path == "/json/list":
                    body = json.dumps(
                        [
                            {
                                "type": "browser_ui",
                                "webSocketDebuggerUrl": f"ws://127.0.0.1:{self.server.server_port}/devtools/page/ui",
                            },
                            {
                                "type": "page",
                                "webSocketDebuggerUrl": f"ws://127.0.0.1:{self.server.server_port}/devtools/page/main",
                            },
                        ]
                    ).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.send_header("Connection", "close")
                    self.end_headers()
                    self.wfile.write(body)
                    return

                seen_ws_paths.append(self.path)
                key = self.headers.get("Sec-WebSocket-Key", "")
                accept = base64.b64encode(
                    hashlib.sha1((key + magic).encode("ascii")).digest()
                ).decode("ascii")
                self.wfile.write(
                    (
                        "HTTP/1.1 101 Switching Protocols\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
                    ).encode("ascii")
                )
                self.wfile.flush()
                # 1st command: Storage.getCookies -> return CDP error to exercise fallback
                _ = self.connection.recv(1024)
                err_msg = json.dumps(
                    {
                        "id": 1,
                        "error": {"code": -32601, "message": "Storage.getCookies unavailable"},
                    }
                ).encode("utf-8")
                self.connection.sendall(_ws_text_frame(err_msg))
                # 2nd command: Network.getAllCookies -> return chunked ChatGPT session cookies
                _ = self.connection.recv(1024)
                ok_msg = json.dumps(
                    {
                        "id": 2,
                        "result": {
                            "cookies": [
                                {
                                    "name": "__Secure-next-auth.session-token.0",
                                    "value": "part-zero",
                                    "domain": ".chatgpt.com",
                                    "path": "/",
                                    "expires": 1893456000,
                                    "secure": True,
                                },
                                {
                                    "name": "__Secure-next-auth.session-token.1",
                                    "value": "part-one",
                                    "domain": ".chatgpt.com",
                                    "path": "/",
                                    "expires": 1893456000,
                                    "secure": True,
                                },
                            ]
                        },
                    }
                ).encode("utf-8")
                self.connection.sendall(_ws_text_frame(ok_msg))
                try:
                    _ = self.connection.recv(256)
                except OSError:
                    pass

        server = ThreadingHTTPServer(("127.0.0.1", 0), FallbackCDPHandler)
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()
        try:
            cookies = _browser_auth.cdp_extract_cookies(
                "chatgpt", f"http://127.0.0.1:{server.server_port}", 5000
            )
            self.assertEqual(seen_ws_paths, ["/devtools/page/main"])
            by_name = {c.name: c.value for c in cookies}
            self.assertEqual(
                by_name,
                {
                    "__Secure-next-auth.session-token.0": "part-zero",
                    "__Secure-next-auth.session-token.1": "part-one",
                },
            )
        finally:
            server.shutdown()
            server.server_close()

    def test_login_interactive_export_and_validation(self) -> None:
        assert _browser_auth is not None
        self.assertTrue(callable(_browser_auth.login_interactive))
        with self.assertRaises(Exception):
            _browser_auth.login_interactive(
                "chatgpt", browser_selector="nonexistent-browser-id-xyz", timeout_ms=500
            )
