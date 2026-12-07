#!/usr/bin/env python3
"""PetitMeow 手机端 MCP 轻量化 stdio <-> Streamable HTTP 代理（纯 Python 3 标准库）。

支持两种接入模式：
1. `--adb-forward`（推荐）：自动执行 `adb [-s <serial>] forward tcp:<local> tcp:<remote>`，
   转发至 `http://127.0.0.1:<local>/mcp`；
2. `--url http://<lan_ip>:<port>/mcp`：在手机端显式开启 LAN opt-in 后直连局域网端口。

安全约束：
- 强制使用 `ProxyHandler({})` 绕过系统/环境变量代理，防止劫持回环或局域网请求；
- 自定义 `HTTPRedirectHandler` 彻底禁止 HTTP 3xx 重定向，防止 `Authorization: Bearer` 泄露；
- 绝不发送 `Origin` 请求头，显式附带 `Host` 与 `Authorization` 不可重定向头；
- 所有 stderr 日志与错误响应均经 `scrub_token()` 脱敏，绝不输出 Bearer Token 明文。
"""

from __future__ import annotations

import argparse
import http.client
import json
import os
import re
import socket
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
from typing import Any, Sequence, TextIO

DEFAULT_PORT = 18421
DEFAULT_TOKEN_ENV = "PETITMEOW_MCP_TOKEN"
DEFAULT_TIMEOUT_SECS = 60.0
MAX_RESPONSE_BYTES = 16 * 1024 * 1024  # 兼容 capture_game_screen 返回 base64 图像块

_TOKEN_RE = re.compile(r"^[0-9a-f]{64}$")
_BEARER_RE = re.compile(r"(Bearer\s+)[0-9a-fA-F]{8,}", re.IGNORECASE)
_HEX64_RE = re.compile(r"\b[0-9a-fA-F]{64}\b")


class ProxyConfigError(ValueError):
    """代理启动参数或令牌格式不合法。"""


class ProxyRedirectError(RuntimeError):
    """远端返回了被禁止的 HTTP 3xx 重定向。"""

    def __init__(self, status_code: int) -> None:
        super().__init__(f"HTTP redirect rejected (status={status_code})")
        self.status_code = status_code


class ProxyHttpError(RuntimeError):
    """远端返回 HTTP 4xx/5xx、超时或网络错误。"""

    def __init__(self, message: str, *, status_code: int | None = None) -> None:
        super().__init__(message)
        self.status_code = status_code


class NoRedirectHandler(urllib.request.HTTPRedirectHandler):
    """彻底禁止 HTTP 3xx 重定向，防止 Bearer Token 被转发到其他主机或端口。"""

    def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: ANN001
        raise urllib.error.HTTPError(
            req.full_url,
            int(code),
            "HTTP redirects are forbidden by petitmeow_mcp_proxy",
            headers,
            fp,
        )


def build_secure_opener() -> urllib.request.OpenerDirector:
    """构造绕过系统代理且禁用 3xx 重定向的 urllib Opener。"""
    return urllib.request.build_opener(
        urllib.request.ProxyHandler({}),
        NoRedirectHandler(),
    )


def scrub_token(text: object, token: str | None = None) -> str:
    """清除文本中的精确令牌、`Bearer <hex>` 及任意 64 位连续十六进制凭据。"""
    out = str(text)
    if token:
        out = out.replace(token, "<redacted>")
    out = _BEARER_RE.sub(r"\1<redacted>", out)
    out = _HEX64_RE.sub("<redacted>", out)
    return out


def validate_port(port: int, name: str) -> int:
    if not isinstance(port, int) or isinstance(port, bool) or not (1 <= port <= 65535):
        raise ProxyConfigError(f"Invalid {name}: expected integer in 1..65535")
    return port


def validate_url(raw_url: str) -> tuple[str, str]:
    """校验目标 MCP URL 并返回 `(normalized_url, host_header)`。"""
    parsed = urllib.parse.urlsplit(raw_url.strip())
    if parsed.scheme not in ("http", "https"):
        raise ProxyConfigError("Target --url must use http:// or https://")
    if parsed.username is not None or parsed.password is not None:
        raise ProxyConfigError("Target --url must not embed userinfo credentials")
    hostname = parsed.hostname
    if not hostname:
        raise ProxyConfigError("Target --url must contain a valid hostname")
    try:
        port = parsed.port
    except ValueError as err:
        raise ProxyConfigError("Target --url contains an invalid port") from err
    if port is None:
        port = 443 if parsed.scheme == "https" else 80
    validate_port(port, "url port")

    formatted_host = f"[{hostname}]" if ":" in hostname else hostname
    host_header = f"{formatted_host}:{port}"
    path = parsed.path or "/mcp"
    normalized = urllib.parse.urlunsplit((parsed.scheme, host_header, path, parsed.query, ""))
    return normalized, host_header


def resolve_token(token_arg: str | None, token_env: str) -> str:
    """从 `--token` 或环境变量读取并校验 64 位小写 hex Bearer Token（报错不回显原值）。"""
    raw = token_arg if token_arg is not None else os.environ.get(token_env)
    if raw is None or not raw.strip():
        raise ProxyConfigError(
            f"Missing MCP bearer token: set environment variable {token_env} or pass --token"
        )
    candidate = raw.strip()
    if not _TOKEN_RE.fullmatch(candidate):
        raise ProxyConfigError(
            "Invalid MCP bearer token format: expected 64 lowercase hexadecimal characters"
        )
    return candidate


def setup_adb_forward(
    adb_path: str,
    serial: str | None,
    local_port: int,
    remote_port: int,
    timeout: float = 15.0,
) -> tuple[str, str]:
    """执行 `adb forward tcp:<local> tcp:<remote>` 并返回本地回环 `/mcp` URL 与 Host 头。"""
    validate_port(local_port, "local-port")
    validate_port(remote_port, "remote-port")
    cmd = [adb_path]
    if serial:
        if any(ord(ch) < 0x20 for ch in serial):
            raise ProxyConfigError("ADB serial contains illegal control characters")
        cmd.extend(["-s", serial])
    cmd.extend(["forward", f"tcp:{local_port}", f"tcp:{remote_port}"])
    try:
        proc = subprocess.run(
            cmd,
            check=False,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
    except OSError as err:
        raise ProxyHttpError(f"Failed to execute adb ({adb_path}): {err}") from err
    except subprocess.TimeoutExpired as err:
        raise ProxyHttpError("adb forward timed out") from err
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip()
        raise ProxyHttpError(
            f"adb forward failed (exit={proc.returncode}): {detail or 'unknown error'}"
        )
    host_header = f"127.0.0.1:{local_port}"
    return f"http://{host_header}/mcp", host_header


def forward_jsonrpc(
    url: str,
    host_header: str,
    token: str,
    payload_bytes: bytes,
    *,
    timeout: float = DEFAULT_TIMEOUT_SECS,
    opener: urllib.request.OpenerDirector | None = None,
) -> tuple[int, bytes]:
    """向手机端 `/mcp` 发送单条 JSON-RPC POST 请求，返回 `(status_code, body_bytes)`。"""
    active_opener = opener if opener is not None else build_secure_opener()
    req = urllib.request.Request(
        url,
        data=payload_bytes,
        headers={
            "Content-Type": "application/json; charset=utf-8",
            "Accept": "application/json",
            "Connection": "close",
        },
        method="POST",
    )
    # 使用 unredirected header，确保即使 opener 被误配置也不会随跳转附带鉴权头；绝不发 Origin
    req.add_unredirected_header("Authorization", f"Bearer {token}")
    req.add_unredirected_header("Host", host_header)

    try:
        with active_opener.open(req, timeout=float(timeout)) as resp:
            status = int(getattr(resp, "status", resp.getcode()))
            if 300 <= status <= 399:
                raise ProxyRedirectError(status)
            body = resp.read(MAX_RESPONSE_BYTES + 1)
            if len(body) > MAX_RESPONSE_BYTES:
                raise ProxyHttpError("Response payload exceeded 16 MiB limit")
            return status, body
    except urllib.error.HTTPError as err:
        code = int(err.code)
        try:
            err_raw = err.read(4096)
        except OSError:
            err_raw = b""
        finally:
            try:
                err.close()
            except OSError:
                pass
        if 300 <= code <= 399:
            raise ProxyRedirectError(code) from None
        snippet = scrub_token(err_raw.decode("utf-8", errors="replace").strip(), token)
        reason = scrub_token(err.reason, token)
        detail = snippet or reason or "http error"
        raise ProxyHttpError(f"HTTP {code}: {detail[:300]}", status_code=code) from None
    except (urllib.error.URLError, http.client.HTTPException, socket.timeout, OSError) as err:
        safe = scrub_token(err, token)
        raise ProxyHttpError(f"Transport error: {safe}") from None


def _write_rpc_error(stdout: TextIO, req_id: Any, code: int, message: str, token: str) -> None:
    envelope = {
        "jsonrpc": "2.0",
        "id": req_id,
        "error": {
            "code": code,
            "message": scrub_token(message, token),
        },
    }
    stdout.write(json.dumps(envelope, ensure_ascii=False, separators=(",", ":")) + "\n")
    stdout.flush()


def run_stdio_loop(
    url: str,
    host_header: str,
    token: str,
    stdin: TextIO,
    stdout: TextIO,
    stderr: TextIO,
    *,
    timeout: float = DEFAULT_TIMEOUT_SECS,
    opener: urllib.request.OpenerDirector | None = None,
) -> int:
    """从 stdin 逐行读取 JSON-RPC 消息并转发至 `/mcp`；202 通知不输出空行，200 输出单行 JSON。"""
    active_opener = opener if opener is not None else build_secure_opener()
    for raw_line in stdin:
        line = raw_line.strip()
        if not line:
            continue

        try:
            parsed = json.loads(line)
        except ValueError as err:
            stderr.write(f"[petitmeow-mcp-proxy] invalid stdin JSON: {scrub_token(err, token)}\n")
            stderr.flush()
            _write_rpc_error(stdout, None, -32700, "Parse error: invalid JSON on stdin", token)
            continue

        is_request = isinstance(parsed, dict) and "id" in parsed
        req_id = parsed["id"] if is_request else None
        payload_bytes = line.encode("utf-8")

        try:
            status, body = forward_jsonrpc(
                url,
                host_header,
                token,
                payload_bytes,
                timeout=timeout,
                opener=active_opener,
            )
        except ProxyRedirectError as err:
            safe_msg = scrub_token(err, token)
            stderr.write(f"[petitmeow-mcp-proxy] {safe_msg}\n")
            stderr.flush()
            if is_request:
                _write_rpc_error(stdout, req_id, -32000, safe_msg, token)
            continue
        except ProxyHttpError as err:
            safe_msg = scrub_token(err, token)
            stderr.write(f"[petitmeow-mcp-proxy] {safe_msg}\n")
            stderr.flush()
            if is_request:
                _write_rpc_error(stdout, req_id, -32000, safe_msg, token)
            continue

        if status == 202:
            # MCP Streamable HTTP 通知响应：严禁向 stdout 输出空行
            continue
        if status == 200:
            text = body.decode("utf-8", errors="replace").strip()
            if not text:
                continue
            try:
                obj = json.loads(text)
                single_line = json.dumps(obj, ensure_ascii=False, separators=(",", ":"))
            except ValueError:
                single_line = " ".join(text.splitlines())
            stdout.write(scrub_token(single_line, token) + "\n")
            stdout.flush()
            continue

        safe_msg = f"Unexpected HTTP status {status}"
        stderr.write(f"[petitmeow-mcp-proxy] {safe_msg}\n")
        stderr.flush()
        if is_request:
            _write_rpc_error(stdout, req_id, -32000, safe_msg, token)

    return 0


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Lightweight stdio proxy for PetitMeow mobile Streamable HTTP MCP server."
    )
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument(
        "--adb-forward",
        action="store_true",
        help="Run 'adb forward tcp:<local> tcp:<remote>' and connect to 127.0.0.1.",
    )
    mode.add_argument(
        "--url",
        help="Direct MCP endpoint URL (e.g. http://192.168.1.42:18421/mcp).",
    )
    parser.add_argument(
        "--adb-path",
        default="adb",
        help="Path to adb executable when using --adb-forward (default: adb).",
    )
    parser.add_argument(
        "--serial",
        default=None,
        help="Optional adb device serial (-s) when using --adb-forward.",
    )
    parser.add_argument(
        "--local-port",
        type=int,
        default=DEFAULT_PORT,
        help=f"Local forwarded TCP port (default: {DEFAULT_PORT}).",
    )
    parser.add_argument(
        "--remote-port",
        type=int,
        default=DEFAULT_PORT,
        help=f"Remote mobile MCP TCP port (default: {DEFAULT_PORT}).",
    )
    parser.add_argument(
        "--token-env",
        default=DEFAULT_TOKEN_ENV,
        help=f"Environment variable holding the 64-hex bearer token (default: {DEFAULT_TOKEN_ENV}).",
    )
    parser.add_argument(
        "--token",
        default=None,
        help="Explicit 64-hex bearer token (overrides --token-env; prefer env var in configs).",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=DEFAULT_TIMEOUT_SECS,
        help=f"Per-request HTTP timeout in seconds (default: {DEFAULT_TIMEOUT_SECS}).",
    )
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    # 保证 Windows 管道下 UTF-8 中文与 LF 行尾稳定
    if hasattr(sys.stdin, "reconfigure"):
        sys.stdin.reconfigure(encoding="utf-8")
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    if hasattr(sys.stderr, "reconfigure"):
        sys.stderr.reconfigure(encoding="utf-8")

    parser = build_arg_parser()
    args = parser.parse_args(argv)
    if args.timeout <= 0:
        sys.stderr.write("[petitmeow-mcp-proxy] --timeout must be positive\n")
        return 2

    token: str | None = None
    try:
        token = resolve_token(args.token, args.token_env)
        if args.adb_forward:
            url, host_header = setup_adb_forward(
                adb_path=args.adb_path,
                serial=args.serial,
                local_port=args.local_port,
                remote_port=args.remote_port,
            )
        else:
            url, host_header = validate_url(args.url)
    except (ProxyConfigError, ProxyHttpError) as err:
        sys.stderr.write(f"[petitmeow-mcp-proxy] {scrub_token(err, token or args.token)}\n")
        return 2

    return run_stdio_loop(
        url=url,
        host_header=host_header,
        token=token,
        stdin=sys.stdin,
        stdout=sys.stdout,
        stderr=sys.stderr,
        timeout=args.timeout,
    )


if __name__ == "__main__":
    raise SystemExit(main())
