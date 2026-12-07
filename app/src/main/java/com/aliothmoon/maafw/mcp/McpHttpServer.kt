package com.aliothmoon.maafw.mcp

import kotlinx.coroutines.runBlocking
import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketException
import java.net.SocketTimeoutException
import java.nio.charset.StandardCharsets
import java.util.Locale
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.ThreadFactory
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

/**
 * 零第三方依赖的纯 JDK [ServerSocket] 本地 MCP Streamable HTTP 服务器。
 *
 * 选型原因见冻结契约 §1.2：不增加 APK 体积与开源许可负担，并可精准控制原始 HTTP 头顺序校验：
 * 1. 拒绝任意携带 `Origin` 请求头（403，防 DNS Rebinding / CSRF）；
 * 2. 强制 `Host` 白名单校验（403；默认仅回环，仅 `lanOptIn=true` 放行本机活跃非回环 IPv4）；
 * 3. 常量时间 `Authorization: Bearer <64-hex>` 校验（401 + `WWW-Authenticate: Bearer`，绝不回显令牌）；
 * 4. 请求头上限 16 KiB、请求体上限 2 MiB（413）；`SO_TIMEOUT = 15s` 防慢速连接耗尽；
 * 5. 禁止 3xx 重定向，所有响应强制附带 `Cache-Control: no-store`、`X-Content-Type-Options: nosniff`、`Connection: close`。
 */
class McpHttpServer(
    private val bindHost: String,
    private val port: Int,
    private val configProvider: () -> McpConfigSnapshot,
    private val handler: McpProtocolHandler,
    private val lanAddressProvider: () -> List<String> = McpNetworkUtil::enumerateLanIpv4Addresses,
    private val onRequestCompleted: (() -> Unit)? = null,
    private val socketTimeoutMs: Int = DEFAULT_SO_TIMEOUT_MS,
    private val maxHeaderBytes: Int = MAX_HEADER_BYTES,
    private val maxBodyBytes: Int = MAX_BODY_BYTES,
    private val logger: (String, Throwable?) -> Unit = { _, _ -> },
) {
    private val running = AtomicBoolean(false)
    private val lock = Any()

    @Volatile
    private var serverSocket: ServerSocket? = null

    @Volatile
    private var acceptThread: Thread? = null

    @Volatile
    private var workerPool: ThreadPoolExecutor? = null

    @Volatile
    var actualPort: Int = if (port > 0) port else 0
        private set

    val isRunning: Boolean
        get() = running.get()

    /**
     * 绑定监听套接字并启动 accept 循环；`port == 0` 仅用于测试自动分配临时端口。
     * @throws IOException 端口被占用或绑定失败时抛出，内部资源保证清理。
     */
    fun start() {
        require(port == 0 || McpNetworkUtil.isValidPort(port)) {
            "MCP server port must be 0 or in ${McpNetworkUtil.MIN_PORT}..${McpNetworkUtil.MAX_PORT}, got $port"
        }
        synchronized(lock) {
            if (running.get()) return
            val socket = ServerSocket()
            try {
                socket.reuseAddress = true
                val address = InetAddress.getByName(bindHost)
                socket.bind(InetSocketAddress(address, port), ACCEPT_BACKLOG)
                actualPort = socket.localPort
            } catch (e: IOException) {
                runCatching { socket.close() }
                throw e
            }

            val threadSeq = AtomicInteger(1)
            val pool = ThreadPoolExecutor(
                CORE_WORKERS,
                MAX_WORKERS,
                WORKER_KEEP_ALIVE_SECONDS,
                TimeUnit.SECONDS,
                ArrayBlockingQueue(MAX_QUEUED_CONNECTIONS),
                ThreadFactory { r ->
                    Thread(r, "mcp-http-worker-${threadSeq.getAndIncrement()}").apply {
                        isDaemon = true
                    }
                },
            )
            serverSocket = socket
            workerPool = pool
            running.set(true)

            val acceptor = Thread({ acceptLoop(socket, pool) }, "mcp-http-accept-$actualPort").apply {
                isDaemon = true
            }
            acceptThread = acceptor
            acceptor.start()
        }
    }

    /** 幂等停服并释放套接字与线程池。 */
    fun stop() {
        val socketToClose: ServerSocket?
        val poolToStop: ThreadPoolExecutor?
        val acceptorToJoin: Thread?
        synchronized(lock) {
            running.set(false)
            socketToClose = serverSocket
            serverSocket = null
            poolToStop = workerPool
            workerPool = null
            acceptorToJoin = acceptThread
            acceptThread = null
        }
        runCatching { socketToClose?.close() }
        poolToStop?.shutdownNow()
        if (acceptorToJoin != null && acceptorToJoin !== Thread.currentThread()) {
            runCatching { acceptorToJoin.join(SHUTDOWN_JOIN_MS) }
        }
        runCatching { poolToStop?.awaitTermination(SHUTDOWN_JOIN_MS, TimeUnit.MILLISECONDS) }
    }

    private fun acceptLoop(socket: ServerSocket, pool: ThreadPoolExecutor) {
        while (running.get() && !socket.isClosed) {
            val client = try {
                socket.accept()
            } catch (e: SocketException) {
                if (running.get()) {
                    logger("MCP accept socket error: ${e.message}", e)
                }
                break
            } catch (e: IOException) {
                if (running.get()) {
                    logger("MCP accept IO error: ${e.message}", e)
                }
                continue
            }

            try {
                pool.execute { handleConnection(client) }
            } catch (_: RejectedExecutionException) {
                // 队列满时立即拒绝，避免慢连接堆积耗尽内存
                runCatching {
                    client.soTimeout = FAST_REJECT_TIMEOUT_MS
                    writeResponse(
                        client.getOutputStream(),
                        503,
                        "Service Unavailable",
                        """{"error":"server_busy"}""",
                    )
                }
                runCatching { client.close() }
            }
        }
    }

    private fun handleConnection(socket: Socket) {
        socket.use { client ->
            try {
                client.soTimeout = socketTimeoutMs
                client.tcpNoDelay = true
                val input = BufferedInputStream(client.getInputStream(), IO_BUFFER_SIZE)
                val output = client.getOutputStream()

                val parsed = when (val result = readRequestHead(input)) {
                    is HeadReadResult.Success -> result.head
                    is HeadReadResult.Error -> {
                        writeResponse(output, result.statusCode, result.reason, result.bodyJson)
                        return
                    }
                    HeadReadResult.Empty -> return
                }

                // 门禁 1：拒绝任意携带 Origin 请求头的请求（不区分大小写，防 DNS Rebinding / CSRF）
                if (parsed.hasHeader("origin")) {
                    writeResponse(output, 403, "Forbidden", """{"error":"origin_forbidden"}""")
                    return
                }

                // 门禁 2：Host 请求头严格白名单校验（重复 Host 视为畸形请求）
                val snapshot = configProvider().copy(port = actualPort)
                val hostValues = parsed.headers["host"].orEmpty()
                if (hostValues.size > 1) {
                    writeResponse(output, 400, "Bad Request", """{"error":"duplicate_host"}""")
                    return
                }
                val hostHeader = hostValues.firstOrNull()?.trim()?.lowercase(Locale.ROOT)
                if (hostHeader.isNullOrEmpty() || !isAllowedHostHeader(hostHeader, snapshot)) {
                    writeResponse(output, 403, "Forbidden", """{"error":"host_forbidden"}""")
                    return
                }

                // 门禁 3：Authorization: Bearer <64-hex> 常量时间校验（绝不回显令牌）
                val authValues = parsed.headers["authorization"].orEmpty()
                val bearerCandidate = if (authValues.size == 1) {
                    extractBearerToken(authValues[0])
                } else {
                    null
                }
                if (!McpTokenCodec.constantTimeEquals(snapshot.bearerToken, bearerCandidate)) {
                    writeResponse(
                        output,
                        401,
                        "Unauthorized",
                        """{"error":"unauthorized"}""",
                        extraHeaders = mapOf("WWW-Authenticate" to "Bearer"),
                    )
                    return
                }

                // 门禁 4：请求走私防护与请求体长度预检（2 MiB 上限）
                val bodySpec = when (val spec = parseBodyFraming(parsed)) {
                    is BodyFramingResult.Ok -> spec
                    is BodyFramingResult.Error -> {
                        writeResponse(output, spec.statusCode, spec.reason, spec.bodyJson)
                        return
                    }
                }

                // 路径规范校验（剥离 query string；拒绝控制字符或目录穿越片段）
                val path = extractSafePath(parsed.target)
                if (path == null) {
                    writeResponse(output, 400, "Bad Request", """{"error":"invalid_target"}""")
                    return
                }

                val outcome = dispatch(parsed.method, path, bodySpec, input, snapshot)
                onRequestCompleted?.invoke()
                writeResponse(
                    output = output,
                    statusCode = outcome.statusCode,
                    reason = outcome.reason,
                    bodyJson = outcome.bodyJson,
                    extraHeaders = outcome.extraHeaders,
                )
            } catch (_: SocketTimeoutException) {
                runCatching {
                    writeResponse(client.getOutputStream(), 408, "Request Timeout", """{"error":"request_timeout"}""")
                }
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
            } catch (e: IOException) {
                if (running.get()) {
                    val activeToken = runCatching { configProvider().bearerToken }.getOrNull()
                    val safeMsg = McpTokenCodec.scrubToken(e.message ?: "io_error", activeToken)
                    logger("MCP connection closed with IO error: $safeMsg", null)
                }
            } catch (e: Exception) {
                val activeToken = runCatching { configProvider().bearerToken }.getOrNull()
                val safeMsg = McpTokenCodec.scrubToken(e.message ?: e.javaClass.simpleName, activeToken)
                logger("MCP unexpected handler error: $safeMsg", null)
                runCatching {
                    writeResponse(
                        client.getOutputStream(),
                        500,
                        "Internal Server Error",
                        """{"error":"internal_error"}""",
                    )
                }
            }
        }
    }

    private fun dispatch(
        method: String,
        path: String,
        bodySpec: BodyFramingResult.Ok,
        input: InputStream,
        snapshot: McpConfigSnapshot,
    ): McpHttpOutcome = when (path) {
        PATH_MCP -> {
            if (method != "POST") {
                McpHttpOutcome(
                    statusCode = 405,
                    reason = "Method Not Allowed",
                    bodyJson = """{"error":"method_not_allowed"}""",
                    extraHeaders = mapOf("Allow" to "POST"),
                )
            } else {
                when (val body = readRequestBody(input, bodySpec)) {
                    is BodyReadResult.Success -> runBlocking {
                        handler.handleMcpPost(body.text, snapshot)
                    }
                    is BodyReadResult.Error -> McpHttpOutcome(
                        statusCode = body.statusCode,
                        reason = body.reason,
                        bodyJson = body.bodyJson,
                    )
                }
            }
        }
        PATH_HEALTH -> {
            if (method != "GET") {
                McpHttpOutcome(
                    statusCode = 405,
                    reason = "Method Not Allowed",
                    bodyJson = """{"error":"method_not_allowed"}""",
                    extraHeaders = mapOf("Allow" to "GET"),
                )
            } else {
                handler.handleHealth(snapshot)
            }
        }
        PATH_TOOLS -> {
            if (method != "GET") {
                McpHttpOutcome(
                    statusCode = 405,
                    reason = "Method Not Allowed",
                    bodyJson = """{"error":"method_not_allowed"}""",
                    extraHeaders = mapOf("Allow" to "GET"),
                )
            } else {
                handler.handleToolsSummary(snapshot)
            }
        }
        else -> McpHttpOutcome(404, "Not Found", """{"error":"not_found"}""")
    }

    private fun isAllowedHostHeader(hostLower: String, snapshot: McpConfigSnapshot): Boolean {
        val port = actualPort
        if (hostLower == "127.0.0.1:$port" ||
            hostLower == "localhost:$port" ||
            hostLower == "[::1]:$port"
        ) {
            return true
        }
        if (!snapshot.lanOptIn) return false
        return lanAddressProvider().any { ip ->
            hostLower == "${ip.lowercase(Locale.ROOT)}:$port"
        }
    }

    private fun extractBearerToken(headerValue: String): String? {
        val trimmed = headerValue.trim()
        if (trimmed.length != BEARER_PREFIX.length + McpTokenCodec.TOKEN_HEX_LENGTH) return null
        if (!trimmed.regionMatches(0, BEARER_PREFIX, 0, BEARER_PREFIX.length, ignoreCase = true)) {
            return null
        }
        return trimmed.substring(BEARER_PREFIX.length)
    }

    private fun extractSafePath(rawTarget: String): String? {
        if (!rawTarget.startsWith("/")) return null
        val qIdx = rawTarget.indexOf('?')
        val path = if (qIdx >= 0) rawTarget.substring(0, qIdx) else rawTarget
        if (path.contains('\\') || path.contains("..")) return null
        for (ch in path) {
            if (ch.code < 0x20 || ch.code == 0x7F) return null
        }
        return path
    }

    private fun parseBodyFraming(head: RequestHead): BodyFramingResult {
        val transferEncodings = head.headers["transfer-encoding"].orEmpty()
        val contentLengths = head.headers["content-length"].orEmpty()

        // 同时出现 TE 与 CL 是经典 HTTP Request Smuggling 向量，直接拒绝
        if (transferEncodings.isNotEmpty() && contentLengths.isNotEmpty()) {
            return BodyFramingResult.Error(400, "Bad Request", """{"error":"ambiguous_framing"}""")
        }

        if (transferEncodings.isNotEmpty()) {
            val normalized = transferEncodings
                .flatMap { it.split(',') }
                .map { it.trim().lowercase(Locale.ROOT) }
                .filter { it.isNotEmpty() }
            if (normalized != listOf("chunked")) {
                return BodyFramingResult.Error(
                    501,
                    "Not Implemented",
                    """{"error":"unsupported_transfer_encoding"}""",
                )
            }
            return BodyFramingResult.Ok(chunked = true, contentLength = -1L)
        }

        if (contentLengths.isEmpty()) {
            return BodyFramingResult.Ok(chunked = false, contentLength = 0L)
        }

        var resolved: Long? = null
        for (raw in contentLengths) {
            val trimmed = raw.trim()
            if (trimmed.isEmpty() || !trimmed.all { it in '0'..'9' }) {
                return BodyFramingResult.Error(400, "Bad Request", """{"error":"invalid_content_length"}""")
            }
            val parsed = trimmed.toLongOrNull()
                ?: return BodyFramingResult.Error(413, "Payload Too Large", """{"error":"payload_too_large"}""")
            if (resolved != null && resolved != parsed) {
                return BodyFramingResult.Error(400, "Bad Request", """{"error":"conflicting_content_length"}""")
            }
            resolved = parsed
        }
        val length = resolved ?: 0L
        if (length > maxBodyBytes.toLong()) {
            return BodyFramingResult.Error(413, "Payload Too Large", """{"error":"payload_too_large"}""")
        }
        return BodyFramingResult.Ok(chunked = false, contentLength = length)
    }

    private fun readRequestHead(input: InputStream): HeadReadResult {
        val counter = ByteCounter(maxHeaderBytes)
        val requestLine = try {
            readAsciiLine(input, counter)
        } catch (_: HeaderTooLargeException) {
            return HeadReadResult.Error(
                431,
                "Request Header Fields Too Large",
                """{"error":"header_too_large"}""",
            )
        } ?: return HeadReadResult.Empty

        val parts = requestLine.split(' ')
        if (parts.size != 3 ||
            parts[0].isEmpty() ||
            parts[1].isEmpty() ||
            !parts[2].startsWith("HTTP/1.")
        ) {
            return HeadReadResult.Error(400, "Bad Request", """{"error":"invalid_request_line"}""")
        }

        val headers = linkedMapOf<String, MutableList<String>>()
        var headerCount = 0
        while (true) {
            val line = try {
                readAsciiLine(input, counter)
            } catch (_: HeaderTooLargeException) {
                return HeadReadResult.Error(
                    431,
                    "Request Header Fields Too Large",
                    """{"error":"header_too_large"}""",
                )
            } ?: return HeadReadResult.Error(400, "Bad Request", """{"error":"truncated_headers"}""")

            if (line.isEmpty()) break
            headerCount++
            if (headerCount > MAX_HEADER_COUNT) {
                return HeadReadResult.Error(
                    431,
                    "Request Header Fields Too Large",
                    """{"error":"too_many_headers"}""",
                )
            }
            val colon = line.indexOf(':')
            if (colon <= 0) {
                return HeadReadResult.Error(400, "Bad Request", """{"error":"malformed_header"}""")
            }
            val name = line.substring(0, colon)
            if (name.any { it.isWhitespace() }) {
                return HeadReadResult.Error(400, "Bad Request", """{"error":"malformed_header_name"}""")
            }
            val normalizedName = name.lowercase(Locale.ROOT)
            val value = line.substring(colon + 1).trim()
            headers.getOrPut(normalizedName) { mutableListOf() }.add(value)
        }

        return HeadReadResult.Success(
            RequestHead(
                method = parts[0],
                target = parts[1],
                headers = headers,
            ),
        )
    }

    private fun readRequestBody(input: InputStream, spec: BodyFramingResult.Ok): BodyReadResult {
        if (!spec.chunked) {
            val len = spec.contentLength.toInt()
            if (len == 0) return BodyReadResult.Success("")
            val buf = ByteArray(len)
            var offset = 0
            while (offset < len) {
                val read = input.read(buf, offset, len - offset)
                if (read < 0) {
                    return BodyReadResult.Error(400, "Bad Request", """{"error":"truncated_body"}""")
                }
                offset += read
            }
            return BodyReadResult.Success(String(buf, StandardCharsets.UTF_8))
        }
        return readChunkedBody(input)
    }

    private fun readChunkedBody(input: InputStream): BodyReadResult {
        val out = ByteArrayOutputStream()
        val metaCounter = ByteCounter(maxHeaderBytes)
        var total = 0
        val scratch = ByteArray(IO_BUFFER_SIZE)
        while (true) {
            val sizeLine = try {
                readAsciiLine(input, metaCounter)
            } catch (_: HeaderTooLargeException) {
                return BodyReadResult.Error(413, "Payload Too Large", """{"error":"payload_too_large"}""")
            } ?: return BodyReadResult.Error(400, "Bad Request", """{"error":"truncated_chunk"}""")

            val semi = sizeLine.indexOf(';')
            val hexPart = (if (semi >= 0) sizeLine.substring(0, semi) else sizeLine).trim()
            if (hexPart.isEmpty() || !hexPart.all { it in '0'..'9' || it in 'a'..'f' || it in 'A'..'F' }) {
                return BodyReadResult.Error(400, "Bad Request", """{"error":"invalid_chunk_size"}""")
            }
            val chunkSize = hexPart.toLongOrNull(16)
                ?: return BodyReadResult.Error(413, "Payload Too Large", """{"error":"payload_too_large"}""")
            if (chunkSize == 0L) {
                // 跳过可选 trailers 直到空行
                while (true) {
                    val trailer = try {
                        readAsciiLine(input, metaCounter)
                    } catch (_: HeaderTooLargeException) {
                        return BodyReadResult.Error(431, "Request Header Fields Too Large", """{"error":"trailer_too_large"}""")
                    } ?: break
                    if (trailer.isEmpty()) break
                }
                return BodyReadResult.Success(out.toString(StandardCharsets.UTF_8.name()))
            }
            if (chunkSize > (maxBodyBytes - total).toLong()) {
                return BodyReadResult.Error(413, "Payload Too Large", """{"error":"payload_too_large"}""")
            }
            var remaining = chunkSize.toInt()
            while (remaining > 0) {
                val read = input.read(scratch, 0, minOf(remaining, scratch.size))
                if (read < 0) {
                    return BodyReadResult.Error(400, "Bad Request", """{"error":"truncated_chunk"}""")
                }
                out.write(scratch, 0, read)
                remaining -= read
                total += read
            }
            // 读取 chunk 尾部 CRLF
            val cr = input.read()
            if (cr == '\r'.code) {
                val lf = input.read()
                if (lf != '\n'.code) {
                    return BodyReadResult.Error(400, "Bad Request", """{"error":"invalid_chunk_terminator"}""")
                }
            } else if (cr != '\n'.code) {
                return BodyReadResult.Error(400, "Bad Request", """{"error":"invalid_chunk_terminator"}""")
            }
        }
    }

    private fun readAsciiLine(input: InputStream, counter: ByteCounter): String? {
        val buf = ByteArrayOutputStream(128)
        while (true) {
            val b = input.read()
            if (b < 0) {
                return if (buf.size() == 0) null else throw EOFException("Unexpected EOF")
            }
            counter.consumeOne()
            if (b == '\n'.code) {
                val bytes = buf.toByteArray()
                val end = if (bytes.isNotEmpty() && bytes[bytes.size - 1] == '\r'.code.toByte()) {
                    bytes.size - 1
                } else {
                    bytes.size
                }
                return String(bytes, 0, end, StandardCharsets.ISO_8859_1)
            }
            buf.write(b)
        }
    }

    private fun writeResponse(
        output: OutputStream,
        statusCode: Int,
        reason: String,
        bodyJson: String?,
        extraHeaders: Map<String, String> = emptyMap(),
    ) {
        // 硬性禁止任何 3xx 重定向响应，杜绝 Bearer Token 随重定向泄露
        check(statusCode !in 300..399) { "HTTP 3xx redirects are strictly forbidden: $statusCode" }
        val bodyBytes = bodyJson?.toByteArray(StandardCharsets.UTF_8) ?: EMPTY_BYTES
        val headerBuilder = StringBuilder(256)
        headerBuilder.append("HTTP/1.1 ").append(statusCode).append(' ').append(reason).append("\r\n")
        if (bodyJson != null) {
            headerBuilder.append("Content-Type: application/json; charset=utf-8\r\n")
        }
        headerBuilder.append("Content-Length: ").append(bodyBytes.size).append("\r\n")
        headerBuilder.append("Cache-Control: no-store\r\n")
        headerBuilder.append("X-Content-Type-Options: nosniff\r\n")
        headerBuilder.append("Connection: close\r\n")
        for ((k, v) in extraHeaders) {
            val safeKey = k.replace("\r", "").replace("\n", "")
            val safeVal = v.replace("\r", "").replace("\n", "")
            headerBuilder.append(safeKey).append(": ").append(safeVal).append("\r\n")
        }
        headerBuilder.append("\r\n")
        output.write(headerBuilder.toString().toByteArray(StandardCharsets.ISO_8859_1))
        if (bodyBytes.isNotEmpty()) {
            output.write(bodyBytes)
        }
        output.flush()
    }

    private class HeaderTooLargeException : Exception()

    private class ByteCounter(private val limit: Int) {
        private var seen: Int = 0
        fun consumeOne() {
            seen++
            if (seen > limit) throw HeaderTooLargeException()
        }
    }

    private data class RequestHead(
        val method: String,
        val target: String,
        val headers: Map<String, List<String>>,
    ) {
        fun hasHeader(nameLower: String): Boolean = headers.containsKey(nameLower)
    }

    private sealed interface HeadReadResult {
        data class Success(val head: RequestHead) : HeadReadResult
        data class Error(val statusCode: Int, val reason: String, val bodyJson: String) : HeadReadResult
        data object Empty : HeadReadResult
    }

    private sealed interface BodyFramingResult {
        data class Ok(val chunked: Boolean, val contentLength: Long) : BodyFramingResult
        data class Error(val statusCode: Int, val reason: String, val bodyJson: String) : BodyFramingResult
    }

    private sealed interface BodyReadResult {
        data class Success(val text: String) : BodyReadResult
        data class Error(val statusCode: Int, val reason: String, val bodyJson: String) : BodyReadResult
    }

    companion object {
        const val PATH_MCP: String = "/mcp"
        const val PATH_HEALTH: String = "/mcp/v1/health"
        const val PATH_TOOLS: String = "/mcp/v1/tools"

        const val DEFAULT_SO_TIMEOUT_MS: Int = 15_000
        const val MAX_HEADER_BYTES: Int = 16 * 1024
        const val MAX_BODY_BYTES: Int = 2 * 1024 * 1024

        private const val BEARER_PREFIX = "Bearer "
        private const val MAX_HEADER_COUNT = 128
        private const val ACCEPT_BACKLOG = 32
        private const val CORE_WORKERS = 2
        private const val MAX_WORKERS = 8
        private const val WORKER_KEEP_ALIVE_SECONDS = 30L
        private const val MAX_QUEUED_CONNECTIONS = 32
        private const val IO_BUFFER_SIZE = 8 * 1024
        private const val FAST_REJECT_TIMEOUT_MS = 2_000
        private const val SHUTDOWN_JOIN_MS = 1_500L
        private val EMPTY_BYTES = ByteArray(0)
    }
}
