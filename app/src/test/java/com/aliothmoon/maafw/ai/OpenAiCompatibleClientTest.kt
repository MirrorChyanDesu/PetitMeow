package com.aliothmoon.maafw.ai

import com.sun.net.httpserver.HttpServer
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import okhttp3.OkHttpClient
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.net.InetAddress
import java.net.InetSocketAddress
import java.nio.charset.StandardCharsets
import java.time.LocalDate
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

class OpenAiCompatibleClientTest {

    private lateinit var server: HttpServer
    private lateinit var baseUrl: String
    private val leakedHits = AtomicInteger(0)
    private val lastAuthHeader = AtomicReference<String?>(null)
    private val lastRequestBody = AtomicReference<String?>(null)

    private val testApiKey = "sk-test-fake-loopback-secret-99887766"

    @Before
    fun setUp() {
        server = HttpServer.create(InetSocketAddress(InetAddress.getByName("127.0.0.1"), 0), 0)
        server.createContext("/leaked") { exchange ->
            leakedHits.incrementAndGet()
            val body = """{"error":"should never reach redirect target"}""".toByteArray(StandardCharsets.UTF_8)
            exchange.sendResponseHeaders(200, body.size.toLong())
            exchange.responseBody.use { it.write(body) }
        }
        server.start()
        baseUrl = "http://127.0.0.1:${server.address.port}/v1"
    }

    @After
    fun tearDown() {
        server.stop(0)
    }

    private fun createEnv(
        enableMaster: Boolean = true,
        dailyLimit: Int = 10,
        textModel: String = "gpt-test",
        customBaseUrl: String = baseUrl,
    ): Triple<AiSettingsStore, DailyQuotaTracker, OpenAiCompatibleClient> {
        val prefs = InMemorySharedPreferences()
        val store = AiSettingsStore(prefs, JvmAesGcmSecretCipher())
        if (enableMaster) {
            store.acceptConsentAndEnable()
        }
        store.updateBaseUrl(customBaseUrl)
        store.saveApiKey(testApiKey)
        store.setTextModel(textModel)
        store.setDailyCallLimit(dailyLimit)
        val quota = DailyQuotaTracker(prefs) { LocalDate.of(2026, 12, 7) }
        // 刻意在 baseHttpClient 上开启 followRedirects(true)，验证派生客户端强制覆盖为 false
        val baseOkHttp = OkHttpClient.Builder()
            .followRedirects(true)
            .followSslRedirects(true)
            .build()
        return Triple(store, quota, OpenAiCompatibleClient(baseOkHttp, store, quota))
    }

    @Test
    fun `chatCompletion blocks 3xx redirects and never forwards Authorization header`() = runBlocking {
        for (status in listOf(301, 302, 307, 308)) {
            leakedHits.set(0)
            val path = "/redir$status/chat/completions"
            server.createContext(path) { exchange ->
                exchange.responseHeaders.add("Location", "http://127.0.0.1:${server.address.port}/leaked")
                exchange.sendResponseHeaders(status, -1)
                exchange.close()
            }
            val (_, _, client) = createEnv(
                customBaseUrl = "http://127.0.0.1:${server.address.port}/redir$status",
            )
            val result = client.chatCompletion(
                AiChatRequest(
                    model = "gpt-test",
                    messages = listOf(AiChatMessage(AiMessageRole.USER, content = "hello")),
                ),
            )
            assertTrue("Expected Failure for HTTP $status", result is AiClientResult.Failure)
            val err = (result as AiClientResult.Failure).error
            assertEquals(AiClientError.RedirectBlocked(status), err)
            assertEquals("Redirect target must never be hit for HTTP $status", 0, leakedHits.get())
        }
    }

    @Test
    fun `chatCompletion sends tools and multimodal image_url and parses tool_calls`() = runBlocking {
        server.createContext("/v1/chat/completions") { exchange ->
            lastAuthHeader.set(exchange.requestHeaders.getFirst("Authorization"))
            lastRequestBody.set(exchange.requestBody.readBytes().toString(StandardCharsets.UTF_8))
            val resp = """
                {
                  "id": "chatcmpl-1",
                  "model": "gpt-test-2026",
                  "choices": [{
                    "index": 0,
                    "finish_reason": "tool_calls",
                    "message": {
                      "role": "assistant",
                      "content": "Checking status.",
                      "tool_calls": [{
                        "id": "call_1",
                        "type": "function",
                        "function": {
                          "name": "get_setup_status",
                          "arguments": "{}"
                        }
                      }]
                    }
                  }],
                  "usage": {"prompt_tokens": 10, "completion_tokens": 5, "total_tokens": 15}
                }
            """.trimIndent().toByteArray(StandardCharsets.UTF_8)
            exchange.responseHeaders.add("Content-Type", "application/json")
            exchange.sendResponseHeaders(200, resp.size.toLong())
            exchange.responseBody.use { it.write(resp) }
        }

        val (_, quota, client) = createEnv()
        val result = client.chatCompletion(
            AiChatRequest(
                model = "gpt-test",
                messages = listOf(
                    AiChatMessage(
                        role = AiMessageRole.USER,
                        parts = listOf(
                            AiContentPart.Text("inspect frame"),
                            AiContentPart.ImageDataUrl("image/jpeg", "AQID"),
                        ),
                    ),
                ),
                tools = listOf(
                    AiToolDefinition(
                        name = "get_setup_status",
                        description = "Read setup status",
                        parametersSchema = buildJsonObject { put("type", "object") },
                    ),
                ),
            ),
        )

        assertTrue(result is AiClientResult.Success)
        val ok = (result as AiClientResult.Success).value
        assertEquals("Bearer $testApiKey", lastAuthHeader.get())
        assertEquals("gpt-test-2026", ok.model)
        assertEquals("Checking status.", ok.content)
        assertEquals(1, ok.toolCalls.size)
        assertEquals("get_setup_status", ok.toolCalls[0].name)
        assertEquals(15, ok.usage?.totalTokens)
        assertEquals(1, quota.currentUsed())

        val sentJson = Json.parseToJsonElement(lastRequestBody.get()!!).jsonObject
        val contentArr = sentJson["messages"]!!.jsonArray[0].jsonObject["content"]!!.jsonArray
        val imgUrl = contentArr[1].jsonObject["image_url"]!!.jsonObject["url"]!!.jsonPrimitive.content
        assertEquals("data:image/jpeg;base64,AQID", imgUrl)
        assertEquals(1, sentJson["tools"]!!.jsonArray.size)
    }

    @Test
    fun `http error response scrubs echoed api key and bearer token`() = runBlocking {
        server.createContext("/err/chat/completions") { exchange ->
            val resp = """
                {
                  "error": {
                    "message": "Invalid API key provided: $testApiKey for Authorization: Bearer secretToken999999"
                  }
                }
            """.trimIndent().toByteArray(StandardCharsets.UTF_8)
            exchange.responseHeaders.add("Content-Type", "application/json")
            exchange.sendResponseHeaders(401, resp.size.toLong())
            exchange.responseBody.use { it.write(resp) }
        }

        val (_, _, client) = createEnv(
            customBaseUrl = "http://127.0.0.1:${server.address.port}/err",
        )
        val result = client.chatCompletion(
            AiChatRequest(
                model = "gpt-test",
                messages = listOf(AiChatMessage(AiMessageRole.USER, content = "hi")),
            ),
        )
        assertTrue(result is AiClientResult.Failure)
        val err = (result as AiClientResult.Failure).error as AiClientError.HttpError
        assertEquals(401, err.statusCode)
        assertFalse("API key must be scrubbed", err.message.contains(testApiKey))
        assertFalse("Bearer token must be scrubbed", err.message.contains("secretToken999999"))

        val testConn = client.testConnection()
        assertFalse(testConn.ok)
        assertEquals(401, testConn.statusCode)
        assertFalse(testConn.errorMessage.orEmpty().contains(testApiKey))
    }

    @Test
    fun `chatCompletion enforces daily quota and disabled gate without hitting server`() = runBlocking {
        val hits = AtomicInteger(0)
        server.createContext("/quota/chat/completions") { exchange ->
            hits.incrementAndGet()
            val resp = """{"choices":[{"message":{"role":"assistant","content":"ok"}}]}"""
                .toByteArray(StandardCharsets.UTF_8)
            exchange.sendResponseHeaders(200, resp.size.toLong())
            exchange.responseBody.use { it.write(resp) }
        }

        val (_, _, disabledClient) = createEnv(
            enableMaster = false,
            customBaseUrl = "http://127.0.0.1:${server.address.port}/quota",
        )
        val disabledRes = disabledClient.chatCompletion(
            AiChatRequest("gpt-test", listOf(AiChatMessage(AiMessageRole.USER, content = "hi"))),
        )
        assertTrue((disabledRes as AiClientResult.Failure).error is AiClientError.InvalidConfig)
        assertEquals(0, hits.get())

        val (_, _, limitedClient) = createEnv(
            enableMaster = true,
            dailyLimit = 1,
            customBaseUrl = "http://127.0.0.1:${server.address.port}/quota",
        )
        assertTrue(
            limitedClient.chatCompletion(
                AiChatRequest("gpt-test", listOf(AiChatMessage(AiMessageRole.USER, content = "1"))),
            ) is AiClientResult.Success,
        )
        val second = limitedClient.chatCompletion(
            AiChatRequest("gpt-test", listOf(AiChatMessage(AiMessageRole.USER, content = "2"))),
        )
        assertEquals(AiClientError.QuotaExceeded(1, 1), (second as AiClientResult.Failure).error)
        assertEquals(1, hits.get())
    }

    @Test
    fun `testConnection uses GET models when textModel is blank and blocks 3xx`() = runBlocking {
        server.createContext("/models-ok/models") { exchange ->
            val resp = """{"data":[{"id":"local-qwen-7b"}]}""".toByteArray(StandardCharsets.UTF_8)
            exchange.sendResponseHeaders(200, resp.size.toLong())
            exchange.responseBody.use { it.write(resp) }
        }
        server.createContext("/models-302/models") { exchange ->
            exchange.responseHeaders.add("Location", "http://127.0.0.1:${server.address.port}/leaked")
            exchange.sendResponseHeaders(302, -1)
            exchange.close()
        }

        val (_, _, okClient) = createEnv(
            textModel = "",
            customBaseUrl = "http://127.0.0.1:${server.address.port}/models-ok",
        )
        val okRes = okClient.testConnection()
        assertTrue(okRes.ok)
        assertEquals("local-qwen-7b", okRes.model)

        leakedHits.set(0)
        val (_, _, redirClient) = createEnv(
            textModel = "",
            customBaseUrl = "http://127.0.0.1:${server.address.port}/models-302",
        )
        val redirRes = redirClient.testConnection()
        assertFalse(redirRes.ok)
        assertEquals("redirect_blocked", redirRes.errorCode)
        assertEquals(0, leakedHits.get())
    }
}
