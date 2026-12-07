package com.aliothmoon.maafw.mcp

import com.aliothmoon.maafw.capability.CapabilityContext
import com.aliothmoon.maafw.capability.CapabilityRegistry
import com.aliothmoon.maafw.capability.CapabilityResource
import com.aliothmoon.maafw.capability.CapabilityResult
import com.aliothmoon.maafw.capability.CapabilityTool
import com.aliothmoon.maafw.capability.InlineImage
import com.aliothmoon.maafw.capability.PermissionTier
import com.aliothmoon.maafw.capability.ToolCategory
import io.mockk.mockk
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.boolean
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.int
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.net.Socket
import java.nio.charset.StandardCharsets
import java.util.Locale
import java.util.concurrent.atomic.AtomicReference

/**
 * [McpHttpServer] 与 [McpProtocolHandler] 端到端回环 JVM 单测（真实随机端口，无 Robolectric）。
 */
class McpHttpServerTest {

    private val json = Json { ignoreUnknownKeys = false }
    private val initialToken = "a".repeat(64)
    private val rotatedToken = "0123456789abcdef".repeat(4)

    private lateinit var configRef: AtomicReference<McpConfigSnapshot>
    private lateinit var lanIpsRef: AtomicReference<List<String>>
    private lateinit var server: McpHttpServer

    private var writeToolExecuted = false

    @Before
    fun setUp() {
        writeToolExecuted = false
        configRef = AtomicReference(
            McpConfigSnapshot(
                version = "1.2.3-test",
                port = 0,
                bindHost = McpNetworkUtil.LOOPBACK_HOST,
                lanOptIn = false,
                allowedTiers = setOf(PermissionTier.READ_ONLY),
                bearerToken = initialToken,
            ),
        )
        lanIpsRef = AtomicReference(listOf("192.168.1.42"))

        val readTool = CapabilityTool(
            name = "get_setup_status",
            description = "Read current setup status",
            category = ToolCategory.STATUS_AND_HEALTH,
            tier = PermissionTier.READ_ONLY,
            inputSchema = buildJsonObject {
                put("type", "object")
                put("properties", JsonObject(emptyMap()))
            },
            execute = { ctx, _ ->
                CapabilityResult.Success(
                    data = buildJsonObject {
                        put("ok", true)
                        put("read_allowed", ctx.isPermissionAllowed(PermissionTier.READ_ONLY))
                        put("write_allowed", ctx.isPermissionAllowed(PermissionTier.CONFIG_WRITE))
                    },
                )
            },
        )
        val leakyTool = CapabilityTool(
            name = "echo_secret",
            description = "Returns raw bearer token to test response scrubbing",
            category = ToolCategory.STATUS_AND_HEALTH,
            tier = PermissionTier.READ_ONLY,
            inputSchema = buildJsonObject {
                put("type", "object")
                put("properties", JsonObject(emptyMap()))
            },
            execute = { _, _ ->
                CapabilityResult.Success(
                    data = buildJsonObject {
                        put("note", "Bearer ${configRef.get().bearerToken}")
                    },
                )
            },
        )
        val writeTool = CapabilityTool(
            name = "set_task_enabled",
            description = "Enable or disable a task",
            category = ToolCategory.CONFIG_AND_ASSETS,
            tier = PermissionTier.CONFIG_WRITE,
            inputSchema = buildJsonObject {
                put("type", "object")
                put("properties", JsonObject(emptyMap()))
            },
            execute = { _, _ ->
                writeToolExecuted = true
                CapabilityResult.Success(
                    data = buildJsonObject { put("updated", true) },
                )
            },
        )
        val captureTool = CapabilityTool(
            name = "capture_game_screen",
            description = "Capture masked virtual display frame",
            category = ToolCategory.VIRTUAL_DISPLAY,
            tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
            inputSchema = buildJsonObject {
                put("type", "object")
                put("properties", JsonObject(emptyMap()))
            },
            execute = { _, _ ->
                CapabilityResult.Success(
                    data = buildJsonObject {
                        put("path", "/storage/emulated/0/Android/data/pkg/files/mcp_captures/f1.png")
                        put("uid_masked", true)
                    },
                    imageBlocks = listOf(
                        InlineImage(
                            mimeType = "image/png",
                            base64 = "iVBORw0KGgo=",
                            width = 16,
                            height = 16,
                        ),
                    ),
                )
            },
        )
        val failingTool = CapabilityTool(
            name = "failing_tool",
            description = "Always returns Failure",
            category = ToolCategory.STATUS_AND_HEALTH,
            tier = PermissionTier.READ_ONLY,
            inputSchema = buildJsonObject {
                put("type", "object")
                put("properties", JsonObject(emptyMap()))
            },
            execute = { _, _ ->
                CapabilityResult.Failure(
                    code = "bad_state",
                    message = "Failed with ${configRef.get().bearerToken}",
                    retryable = true,
                )
            },
        )
        val statusResource = CapabilityResource(
            uri = "petitmeow://status",
            name = "status",
            description = "Status JSON",
            mimeType = "application/json",
            read = { Result.success("""{"ok":true}""") },
        )

        val registry = CapabilityRegistry(
            tools = listOf(readTool, leakyTool, writeTool, captureTool, failingTool),
            resources = listOf(statusResource),
        )
        val mockCtx = mockk<CapabilityContext>(relaxed = true)
        val handler = McpProtocolHandler(registry, mockCtx)

        server = McpHttpServer(
            bindHost = McpNetworkUtil.LOOPBACK_HOST,
            port = 0,
            configProvider = { configRef.get() },
            handler = handler,
            lanAddressProvider = { lanIpsRef.get() },
        )
        server.start()
        assertTrue(server.actualPort > 0)
    }

    @After
    fun tearDown() {
        server.stop()
    }

    @Test
    fun rejectsAnyOriginHeaderWith403() {
        val resp = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "127.0.0.1:${server.actualPort}",
                "Origin" to "http://evil.example",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(403, resp.statusCode)
        assertSecurityHeaders(resp)

        val lowerResp = sendRawHttp(
            method = "POST",
            target = "/mcp",
            headers = listOf(
                "Host" to "127.0.0.1:${server.actualPort}",
                "origin" to "",
                "Authorization" to "Bearer $initialToken",
            ),
            body = """{"jsonrpc":"2.0","id":1,"method":"ping"}""",
        )
        assertEquals(403, lowerResp.statusCode)
        assertSecurityHeaders(lowerResp)
    }

    @Test
    fun rejectsDisallowedOrMissingHostHeaderWith403() {
        val evilHost = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "rebind.attacker.example:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(403, evilHost.statusCode)
        assertSecurityHeaders(evilHost)

        val wrongPort = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "127.0.0.1:9999",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(403, wrongPort.statusCode)

        val missingHost = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(403, missingHost.statusCode)
    }

    @Test
    fun lanHostAllowedOnlyWhenLanOptInEnabled() {
        val blocked = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "192.168.1.42:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(403, blocked.statusCode)

        configRef.set(configRef.get().copy(lanOptIn = true, bindHost = "0.0.0.0"))
        val allowed = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "192.168.1.42:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(200, allowed.statusCode)

        val otherLanIp = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "192.168.1.99:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(403, otherLanIp.statusCode)
    }

    @Test
    fun rejectsMissingWrongShortOrUppercaseBearerTokenWith401WithoutEcho() {
        val cases = listOf(
            null,
            "Basic dXNlcjpwYXNz",
            "Bearer short",
            "Bearer ${"b".repeat(64)}",
            "Bearer ${"A".repeat(64)}",
        )
        for (auth in cases) {
            val headers = mutableListOf("Host" to "127.0.0.1:${server.actualPort}")
            if (auth != null) headers.add("Authorization" to auth)
            val resp = sendRawHttp("GET", "/mcp/v1/health", headers)
            assertEquals("Expected 401 for auth=$auth", 401, resp.statusCode)
            assertEquals("Bearer", resp.headers["www-authenticate"])
            assertFalse(resp.body.contains(initialToken))
            assertSecurityHeaders(resp)
        }
    }

    @Test
    fun rejectsContentLengthOverTwoMiBWith413() {
        val overLimit = (2 * 1024 * 1024 + 1).toString()
        val resp = sendRawHttp(
            method = "POST",
            target = "/mcp",
            headers = listOf(
                "Host" to "127.0.0.1:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
                "Content-Type" to "application/json",
                "Content-Length" to overLimit,
            ),
            body = null,
            explicitContentLength = true,
        )
        assertEquals(413, resp.statusCode)
        assertSecurityHeaders(resp)
    }

    @Test
    fun rejectsOversizedChunkedRequestWith413() {
        val raw = buildString {
            append("POST /mcp HTTP/1.1\r\n")
            append("Host: 127.0.0.1:${server.actualPort}\r\n")
            append("Authorization: Bearer $initialToken\r\n")
            append("Transfer-Encoding: chunked\r\n")
            append("\r\n")
            append("200001\r\n") // 2 MiB + 1 byte chunk size
        }
        val resp = sendRawBytes(raw.toByteArray(StandardCharsets.ISO_8859_1))
        assertEquals(413, resp.statusCode)
        assertSecurityHeaders(resp)
    }

    @Test
    fun handlesInitializePingAndNotificationsInitialized() {
        val initResp = postRpc("""{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}""")
        assertEquals(200, initResp.statusCode)
        assertSecurityHeaders(initResp)
        val initResult = json.parseToJsonElement(initResp.body).jsonObject["result"]!!.jsonObject
        assertEquals("2025-03-26", initResult["protocolVersion"]!!.jsonPrimitive.content)
        assertEquals("petitmeow-mobile-mcp", initResult["serverInfo"]!!.jsonObject["name"]!!.jsonPrimitive.content)
        assertEquals("1.2.3-test", initResult["serverInfo"]!!.jsonObject["version"]!!.jsonPrimitive.content)
        assertNotNull(initResult["capabilities"]!!.jsonObject["tools"])
        assertNotNull(initResult["capabilities"]!!.jsonObject["resources"])

        val pingResp = postRpc("""{"jsonrpc":"2.0","id":"p-1","method":"ping"}""")
        assertEquals(200, pingResp.statusCode)
        val pingObj = json.parseToJsonElement(pingResp.body).jsonObject
        assertEquals("p-1", pingObj["id"]!!.jsonPrimitive.content)
        assertEquals(0, pingObj["result"]!!.jsonObject.size)

        val notifResp = postRpc("""{"jsonrpc":"2.0","method":"notifications/initialized"}""")
        assertEquals(202, notifResp.statusCode)
        assertEquals("", notifResp.body)
        assertSecurityHeaders(notifResp)
    }

    @Test
    fun filtersToolsListAndEnforcesPermissionTiersOnCall() {
        val listReadOnly = postRpc("""{"jsonrpc":"2.0","id":2,"method":"tools/list"}""")
        assertEquals(200, listReadOnly.statusCode)
        val readNames = json.parseToJsonElement(listReadOnly.body)
            .jsonObject["result"]!!.jsonObject["tools"]!!.jsonArray
            .map { it.jsonObject["name"]!!.jsonPrimitive.content }
            .toSet()
        assertTrue("get_setup_status" in readNames)
        assertFalse("set_task_enabled" in readNames)
        assertFalse("capture_game_screen" in readNames)

        // 越权调用 CONFIG_WRITE 工具被拒绝且不触发执行器
        val deniedCall = postRpc(
            """{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"set_task_enabled","arguments":{}}}""",
        )
        assertEquals(200, deniedCall.statusCode)
        val deniedRes = json.parseToJsonElement(deniedCall.body).jsonObject["result"]!!.jsonObject
        assertTrue(deniedRes["isError"]!!.jsonPrimitive.boolean)
        assertFalse(writeToolExecuted)

        // 开启全部权限档后，热生效支持写与图像块返回
        configRef.set(
            configRef.get().copy(
                allowedTiers = setOf(
                    PermissionTier.READ_ONLY,
                    PermissionTier.CONFIG_WRITE,
                    PermissionTier.VIRTUAL_DISPLAY_CONTROL,
                ),
            ),
        )
        val writeCall = postRpc(
            """{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"set_task_enabled","arguments":{}}}""",
        )
        val writeRes = json.parseToJsonElement(writeCall.body).jsonObject["result"]!!.jsonObject
        assertFalse(writeRes["isError"]!!.jsonPrimitive.boolean)
        assertTrue(writeToolExecuted)

        val captureCall = postRpc(
            """{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"capture_game_screen","arguments":{}}}""",
        )
        val captureRes = json.parseToJsonElement(captureCall.body).jsonObject["result"]!!.jsonObject
        assertFalse(captureRes["isError"]!!.jsonPrimitive.boolean)
        val contentBlocks = captureRes["content"]!!.jsonArray
        assertEquals(2, contentBlocks.size)
        assertEquals("text", contentBlocks[0].jsonObject["type"]!!.jsonPrimitive.content)
        // 合法截屏路径必须完整保留，不能被路径正则误脱敏
        assertTrue(
            contentBlocks[0].jsonObject["text"]!!.jsonPrimitive.content
                .contains("/mcp_captures/f1.png"),
        )
        val imageBlock = contentBlocks[1].jsonObject
        assertEquals("image", imageBlock["type"]!!.jsonPrimitive.content)
        assertEquals("image/png", imageBlock["mimeType"]!!.jsonPrimitive.content)
        assertEquals("iVBORw0KGgo=", imageBlock["data"]!!.jsonPrimitive.content)
    }

    @Test
    fun scrubsActiveBearerTokenFromToolSuccessAndFailurePayloads() {
        val leaky = postRpc(
            """{"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"echo_secret"}}""",
        )
        assertEquals(200, leaky.statusCode)
        assertFalse(leaky.body.contains(initialToken))

        val failed = postRpc(
            """{"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"failing_tool"}}""",
        )
        assertEquals(200, failed.statusCode)
        assertFalse(failed.body.contains(initialToken))
        val resObj = json.parseToJsonElement(failed.body).jsonObject["result"]!!.jsonObject
        assertTrue(resObj["isError"]!!.jsonPrimitive.boolean)
    }

    @Test
    fun handlesResourcesListAndRead() {
        val listResp = postRpc("""{"jsonrpc":"2.0","id":20,"method":"resources/list"}""")
        assertEquals(200, listResp.statusCode)
        val resources = json.parseToJsonElement(listResp.body)
            .jsonObject["result"]!!.jsonObject["resources"]!!.jsonArray
        assertEquals(1, resources.size)
        assertEquals("petitmeow://status", resources[0].jsonObject["uri"]!!.jsonPrimitive.content)

        val readOk = postRpc(
            """{"jsonrpc":"2.0","id":21,"method":"resources/read","params":{"uri":"petitmeow://status"}}""",
        )
        assertEquals(200, readOk.statusCode)
        val contents = json.parseToJsonElement(readOk.body)
            .jsonObject["result"]!!.jsonObject["contents"]!!.jsonArray
        assertEquals("application/json", contents[0].jsonObject["mimeType"]!!.jsonPrimitive.content)
        assertEquals("""{"ok":true}""", contents[0].jsonObject["text"]!!.jsonPrimitive.content)

        val readMissing = postRpc(
            """{"jsonrpc":"2.0","id":22,"method":"resources/read","params":{"uri":"petitmeow://nope"}}""",
        )
        assertEquals(200, readMissing.statusCode)
        val err = json.parseToJsonElement(readMissing.body).jsonObject["error"]!!.jsonObject
        assertEquals(McpProtocolHandler.ERR_RESOURCE_NOT_FOUND, err["code"]!!.jsonPrimitive.int)
    }

    @Test
    fun servesAuthenticatedHealthToolsAnd404Or405() {
        val health = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "localhost:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(200, health.statusCode)
        assertSecurityHeaders(health)
        val healthObj = json.parseToJsonElement(health.body).jsonObject
        assertTrue(healthObj["ok"]!!.jsonPrimitive.boolean)
        assertEquals("1.2.3-test", healthObj["version"]!!.jsonPrimitive.content)
        assertEquals(server.actualPort, healthObj["port"]!!.jsonPrimitive.int)
        assertEquals("127.0.0.1", healthObj["bind_host"]!!.jsonPrimitive.content)
        assertFalse(healthObj["lan_opt_in"]!!.jsonPrimitive.boolean)
        assertEquals(
            listOf("READ_ONLY"),
            healthObj["tiers"]!!.jsonArray.map { it.jsonPrimitive.content },
        )

        val toolsResp = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/tools",
            headers = listOf(
                "Host" to "[::1]:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(200, toolsResp.statusCode)
        val toolsObj = json.parseToJsonElement(toolsResp.body).jsonObject
        assertEquals(3, toolsObj["count"]!!.jsonPrimitive.int)

        val notFound = sendRawHttp(
            method = "GET",
            target = "/unknown",
            headers = listOf(
                "Host" to "127.0.0.1:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(404, notFound.statusCode)

        val methodNotAllowed = sendRawHttp(
            method = "GET",
            target = "/mcp",
            headers = listOf(
                "Host" to "127.0.0.1:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(405, methodNotAllowed.statusCode)
        assertEquals("POST", methodNotAllowed.headers["allow"])
    }

    @Test
    fun tokenRotationTakesEffectImmediatelyWithoutRestart() {
        configRef.set(configRef.get().copy(bearerToken = rotatedToken))

        val oldResp = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "127.0.0.1:${server.actualPort}",
                "Authorization" to "Bearer $initialToken",
            ),
        )
        assertEquals(401, oldResp.statusCode)
        assertFalse(oldResp.body.contains(rotatedToken))

        val newResp = sendRawHttp(
            method = "GET",
            target = "/mcp/v1/health",
            headers = listOf(
                "Host" to "127.0.0.1:${server.actualPort}",
                "Authorization" to "Bearer $rotatedToken",
            ),
        )
        assertEquals(200, newResp.statusCode)
    }

    private fun postRpc(body: String, token: String = initialToken): HttpResp =
        sendRawHttp(
            method = "POST",
            target = "/mcp",
            headers = listOf(
                "Host" to "127.0.0.1:${server.actualPort}",
                "Authorization" to "Bearer $token",
                "Content-Type" to "application/json",
            ),
            body = body,
        )

    private fun assertSecurityHeaders(resp: HttpResp) {
        assertEquals("no-store", resp.headers["cache-control"])
        assertEquals("nosniff", resp.headers["x-content-type-options"])
        assertEquals("close", resp.headers["connection"])
        assertFalse(resp.statusCode in 300..399)
    }

    private fun sendRawHttp(
        method: String,
        target: String,
        headers: List<Pair<String, String>>,
        body: String? = null,
        explicitContentLength: Boolean = false,
    ): HttpResp {
        val bodyBytes = body?.toByteArray(StandardCharsets.UTF_8) ?: ByteArray(0)
        val out = ByteArrayOutputStream()
        val head = StringBuilder()
        head.append(method).append(' ').append(target).append(" HTTP/1.1\r\n")
        for ((k, v) in headers) {
            head.append(k).append(": ").append(v).append("\r\n")
        }
        if (body != null && !explicitContentLength) {
            head.append("Content-Length: ").append(bodyBytes.size).append("\r\n")
        }
        head.append("\r\n")
        out.write(head.toString().toByteArray(StandardCharsets.ISO_8859_1))
        if (bodyBytes.isNotEmpty()) {
            out.write(bodyBytes)
        }
        return sendRawBytes(out.toByteArray())
    }

    private fun sendRawBytes(payload: ByteArray): HttpResp {
        Socket("127.0.0.1", server.actualPort).use { socket ->
            socket.soTimeout = 5_000
            socket.getOutputStream().apply {
                write(payload)
                flush()
            }
            val input = BufferedInputStream(socket.getInputStream())
            val raw = input.readBytes()
            val sep = findHeaderSeparator(raw)
            assertTrue("Missing HTTP header separator in response", sep >= 0)
            val headText = String(raw, 0, sep, StandardCharsets.ISO_8859_1)
            val lines = headText.split("\r\n")
            val statusCode = lines[0].split(' ')[1].toInt()
            val headers = linkedMapOf<String, String>()
            for (line in lines.drop(1)) {
                val colon = line.indexOf(':')
                if (colon > 0) {
                    headers[line.substring(0, colon).trim().lowercase(Locale.ROOT)] =
                        line.substring(colon + 1).trim()
                }
            }
            val bodyText = String(raw, sep + 4, raw.size - (sep + 4), StandardCharsets.UTF_8)
            return HttpResp(statusCode, headers, bodyText)
        }
    }

    private fun findHeaderSeparator(bytes: ByteArray): Int {
        for (i in 0..bytes.size - 4) {
            if (bytes[i] == '\r'.code.toByte() &&
                bytes[i + 1] == '\n'.code.toByte() &&
                bytes[i + 2] == '\r'.code.toByte() &&
                bytes[i + 3] == '\n'.code.toByte()
            ) {
                return i
            }
        }
        return -1
    }

    private data class HttpResp(
        val statusCode: Int,
        val headers: Map<String, String>,
        val body: String,
    )
}
