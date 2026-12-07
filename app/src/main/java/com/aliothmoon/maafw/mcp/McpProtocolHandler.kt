package com.aliothmoon.maafw.mcp

import com.aliothmoon.maafw.capability.CapabilityContext
import com.aliothmoon.maafw.capability.CapabilityRegistry
import com.aliothmoon.maafw.capability.CapabilityResult
import com.aliothmoon.maafw.capability.PermissionTier
import kotlinx.coroutines.CancellationException
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put

/** 单次 HTTP 请求处理期间使用的 MCP 配置快照，保证鉴权与权限档判定一致。 */
data class McpConfigSnapshot(
    val version: String,
    val port: Int,
    val bindHost: String,
    val lanOptIn: Boolean,
    val allowedTiers: Set<PermissionTier>,
    val bearerToken: String,
) {
    override fun toString(): String =
        "McpConfigSnapshot(version=$version, port=$port, bindHost=$bindHost, " +
            "lanOptIn=$lanOptIn, allowedTiers=$allowedTiers, " +
            "bearerToken=${McpTokenCodec.maskToken(bearerToken)})"
}

/** 协议层返回给 [McpHttpServer] 的标准 HTTP 结果。 */
data class McpHttpOutcome(
    val statusCode: Int,
    val reason: String,
    val bodyJson: String? = null,
    val extraHeaders: Map<String, String> = emptyMap(),
)

/**
 * MCP Streamable HTTP（JSON-RPC 2.0）与 `/mcp/v1/` 摘要端点处理器。
 *
 * 仅依赖 `com.aliothmoon.maafw.capability.*`，与内置 AI 模块严格零耦合。
 * 所有 HTTP 错误与协议指令均使用纯英文 ASCII，以满足仓库 i18n 字面量门禁。
 */
class McpProtocolHandler(
    private val registry: CapabilityRegistry,
    private val capabilityContext: CapabilityContext,
) {
    private val json = Json {
        encodeDefaults = true
        prettyPrint = false
    }

    /** 处理 `GET /mcp/v1/health`（已通过安全门禁）。 */
    fun handleHealth(snapshot: McpConfigSnapshot): McpHttpOutcome {
        val payload = buildJsonObject {
            put("ok", true)
            put("version", snapshot.version)
            put("port", snapshot.port)
            put("bind_host", snapshot.bindHost)
            put("lan_opt_in", snapshot.lanOptIn)
            put("tiers", sortedTiersJson(snapshot.allowedTiers))
        }
        return McpHttpOutcome(200, "OK", encode(payload))
    }

    /** 处理 `GET /mcp/v1/tools`（已通过安全门禁），返回当前允许权限档的工具摘要。 */
    fun handleToolsSummary(snapshot: McpConfigSnapshot): McpHttpOutcome {
        val tools = registry.listTools(snapshot.allowedTiers)
        val payload = buildJsonObject {
            put("ok", true)
            put("tiers", sortedTiersJson(snapshot.allowedTiers))
            put("count", tools.size)
            put(
                "tools",
                buildJsonArray {
                    for (tool in tools) {
                        add(
                            buildJsonObject {
                                put("name", tool.name)
                                put("description", tool.description)
                                put("category", tool.category.name)
                                put("tier", tool.tier.name)
                            },
                        )
                    }
                },
            )
        }
        return McpHttpOutcome(200, "OK", encode(payload))
    }

    /** 处理 `POST /mcp`（MCP Streamable HTTP JSON-RPC 2.0，单请求或通知）。 */
    suspend fun handleMcpPost(rawBody: String, snapshot: McpConfigSnapshot): McpHttpOutcome {
        val element = try {
            json.parseToJsonElement(rawBody)
        } catch (_: Exception) {
            return rpcErrorOutcome(
                statusCode = 400,
                reason = "Bad Request",
                id = JsonNull,
                code = ERR_PARSE,
                message = "Parse error: invalid JSON payload",
            )
        }
        val request = element as? JsonObject
            ?: return rpcErrorOutcome(
                statusCode = 400,
                reason = "Bad Request",
                id = JsonNull,
                code = ERR_INVALID_REQUEST,
                message = "Invalid Request: expected JSON object",
            )

        val version = request["jsonrpc"]?.asStringOrNull()
        if (version != null && version != JSONRPC_VERSION) {
            return rpcErrorOutcome(
                statusCode = 400,
                reason = "Bad Request",
                id = request["id"] ?: JsonNull,
                code = ERR_INVALID_REQUEST,
                message = "Invalid Request: jsonrpc must be '2.0'",
            )
        }

        val method = request["method"]?.asStringOrNull()
        if (method.isNullOrEmpty()) {
            return rpcErrorOutcome(
                statusCode = 400,
                reason = "Bad Request",
                id = request["id"] ?: JsonNull,
                code = ERR_INVALID_REQUEST,
                message = "Invalid Request: missing string method",
            )
        }

        // 按 MCP Streamable HTTP 2025-03-26 规范，客户端通知（无 id 或 notifications/initialized）回 202 空体
        val hasId = request.containsKey("id") && request["id"] != null
        if (!hasId || method == METHOD_NOTIFICATIONS_INITIALIZED) {
            return McpHttpOutcome(202, "Accepted", bodyJson = null)
        }

        val id = request["id"]!!
        if (id !is JsonPrimitive && id !is JsonNull) {
            return rpcErrorOutcome(
                statusCode = 400,
                reason = "Bad Request",
                id = JsonNull,
                code = ERR_INVALID_REQUEST,
                message = "Invalid Request: id must be string, number, or null",
            )
        }

        val rawParams = request["params"]
        val params = when (rawParams) {
            null, is JsonNull -> JsonObject(emptyMap())
            is JsonObject -> rawParams
            else -> return rpcErrorOutcome(
                statusCode = 200,
                reason = "OK",
                id = id,
                code = ERR_INVALID_PARAMS,
                message = "Invalid params: expected JSON object",
            )
        }

        return when (method) {
            "initialize" -> rpcSuccessOutcome(id, buildInitializeResult(snapshot))
            "ping" -> rpcSuccessOutcome(id, JsonObject(emptyMap()))
            "tools/list" -> rpcSuccessOutcome(id, buildToolsListResult(snapshot))
            "tools/call" -> handleToolCall(id, params, snapshot)
            "resources/list" -> rpcSuccessOutcome(id, buildResourcesListResult())
            "resources/read" -> handleResourceRead(id, params, snapshot)
            else -> rpcErrorOutcome(
                statusCode = 200,
                reason = "OK",
                id = id,
                code = ERR_METHOD_NOT_FOUND,
                message = "Method not found: $method",
            )
        }
    }

    private fun buildInitializeResult(snapshot: McpConfigSnapshot): JsonObject {
        val tiersSummary = snapshot.allowedTiers
            .sortedBy { it.ordinal }
            .joinToString(", ") { it.name }
        val instructions = buildString {
            append("PetitMeow mobile MCP server. Call get_setup_status first before proposing changes. ")
            append("Confirm with the user before writing config or operating the game. ")
            append("Enabled permission tiers: ")
            append(tiersSummary)
            append(". Virtual display control is strictly scoped to MaaFwVirtualDisplay (displayId > 0) ")
            append("and masks the bottom-right UID corner by default.")
        }
        return buildJsonObject {
            put("protocolVersion", PROTOCOL_VERSION)
            put(
                "capabilities",
                buildJsonObject {
                    put("tools", JsonObject(emptyMap()))
                    put("resources", JsonObject(emptyMap()))
                },
            )
            put(
                "serverInfo",
                buildJsonObject {
                    put("name", SERVER_NAME)
                    put("version", snapshot.version)
                },
            )
            put("instructions", instructions)
        }
    }

    private fun buildToolsListResult(snapshot: McpConfigSnapshot): JsonObject {
        val tools = registry.listTools(snapshot.allowedTiers)
        return buildJsonObject {
            put(
                "tools",
                buildJsonArray {
                    for (tool in tools) {
                        add(
                            buildJsonObject {
                                put("name", tool.name)
                                put("description", tool.description)
                                put("inputSchema", tool.inputSchema)
                            },
                        )
                    }
                },
            )
        }
    }

    private suspend fun handleToolCall(
        id: JsonElement,
        params: JsonObject,
        snapshot: McpConfigSnapshot,
    ): McpHttpOutcome {
        val toolName = params["name"]?.asStringOrNull()
        if (toolName.isNullOrBlank()) {
            return rpcErrorOutcome(
                statusCode = 200,
                reason = "OK",
                id = id,
                code = ERR_INVALID_PARAMS,
                message = "Invalid params: missing string 'name'",
            )
        }

        val rawArgs = params["arguments"]
        val arguments = when (rawArgs) {
            null, is JsonNull -> JsonObject(emptyMap())
            is JsonObject -> rawArgs
            else -> return rpcErrorOutcome(
                statusCode = 200,
                reason = "OK",
                id = id,
                code = ERR_INVALID_PARAMS,
                message = "Invalid params: 'arguments' must be a JSON object",
            )
        }

        val existingTool = registry.findTool(toolName)
        if (existingTool != null && existingTool.tier !in snapshot.allowedTiers) {
            return rpcSuccessOutcome(
                id,
                toolErrorResult(
                    code = "permission_denied",
                    message = "Permission denied: tool '$toolName' requires tier ${existingTool.tier.name}",
                    retryable = false,
                ),
            )
        }

        val scopedCtx = ScopedCapabilityContext(capabilityContext, snapshot.allowedTiers)
        val result = try {
            registry.invokeTool(toolName, arguments, snapshot.allowedTiers, scopedCtx)
        } catch (ce: CancellationException) {
            throw ce
        } catch (e: Exception) {
            val safeMsg = McpTokenCodec.scrubToken(
                e.message ?: e.javaClass.simpleName,
                snapshot.bearerToken,
            )
            return rpcSuccessOutcome(
                id,
                toolErrorResult(
                    code = "internal_error",
                    message = "Tool execution failed: $safeMsg",
                    retryable = false,
                ),
            )
        }

        val payload = when (result) {
            is CapabilityResult.Success -> {
                val safeText = McpTokenCodec.scrubToken(encode(result.data), snapshot.bearerToken)
                buildJsonObject {
                    put(
                        "content",
                        buildJsonArray {
                            add(
                                buildJsonObject {
                                    put("type", "text")
                                    put("text", safeText)
                                },
                            )
                            for (img in result.imageBlocks) {
                                add(
                                    buildJsonObject {
                                        put("type", "image")
                                        put("data", img.base64)
                                        put("mimeType", img.mimeType)
                                    },
                                )
                            }
                        },
                    )
                    put("isError", false)
                }
            }
            is CapabilityResult.Failure -> toolErrorResult(
                code = result.code,
                message = McpTokenCodec.scrubToken(result.message, snapshot.bearerToken),
                retryable = result.retryable,
            )
        }
        return rpcSuccessOutcome(id, payload)
    }

    private fun buildResourcesListResult(): JsonObject {
        val resources = registry.listResources()
        return buildJsonObject {
            put(
                "resources",
                buildJsonArray {
                    for (res in resources) {
                        add(
                            buildJsonObject {
                                put("uri", res.uri)
                                put("name", res.name)
                                put("description", res.description)
                                put("mimeType", res.mimeType)
                            },
                        )
                    }
                },
            )
        }
    }

    private suspend fun handleResourceRead(
        id: JsonElement,
        params: JsonObject,
        snapshot: McpConfigSnapshot,
    ): McpHttpOutcome {
        val uri = params["uri"]?.asStringOrNull()
        if (uri.isNullOrBlank()) {
            return rpcErrorOutcome(
                statusCode = 200,
                reason = "OK",
                id = id,
                code = ERR_INVALID_PARAMS,
                message = "Invalid params: missing string 'uri'",
            )
        }

        val scopedCtx = ScopedCapabilityContext(capabilityContext, snapshot.allowedTiers)
        val outcome = try {
            registry.readResource(uri, scopedCtx)
        } catch (ce: CancellationException) {
            throw ce
        } catch (e: Exception) {
            Result.failure(e)
        }

        return outcome.fold(
            onSuccess = { (mimeType, body) ->
                val safeBody = McpTokenCodec.scrubToken(body, snapshot.bearerToken)
                rpcSuccessOutcome(
                    id,
                    buildJsonObject {
                        put(
                            "contents",
                            buildJsonArray {
                                add(
                                    buildJsonObject {
                                        put("uri", uri)
                                        put("mimeType", mimeType)
                                        put("text", safeBody)
                                    },
                                )
                            },
                        )
                    },
                )
            },
            onFailure = { error ->
                val safeMsg = McpTokenCodec.scrubToken(
                    error.message ?: "Resource not found: $uri",
                    snapshot.bearerToken,
                )
                rpcErrorOutcome(
                    statusCode = 200,
                    reason = "OK",
                    id = id,
                    code = ERR_RESOURCE_NOT_FOUND,
                    message = safeMsg,
                )
            },
        )
    }

    private fun toolErrorResult(code: String, message: String, retryable: Boolean): JsonObject {
        val errPayload = buildJsonObject {
            put("ok", false)
            put("code", code)
            put("message", message)
            put("retryable", retryable)
        }
        return buildJsonObject {
            put(
                "content",
                buildJsonArray {
                    add(
                        buildJsonObject {
                            put("type", "text")
                            put("text", encode(errPayload))
                        },
                    )
                },
            )
            put("isError", true)
        }
    }

    private fun rpcSuccessOutcome(id: JsonElement, result: JsonObject): McpHttpOutcome {
        val envelope = buildJsonObject {
            put("jsonrpc", JSONRPC_VERSION)
            put("id", id)
            put("result", result)
        }
        return McpHttpOutcome(200, "OK", encode(envelope))
    }

    private fun rpcErrorOutcome(
        statusCode: Int,
        reason: String,
        id: JsonElement,
        code: Int,
        message: String,
    ): McpHttpOutcome {
        val envelope = buildJsonObject {
            put("jsonrpc", JSONRPC_VERSION)
            put("id", id)
            put(
                "error",
                buildJsonObject {
                    put("code", code)
                    put("message", message)
                },
            )
        }
        return McpHttpOutcome(statusCode, reason, encode(envelope))
    }

    private fun sortedTiersJson(tiers: Set<PermissionTier>): JsonArray = buildJsonArray {
        tiers.sortedBy { it.ordinal }.forEach { add(JsonPrimitive(it.name)) }
    }

    private fun encode(obj: JsonObject): String = json.encodeToString(JsonObject.serializer(), obj)

    private fun JsonElement.asStringOrNull(): String? =
        (this as? JsonPrimitive)?.takeIf { it.isString }?.content

    /**
     * 使用 Kotlin 接口委托将本次请求的权限档快照绑定到 [CapabilityContext.isPermissionAllowed]，
     * 避免共享上下文与 MCP 实时权限开关脱节。
     */
    private class ScopedCapabilityContext(
        private val delegate: CapabilityContext,
        private val allowedTiers: Set<PermissionTier>,
    ) : CapabilityContext by delegate {
        override fun isPermissionAllowed(tier: PermissionTier): Boolean = tier in allowedTiers
    }

    companion object {
        const val JSONRPC_VERSION: String = "2.0"
        const val PROTOCOL_VERSION: String = "2025-03-26"
        const val SERVER_NAME: String = "petitmeow-mobile-mcp"
        private const val METHOD_NOTIFICATIONS_INITIALIZED = "notifications/initialized"

        const val ERR_PARSE: Int = -32700
        const val ERR_INVALID_REQUEST: Int = -32600
        const val ERR_METHOD_NOT_FOUND: Int = -32601
        const val ERR_INVALID_PARAMS: Int = -32602
        const val ERR_RESOURCE_NOT_FOUND: Int = -32002
    }
}
