package com.aliothmoon.maafw.ai

import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.util.await
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.ResponseBody
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.nio.charset.StandardCharsets
import java.util.concurrent.TimeUnit

enum class AiMessageRole(val wireValue: String) {
    SYSTEM("system"),
    USER("user"),
    ASSISTANT("assistant"),
    TOOL("tool"),
}

sealed interface AiContentPart {
    data class Text(val text: String) : AiContentPart

    /** 以 data URL 承载多模态图像（如 `data:image/jpeg;base64,...`）。 */
    data class ImageDataUrl(
        val mimeType: String,
        val base64Data: String,
        val detail: String = "low",
    ) : AiContentPart
}

data class AiToolCall(
    val id: String,
    val name: String,
    val argumentsJson: String,
)

data class AiChatMessage(
    val role: AiMessageRole,
    val content: String? = null,
    val parts: List<AiContentPart> = emptyList(),
    val toolCalls: List<AiToolCall> = emptyList(),
    val toolCallId: String? = null,
    val name: String? = null,
)

data class AiToolDefinition(
    val name: String,
    val description: String,
    val parametersSchema: JsonObject,
)

data class AiChatRequest(
    val model: String,
    val messages: List<AiChatMessage>,
    val tools: List<AiToolDefinition> = emptyList(),
    val temperature: Double? = null,
    val maxTokens: Int? = null,
    val jsonObjectResponse: Boolean = false,
)

data class AiTokenUsage(
    val promptTokens: Int = 0,
    val completionTokens: Int = 0,
    val totalTokens: Int = 0,
)

data class AiChatResponse(
    val content: String,
    val toolCalls: List<AiToolCall>,
    val finishReason: String?,
    val model: String?,
    val usage: AiTokenUsage?,
    val latencyMs: Long,
)

/** 所有错误消息均保证已经过 [AiSecretScrubber] 脱敏，绝不含 API Key。 */
sealed interface AiClientError {
    data class InvalidConfig(val code: String, val message: String) : AiClientError
    data class QuotaExceeded(val used: Int, val limit: Int) : AiClientError
    data class RedirectBlocked(val statusCode: Int) : AiClientError
    data class HttpError(val statusCode: Int, val message: String) : AiClientError
    data class NetworkError(val message: String) : AiClientError
    data class ParseError(val message: String) : AiClientError
}

sealed interface AiClientResult<out T> {
    data class Success<T>(val value: T) : AiClientResult<T>
    data class Failure(val error: AiClientError) : AiClientResult<Nothing>
}

data class ConnectionTestResult(
    val ok: Boolean,
    val latencyMs: Long,
    val model: String? = null,
    val statusCode: Int? = null,
    val errorCode: String? = null,
    val errorMessage: String? = null,
)

/** 便于业务层在纯 JVM 单测中注入轻量假传输层。 */
interface AiChatTransport {
    suspend fun chatCompletion(request: AiChatRequest): AiClientResult<AiChatResponse>
    suspend fun testConnection(): ConnectionTestResult
}

/**
 * 复用仓库全局 `OkHttpClient` 连接池的 OpenAI-Compatible BYOK 客户端。
 *
 * 安全红线：
 * - 强制 `followRedirects(false).followSslRedirects(false)`：防止 3xx 重定向把
 *   `Authorization: Bearer <apiKey>` 转发给第三方跳转域；
 * - 每次调用动态校验 `baseUrl`（仅允许 `https://` 或显式本机 loopback HTTP）；
 * - 每次调用先扣减 [DailyQuotaTracker] 当日额度；
 * - 响应体读取设 2 MiB 硬上限，所有异常与 HTTP 错误正文强制脱敏并截断。
 */
class OpenAiCompatibleClient(
    private val baseHttpClient: OkHttpClient,
    private val settingsStore: AiSettingsStore,
    private val quotaTracker: DailyQuotaTracker,
    private val clockMs: () -> Long = System::currentTimeMillis,
) : AiChatTransport {

    override suspend fun chatCompletion(request: AiChatRequest): AiClientResult<AiChatResponse> {
        val settings = settingsStore.current()
        if (!settings.isMasterActive) {
            return AiClientResult.Failure(
                AiClientError.InvalidConfig(
                    code = "ai_disabled",
                    message = "AI assistant is disabled or consent has not been accepted.",
                ),
            )
        }
        val normalizedBaseUrl = when (val checked = validateBaseUrl(settings.baseUrl)) {
            is BaseUrlValidationResult.Valid -> checked.normalizedUrl
            is BaseUrlValidationResult.Invalid -> return AiClientResult.Failure(
                AiClientError.InvalidConfig(
                    code = "invalid_base_url",
                    message = "Invalid base URL (${checked.reason.name}).",
                ),
            )
        }
        val model = request.model.trim()
        if (model.isEmpty()) {
            return AiClientResult.Failure(
                AiClientError.InvalidConfig(
                    code = "missing_model",
                    message = "Model name is empty.",
                ),
            )
        }
        val apiKey = settingsStore.readApiKey()
            ?: return AiClientResult.Failure(
                AiClientError.InvalidConfig(
                    code = "missing_api_key",
                    message = "API key is not configured or could not be decrypted.",
                ),
            )

        when (val quota = quotaTracker.tryAcquire(settings.dailyCallLimit)) {
            is QuotaAcquireResult.Rejected -> return AiClientResult.Failure(
                AiClientError.QuotaExceeded(used = quota.used, limit = quota.limit),
            )
            is QuotaAcquireResult.Allowed -> Unit
        }

        val payload = encodeChatRequest(request.copy(model = model)).toString()
        val endpoint = "$normalizedBaseUrl/chat/completions"
        val httpRequest = Request.Builder()
            .url(endpoint)
            .header("Authorization", "Bearer $apiKey")
            .header("Accept", "application/json")
            .header("Cache-Control", "no-store")
            .post(payload.toRequestBody(JSON_MEDIA_TYPE))
            .build()

        val client = buildDerivedClient(settings.timeoutSeconds)
        val startedAt = clockMs()
        return withContext(MaaDispatchers.IO) {
            try {
                client.newCall(httpRequest).await().use { response ->
                    val latencyMs = (clockMs() - startedAt).coerceAtLeast(0L)
                    if (response.code in 300..399) {
                        return@withContext AiClientResult.Failure(
                            AiClientError.RedirectBlocked(response.code),
                        )
                    }
                    val bodyResult = readBoundedUtf8(response.body, MAX_RESPONSE_BYTES)
                    if (!response.isSuccessful) {
                        val errSnippet = extractProviderError(bodyResult.text)
                        return@withContext AiClientResult.Failure(
                            AiClientError.HttpError(
                                statusCode = response.code,
                                message = AiSecretScrubber.scrubError(
                                    rawMessage = errSnippet,
                                    fallback = "HTTP ${response.code}",
                                    apiKey = apiKey,
                                ),
                            ),
                        )
                    }
                    if (bodyResult.truncated) {
                        return@withContext AiClientResult.Failure(
                            AiClientError.ParseError("Response exceeded maximum allowed size."),
                        )
                    }
                    parseChatResponse(bodyResult.text, latencyMs, apiKey)
                }
            } catch (e: IOException) {
                AiClientResult.Failure(
                    AiClientError.NetworkError(
                        AiSecretScrubber.scrubError(
                            rawMessage = e.message,
                            fallback = e.javaClass.simpleName,
                            apiKey = apiKey,
                        ),
                    ),
                )
            } catch (e: IllegalArgumentException) {
                AiClientResult.Failure(
                    AiClientError.InvalidConfig(
                        code = "invalid_request_url",
                        message = AiSecretScrubber.scrubError(
                            rawMessage = e.message,
                            fallback = "Invalid request URL.",
                            apiKey = apiKey,
                        ),
                    ),
                )
            }
        }
    }

    /**
     * 连通性测试：
     * - 要求用户已确认知情同意（绝不在未经同意时发往第三方 API）；
     * - 若已填 `textModel`，发最小 `/chat/completions`（`max_tokens=8`）同步校验模型名；
     * - 若未填 `textModel`，发 `GET /models` 校验端点与 Key，并回传首个可用模型 ID。
     */
    override suspend fun testConnection(): ConnectionTestResult {
        val settings = settingsStore.current()
        if (!settings.consentAccepted) {
            return ConnectionTestResult(
                ok = false,
                latencyMs = 0L,
                errorCode = "consent_required",
                errorMessage = "Please review and accept the AI data disclosure first.",
            )
        }
        val normalizedBaseUrl = when (val checked = validateBaseUrl(settings.baseUrl)) {
            is BaseUrlValidationResult.Valid -> checked.normalizedUrl
            is BaseUrlValidationResult.Invalid -> return ConnectionTestResult(
                ok = false,
                latencyMs = 0L,
                errorCode = "invalid_base_url",
                errorMessage = "Invalid base URL (${checked.reason.name}).",
            )
        }
        val apiKey = settingsStore.readApiKey()
            ?: return ConnectionTestResult(
                ok = false,
                latencyMs = 0L,
                errorCode = "missing_api_key",
                errorMessage = "API key is not configured or could not be decrypted.",
            )
        when (val quota = quotaTracker.tryAcquire(settings.dailyCallLimit)) {
            is QuotaAcquireResult.Rejected -> return ConnectionTestResult(
                ok = false,
                latencyMs = 0L,
                errorCode = "quota_exceeded",
                errorMessage = "Daily call limit reached (${quota.used}/${quota.limit}).",
            )
            is QuotaAcquireResult.Allowed -> Unit
        }

        val targetModel = settings.textModel.ifBlank { settings.visionModel }.trim()
        val httpRequest = if (targetModel.isNotEmpty()) {
            val probeBody = encodeChatRequest(
                AiChatRequest(
                    model = targetModel,
                    messages = listOf(
                        AiChatMessage(role = AiMessageRole.USER, content = "Reply with OK."),
                    ),
                    maxTokens = 8,
                    temperature = 0.0,
                ),
            ).toString()
            Request.Builder()
                .url("$normalizedBaseUrl/chat/completions")
                .header("Authorization", "Bearer $apiKey")
                .header("Accept", "application/json")
                .header("Cache-Control", "no-store")
                .post(probeBody.toRequestBody(JSON_MEDIA_TYPE))
                .build()
        } else {
            Request.Builder()
                .url("$normalizedBaseUrl/models")
                .header("Authorization", "Bearer $apiKey")
                .header("Accept", "application/json")
                .header("Cache-Control", "no-store")
                .get()
                .build()
        }

        val client = buildDerivedClient(settings.timeoutSeconds)
        val startedAt = clockMs()
        return withContext(MaaDispatchers.IO) {
            try {
                client.newCall(httpRequest).await().use { response ->
                    val latencyMs = (clockMs() - startedAt).coerceAtLeast(0L)
                    if (response.code in 300..399) {
                        return@withContext ConnectionTestResult(
                            ok = false,
                            latencyMs = latencyMs,
                            statusCode = response.code,
                            errorCode = "redirect_blocked",
                            errorMessage = "HTTP ${response.code} redirect blocked to protect API key.",
                        )
                    }
                    val bodyResult = readBoundedUtf8(response.body, MAX_RESPONSE_BYTES)
                    if (!response.isSuccessful) {
                        return@withContext ConnectionTestResult(
                            ok = false,
                            latencyMs = latencyMs,
                            statusCode = response.code,
                            errorCode = "http_error",
                            errorMessage = AiSecretScrubber.scrubError(
                                rawMessage = extractProviderError(bodyResult.text),
                                fallback = "HTTP ${response.code}",
                                apiKey = apiKey,
                            ),
                        )
                    }
                    val resolvedModel = if (targetModel.isNotEmpty()) {
                        extractResponseModel(bodyResult.text) ?: targetModel
                    } else {
                        extractFirstModelId(bodyResult.text)
                    }
                    ConnectionTestResult(
                        ok = true,
                        latencyMs = latencyMs,
                        model = resolvedModel?.let { AiSecretScrubber.scrub(it, apiKey) },
                        statusCode = response.code,
                    )
                }
            } catch (e: IOException) {
                ConnectionTestResult(
                    ok = false,
                    latencyMs = (clockMs() - startedAt).coerceAtLeast(0L),
                    errorCode = "network_error",
                    errorMessage = AiSecretScrubber.scrubError(
                        rawMessage = e.message,
                        fallback = e.javaClass.simpleName,
                        apiKey = apiKey,
                    ),
                )
            }
        }
    }

    private fun buildDerivedClient(timeoutSeconds: Int): OkHttpClient {
        val clamped = timeoutSeconds.coerceIn(
            AiSettingsStore.MIN_TIMEOUT_SECONDS,
            AiSettingsStore.MAX_TIMEOUT_SECONDS,
        ).toLong()
        val connectSec = minOf(clamped, 30L)
        return baseHttpClient.newBuilder()
            .followRedirects(false)
            .followSslRedirects(false)
            .callTimeout(clamped, TimeUnit.SECONDS)
            .connectTimeout(connectSec, TimeUnit.SECONDS)
            .readTimeout(clamped, TimeUnit.SECONDS)
            .writeTimeout(clamped, TimeUnit.SECONDS)
            .build()
    }

    private fun parseChatResponse(
        rawBody: String,
        latencyMs: Long,
        apiKey: String,
    ): AiClientResult<AiChatResponse> {
        return try {
            val root = JSON.parseToJsonElement(rawBody).jsonObject
            val choices = root["choices"]?.jsonArray
            val firstChoice = choices?.firstOrNull()?.jsonObject
                ?: return AiClientResult.Failure(
                    AiClientError.ParseError("Response missing choices[0]."),
                )
            val message = firstChoice["message"]?.jsonObject
                ?: return AiClientResult.Failure(
                    AiClientError.ParseError("Response missing choices[0].message."),
                )
            val contentText = when (val contentEl = message["content"]) {
                is JsonPrimitive -> contentEl.contentOrNull.orEmpty()
                is JsonArray -> contentEl.mapNotNull { part ->
                    val obj = part as? JsonObject ?: return@mapNotNull null
                    obj["text"]?.jsonPrimitive?.contentOrNull
                }.joinToString("\n")
                else -> ""
            }
            val toolCalls = (message["tool_calls"] as? JsonArray)?.mapNotNull { item ->
                val obj = item as? JsonObject ?: return@mapNotNull null
                val fn = obj["function"] as? JsonObject ?: return@mapNotNull null
                val id = obj["id"]?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() }
                    ?: return@mapNotNull null
                val name = fn["name"]?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() }
                    ?: return@mapNotNull null
                val argsRaw = when (val argsEl = fn["arguments"]) {
                    is JsonPrimitive -> argsEl.contentOrNull.orEmpty()
                    is JsonObject -> argsEl.toString()
                    else -> "{}"
                }
                AiToolCall(id = id, name = name, argumentsJson = argsRaw)
            }.orEmpty()

            val usageObj = root["usage"] as? JsonObject
            val usage = usageObj?.let {
                AiTokenUsage(
                    promptTokens = it["prompt_tokens"]?.jsonPrimitive?.intOrNull ?: 0,
                    completionTokens = it["completion_tokens"]?.jsonPrimitive?.intOrNull ?: 0,
                    totalTokens = it["total_tokens"]?.jsonPrimitive?.intOrNull ?: 0,
                )
            }
            AiClientResult.Success(
                AiChatResponse(
                    content = contentText,
                    toolCalls = toolCalls,
                    finishReason = firstChoice["finish_reason"]?.jsonPrimitive?.contentOrNull,
                    model = root["model"]?.jsonPrimitive?.contentOrNull,
                    usage = usage,
                    latencyMs = latencyMs,
                ),
            )
        } catch (e: Exception) {
            AiClientResult.Failure(
                AiClientError.ParseError(
                    AiSecretScrubber.scrubError(
                        rawMessage = e.message,
                        fallback = "Invalid JSON response from provider.",
                        apiKey = apiKey,
                    ),
                ),
            )
        }
    }

    private fun extractProviderError(rawBody: String): String? {
        if (rawBody.isBlank()) return null
        val parsed = runCatching {
            val root = JSON.parseToJsonElement(rawBody) as? JsonObject ?: return@runCatching null
            val errObj = root["error"] as? JsonObject
            errObj?.get("message")?.jsonPrimitive?.contentOrNull
                ?: root["error"]?.jsonPrimitive?.contentOrNull
                ?: root["message"]?.jsonPrimitive?.contentOrNull
        }.getOrNull()
        return parsed?.takeIf { it.isNotBlank() } ?: rawBody.take(360)
    }

    private fun extractResponseModel(rawBody: String): String? = runCatching {
        val root = JSON.parseToJsonElement(rawBody) as? JsonObject ?: return@runCatching null
        root["model"]?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() }
    }.getOrNull()

    private fun extractFirstModelId(rawBody: String): String? = runCatching {
        val root = JSON.parseToJsonElement(rawBody) as? JsonObject ?: return@runCatching null
        val data = root["data"] as? JsonArray ?: return@runCatching null
        val first = data.firstOrNull() as? JsonObject ?: return@runCatching null
        first["id"]?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() }
    }.getOrNull()

    private data class BoundedText(
        val text: String,
        val truncated: Boolean,
    )

    private fun readBoundedUtf8(body: ResponseBody, maxBytes: Int): BoundedText {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(8192)
        var total = 0
        var truncated = false
        body.byteStream().use { input ->
            while (true) {
                val read = input.read(buf)
                if (read < 0) break
                val remaining = maxBytes - total
                if (remaining <= 0) {
                    truncated = true
                    break
                }
                val toWrite = minOf(read, remaining)
                out.write(buf, 0, toWrite)
                total += toWrite
                if (read > remaining) {
                    truncated = true
                    break
                }
            }
        }
        return BoundedText(
            text = out.toString(StandardCharsets.UTF_8.name()),
            truncated = truncated,
        )
    }

    companion object {
        private val JSON = Json { ignoreUnknownKeys = true }
        private val JSON_MEDIA_TYPE = "application/json; charset=utf-8".toMediaType()
        private const val MAX_RESPONSE_BYTES = 2 * 1024 * 1024

        /** 手工构造 OpenAI `/chat/completions` JSON，规避 R8 反射差异。 */
        internal fun encodeChatRequest(request: AiChatRequest): JsonObject = buildJsonObject {
            put("model", request.model)
            put("stream", false)
            put(
                "messages",
                buildJsonArray {
                    request.messages.forEach { msg ->
                        add(
                            buildJsonObject {
                                put("role", msg.role.wireValue)
                                when {
                                    msg.parts.isNotEmpty() -> put(
                                        "content",
                                        buildJsonArray {
                                            msg.parts.forEach { part ->
                                                when (part) {
                                                    is AiContentPart.Text -> add(
                                                        buildJsonObject {
                                                            put("type", "text")
                                                            put("text", part.text)
                                                        },
                                                    )
                                                    is AiContentPart.ImageDataUrl -> add(
                                                        buildJsonObject {
                                                            put("type", "image_url")
                                                            put(
                                                                "image_url",
                                                                buildJsonObject {
                                                                    put(
                                                                        "url",
                                                                        "data:${part.mimeType};base64,${part.base64Data}",
                                                                    )
                                                                    put("detail", part.detail)
                                                                },
                                                            )
                                                        },
                                                    )
                                                }
                                            }
                                        },
                                    )
                                    msg.content != null -> put("content", msg.content)
                                    msg.role == AiMessageRole.ASSISTANT && msg.toolCalls.isNotEmpty() ->
                                        put("content", JsonNull)
                                    else -> put("content", "")
                                }
                                if (msg.toolCalls.isNotEmpty()) {
                                    put(
                                        "tool_calls",
                                        buildJsonArray {
                                            msg.toolCalls.forEach { tc ->
                                                add(
                                                    buildJsonObject {
                                                        put("id", tc.id)
                                                        put("type", "function")
                                                        put(
                                                            "function",
                                                            buildJsonObject {
                                                                put("name", tc.name)
                                                                put("arguments", tc.argumentsJson)
                                                            },
                                                        )
                                                    },
                                                )
                                            }
                                        },
                                    )
                                }
                                msg.toolCallId?.let { put("tool_call_id", it) }
                                msg.name?.let { put("name", it) }
                            },
                        )
                    }
                },
            )
            if (request.tools.isNotEmpty()) {
                put(
                    "tools",
                    buildJsonArray {
                        request.tools.forEach { tool ->
                            add(
                                buildJsonObject {
                                    put("type", "function")
                                    put(
                                        "function",
                                        buildJsonObject {
                                            put("name", tool.name)
                                            put("description", tool.description)
                                            put("parameters", tool.parametersSchema)
                                        },
                                    )
                                },
                            )
                        }
                    },
                )
            }
            request.temperature?.let { put("temperature", it) }
            request.maxTokens?.let { put("max_tokens", it) }
            if (request.jsonObjectResponse) {
                put(
                    "response_format",
                    buildJsonObject {
                        put("type", "json_object")
                    },
                )
            }
        }
    }
}
