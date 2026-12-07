#!/usr/bin/env python3
"""Unit tests for scripts/mcp/petitmeow_mcp_proxy.py using a local loopback mock server."""

from __future__ import annotations

import http.server
import io
import json
import os
import sys
import threading
import unittest
from pathlib import Path
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import petitmeow_mcp_proxy as proxy  # noqa: E402

VALID_TOKEN = "0123456789abcdef" * 4
WRONG_TOKEN = "fedcba9876543210" * 4


class _MockMcpHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    recorded_headers: list[dict[str, str]] = []

    def log_message(self, format: str, *args) -> None:  # noqa: A002, ANN002
        return

    def do_POST(self) -> None:  # noqa: N802
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length)
        header_map = {k.lower(): v for k, v in self.headers.items()}
        self.__class__.recorded_headers.append(header_map)

        if self.path == "/redirect":
            self.send_response(307)
            self.send_header("Location", f"http://127.0.0.1:{self.server.server_port}/mcp")
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return

        if self.path == "/echo-error":
            # 模拟恶意/故障服务端在 500 响应体回显 Authorization 头，检验客户端脱敏
            auth = self.headers.get("Authorization", "")
            payload = f"upstream boom: {auth}".encode("utf-8")
            self.send_response(500)
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            return

        if "origin" in header_map:
            self._send_json(403, {"error": "origin_forbidden"})
            return

        if header_map.get("authorization") != f"Bearer {VALID_TOKEN}":
            self._send_json(401, {"error": "unauthorized"})
            return

        msg = json.loads(raw.decode("utf-8"))
        if msg.get("method") == "notifications/initialized" or "id" not in msg:
            self.send_response(202)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return

        # 返回带换行的 pretty JSON，验证代理输出压缩为单行 JSON
        reply = {
            "jsonrpc": "2.0",
            "id": msg["id"],
            "result": {"echo_method": msg.get("method"), "ok": True},
        }
        pretty = json.dumps(reply, indent=2).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(pretty)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(pretty)

    def _send_json(self, code: int, body: dict) -> None:
        raw = json.dumps(body).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(raw)


class PetitMeowMcpProxyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _MockMcpHandler)
        cls.port = cls.httpd.server_port
        cls.thread = threading.Thread(target=cls.httpd.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.httpd.shutdown()
        cls.httpd.server_close()
        cls.thread.join(timeout=3)

    def setUp(self) -> None:
        _MockMcpHandler.recorded_headers.clear()

    def test_auth_header_no_origin_200_single_line_and_202_no_blank_line(self) -> None:
        url = f"http://127.0.0.1:{self.port}/mcp"
        host = f"127.0.0.1:{self.port}"
        stdin = io.StringIO(
            "\n"
            '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}\n'
            '{"jsonrpc":"2.0","method":"notifications/initialized"}\n'
            '{"jsonrpc":"2.0","id":2,"method":"ping"}\n'
        )
        stdout = io.StringIO()
        stderr = io.StringIO()

        rc = proxy.run_stdio_loop(url, host, VALID_TOKEN, stdin, stdout, stderr, timeout=5.0)
        self.assertEqual(rc, 0)
        self.assertEqual(stderr.getvalue(), "")

        # 3 条消息：第 2 条是 202 通知，stdout 必须恰好 2 行且无空行
        raw_out = stdout.getvalue()
        lines = raw_out.splitlines()
        self.assertEqual(len(lines), 2, f"unexpected stdout: {raw_out!r}")
        first = json.loads(lines[0])
        second = json.loads(lines[1])
        self.assertEqual(first["id"], 1)
        self.assertEqual(first["result"]["echo_method"], "initialize")
        self.assertEqual(second["id"], 2)
        self.assertEqual(second["result"]["echo_method"], "ping")

        self.assertEqual(len(_MockMcpHandler.recorded_headers), 3)
        for hdrs in _MockMcpHandler.recorded_headers:
            self.assertEqual(hdrs.get("authorization"), f"Bearer {VALID_TOKEN}")
            self.assertEqual(hdrs.get("host"), host)
            self.assertNotIn("origin", hdrs)

    def test_rejects_3xx_redirect_without_following(self) -> None:
        url = f"http://127.0.0.1:{self.port}/redirect"
        host = f"127.0.0.1:{self.port}"
        stdin = io.StringIO('{"jsonrpc":"2.0","id":9,"method":"ping"}\n')
        stdout = io.StringIO()
        stderr = io.StringIO()

        proxy.run_stdio_loop(url, host, VALID_TOKEN, stdin, stdout, stderr, timeout=5.0)

        # 严格禁止跟随 307：服务端只收到 1 次请求
        self.assertEqual(len(_MockMcpHandler.recorded_headers), 1)
        self.assertIn("redirect", stderr.getvalue().lower())
        self.assertNotIn(VALID_TOKEN, stderr.getvalue())

        reply = json.loads(stdout.getvalue().strip())
        self.assertEqual(reply["id"], 9)
        self.assertIn("error", reply)
        self.assertNotIn(VALID_TOKEN, json.dumps(reply))

    def test_token_never_leaks_to_stderr_or_stdout_on_errors(self) -> None:
        # 1) 服务端 500 回显 Authorization，代理必须彻底打码
        url = f"http://127.0.0.1:{self.port}/echo-error"
        host = f"127.0.0.1:{self.port}"
        stdin = io.StringIO('{"jsonrpc":"2.0","id":11,"method":"ping"}\n')
        stdout = io.StringIO()
        stderr = io.StringIO()

        proxy.run_stdio_loop(url, host, VALID_TOKEN, stdin, stdout, stderr, timeout=5.0)
        self.assertNotIn(VALID_TOKEN, stderr.getvalue())
        self.assertNotIn(VALID_TOKEN, stdout.getvalue())
        self.assertIn("<redacted>", stderr.getvalue())

        # 2) 错误令牌 401 时同样绝不回显
        url_mcp = f"http://127.0.0.1:{self.port}/mcp"
        stdin2 = io.StringIO('{"jsonrpc":"2.0","id":12,"method":"ping"}\n')
        stdout2 = io.StringIO()
        stderr2 = io.StringIO()
        proxy.run_stdio_loop(url_mcp, host, WRONG_TOKEN, stdin2, stdout2, stderr2, timeout=5.0)
        self.assertNotIn(WRONG_TOKEN, stderr2.getvalue())
        self.assertNotIn(WRONG_TOKEN, stdout2.getvalue())
        self.assertIn("401", stderr2.getvalue())

    def test_token_env_and_validation(self) -> None:
        with mock.patch.dict(os.environ, {"CUSTOM_MCP_TOKEN": VALID_TOKEN}, clear=False):
            self.assertEqual(proxy.resolve_token(None, "CUSTOM_MCP_TOKEN"), VALID_TOKEN)

        with self.assertRaises(proxy.ProxyConfigError) as ctx:
            proxy.resolve_token("not-a-valid-hex-secret", "CUSTOM_MCP_TOKEN")
        self.assertNotIn("not-a-valid-hex-secret", str(ctx.exception))

    def test_url_validation_rejects_userinfo_and_bad_scheme(self) -> None:
        with self.assertRaises(proxy.ProxyConfigError):
            proxy.validate_url("ftp://127.0.0.1:18421/mcp")
        with self.assertRaises(proxy.ProxyConfigError):
            proxy.validate_url("http://user:pass@127.0.0.1:18421/mcp")

        normalized, host = proxy.validate_url("http://192.168.1.42:18421/mcp")
        self.assertEqual(normalized, "http://192.168.1.42:18421/mcp")
        self.assertEqual(host, "192.168.1.42:18421")

    def test_setup_adb_forward_builds_expected_command(self) -> None:
        fake_done = mock.Mock(returncode=0, stdout="18421\n", stderr="")
        with mock.patch("subprocess.run", return_value=fake_done) as run_mock:
            url, host = proxy.setup_adb_forward(
                adb_path="adb",
                serial="emulator-5554",
                local_port=18421,
                remote_port=18422,
            )
        self.assertEqual(url, "http://127.0.0.1:18421/mcp")
        self.assertEqual(host, "127.0.0.1:18421")
        args = run_mock.call_args[0][0]
        self.assertEqual(
            args,
            ["adb", "-s", "emulator-5554", "forward", "tcp:18421", "tcp:18422"],
        )


if __name__ == "__main__":
    unittest.main()
