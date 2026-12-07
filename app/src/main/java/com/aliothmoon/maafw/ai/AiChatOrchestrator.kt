package com.aliothmoon.maafw.ai

import com.aliothmoon.maafw.capability.CapabilityContext
import com.aliothmoon.maafw.capability.CapabilityRegistry
import com.aliothmoon.maafw.capability.CapabilityResult
import com.aliothmoon.maafw.capability.CapabilityTool
import com.aliothmoon.maafw.capability.PermissionTier
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import java.util.UUID

/** 等待用户显式批准或拒绝的敏感工具调用确认卡。 */
data class PendingToolApproval(
    val id: String,
    val toolCallId: String,
    val toolName: String,
    val tier: PermissionTier,
    val description: String,
    val redactedArgsSummary: String,
    val createdAtMs: Long,
)

enum class ToolExecutionStatus {
    AUTO_SUCCEEDED,
    AUTO_FAILED,
    APPROVED_SUCCEEDED,
    APPROVED_FAILED,
    REJECTED,
}

sealed interface ChatDisplayMessage {
    val id: String
    val timestampMs: Long

    data class User(
        override val id: String,
        val text: String,
        override val timestampMs: Long,
    ) : ChatDisplayMessage

    data class Assistant(
        override val id: String,
        val text: String,
        override val timestampMs: Long,
    ) : ChatDisplayMessage

    data class ToolEvent(
        override val id: String,
        val toolName: String,
        val tier: PermissionTier,
        val status: ToolExecutionStatus,
        val summary: String,
        override val timestampMs: Long,
    ) : ChatDisplayMessage
}

enum class AiChatErrorCode {
    CONSENT_REQUIRED,
    MASTER_DISABLED,
    SUBSWITCH_OFF,
    MISSING_TEXT_MODEL,
    PENDING_APPROVALS_FIRST,
    UNKNOWN_APPROVAL_ID,
    CLIENT_ERROR,
}

data class AiChatError(
    val code: AiChatErrorCode,
    val detail: String? = null,
    val clientError: AiClientError? = null,
)

data class AiChatState(
    val messages: List<ChatDisplayMessage> = emptyList(),
    val pendingApprovals: List<PendingToolApproval> = emptyList(),
    val isBusy: Boolean = false,
    val lastError: AiChatError? = null,
)

/**
 * 内置 BYOK 对话助手编排器（基于 `capability/` [CapabilityRegistry] Function Calling）。
 *
 * 与 `mcp/` 零耦合；核心安全不变量：
 * 1. 仅在 `enabled && consentAccepted && chatAssistantEnabled` 下工作；
 * 2. 仅 `PermissionTier.READ_ONLY && !tool.requiresConfirmationInAi` 的工具可自动执行，
 *    单轮最多连续 [maxAutoToolRounds]（默认 4）次自动调用防死循环；
 * 3. **任何 `CONFIG_WRITE` / `VIRTUAL_DISPLAY_CONTROL` 或 `requiresConfirmationInAi == true` 的工具
 *    必须挂起为 [PendingToolApproval]**，仅当用户显式调用 [approvePending] 才执行；
 *    调用 [rejectPending] 绝不执行工具，而是把拒绝结果回传给模型继续对话；
 * 4. 审批卡参数摘要与回传给模型的工具输出均经 [AiSecretScrubber] 脱敏。
 */
class AiChatOrchestrator(
    private val settingsStore: AiSettingsStore,
    private val client: AiChatTransport,
    private val registry: CapabilityRegistry,
    private val capabilityContext: CapabilityContext,
    maxAutoToolRounds: Int = DEFAULT_MAX_AUTO_TOOL_ROUNDS,
    private val exposedTiers: Set<PermissionTier> = PermissionTier.entries.toSet(),
    private val clockMs: () -> Long = System::currentTimeMillis,
    private val idGenerator: () -> String = { UUID.randomUUID().toString() },
) {
    private val maxRounds: Int = maxAutoToolRounds.coerceIn(1, MAX_ALLOWED_AUTO_ROUNDS)
    private val mutex = Mutex()

    private val history = ArrayList<AiChatMessage>()
    private val displayMessages = ArrayList<ChatDisplayMessage>()
    private val pendingDetails = LinkedHashMap<String, InternalPendingCall>()
    private var activeBatch: PendingToolBatch? = null

    private val _state = MutableStateFlow(AiChatState())
    val state: StateFlow<AiChatState> = _state.asStateFlow()

    private data class InternalPendingCall(
        val card: PendingToolApproval,
        val tool: CapabilityTool,
        val args: JsonObject,
    )

    /**
     * 同一条 assistant `tool_calls` 响应可能同时包含多个调用（含只读与需审批混合）。
     * OpenAI 协议要求按顺序补齐每个 `tool_call_id` 对应的 `role=tool` 消息后才能继续下一轮。
     */
    private class PendingToolBatch(
        val orderedCalls: List<AiToolCall>,
        val resolvedMessages: MutableMap<String, AiChatMessage> = LinkedHashMap(),
    ) {
        fun isComplete(): Boolean = orderedCalls.all { it.id in resolvedMessages }
        fun orderedResults(): List<AiChatMessage> = orderedCalls.mapNotNull { resolvedMessages[it.id] }
    }

    /**
     * 按本次调用已授权档位覆写 `isPermissionAllowed`，与 `mcp/` 权限配置彻底隔离：
     * - 自动执行固定仅放行 `READ_ONLY`；
     * - 用户显式批准 `PendingToolApproval` 后仅放行该工具所属单一档位。
     */
    private class AiScopedCapabilityContext(
        private val delegate: CapabilityContext,
        private val grantedTiers: Set<PermissionTier>,
    ) : CapabilityContext by delegate {
        override fun isPermissionAllowed(tier: PermissionTier): Boolean =
            tier in grantedTiers
    }

    /** 发送一条用户消息；若未启用、未同意或仍有未处理确认卡，返回 `false` 并更新错误态。 */
    suspend fun sendUserMessage(rawText: String): Boolean = mutex.withLock {
        val text = rawText.trim()
        if (text.isEmpty()) return false

        val gateError = checkGateError()
        if (gateError != null) {
            publishState(isBusy = false, lastError = gateError)
            return false
        }
        if (pendingDetails.isNotEmpty() || activeBatch != null) {
            publishState(
                isBusy = false,
                lastError = AiChatError(AiChatErrorCode.PENDING_APPROVALS_FIRST),
            )
            return false
        }

        val now = clockMs()
        displayMessages.add(ChatDisplayMessage.User(id = idGenerator(), text = text, timestampMs = now))
        history.add(AiChatMessage(role = AiMessageRole.USER, content = text))
        trimHistoryLocked()
        publishState(isBusy = true, lastError = null)

        runAssistantLoopLocked(initialAutoRounds = 0)
        true
    }

    /** 显式批准一条挂起的敏感工具调用；审批 id 原子消费，防止双击重复执行。 */
    suspend fun approvePending(approvalId: String): Boolean = mutex.withLock {
        val pending = pendingDetails[approvalId]
        if (pending == null) {
            publishState(
                isBusy = false,
                lastError = AiChatError(AiChatErrorCode.UNKNOWN_APPROVAL_ID),
            )
            return false
        }
        val gateError = checkGateError()
        if (gateError != null) {
            // 为未闭合的 assistant(tool_calls) 补齐 cancelled tool 响应，避免恢复配置后持续 HTTP 400
            abortPendingBatchLocked(reason = "gate_blocked:${gateError.code.name.lowercase()}")
            publishState(isBusy = false, lastError = gateError)
            return false
        }

        // 先移除再执行，确保异常或重入都不会重复触发写配置/触控
        pendingDetails.remove(approvalId)
        publishState(isBusy = true, lastError = null)

        val apiKey = settingsStore.readApiKey()
        val granted = setOf(pending.tool.tier)
        val result = try {
            registry.invokeTool(
                name = pending.tool.name,
                args = pending.args,
                allowedTiers = granted,
                ctx = AiScopedCapabilityContext(capabilityContext, granted),
            )
        } catch (ce: CancellationException) {
            abortPendingBatchLocked(reason = "cancelled")
            publishState(isBusy = false, lastError = null)
            throw ce
        } catch (e: Exception) {
            CapabilityResult.Failure(
                code = "execution_exception",
                message = AiSecretScrubber.scrubError(e.message, "Tool execution failed.", apiKey),
            )
        }

        val encodedResult = encodeToolResult(pending.tool.name, result, apiKey)
        val ok = result is CapabilityResult.Success
        displayMessages.add(
            ChatDisplayMessage.ToolEvent(
                id = idGenerator(),
                toolName = pending.tool.name,
                tier = pending.tool.tier,
                status = if (ok) ToolExecutionStatus.APPROVED_SUCCEEDED else ToolExecutionStatus.APPROVED_FAILED,
                summary = summarizeToolResult(result, apiKey),
                timestampMs = clockMs(),
            ),
        )
        recordBatchResolutionLocked(
            toolCallId = pending.card.toolCallId,
            toolName = pending.tool.name,
            contentJson = encodedResult,
        )
        true
    }

    /** 拒绝一条挂起的工具调用：**绝不执行**，把拒绝结果回传模型继续对话。 */
    suspend fun rejectPending(approvalId: String, reason: String? = null): Boolean = mutex.withLock {
        val pending = pendingDetails.remove(approvalId)
        if (pending == null) {
            publishState(
                isBusy = false,
                lastError = AiChatError(AiChatErrorCode.UNKNOWN_APPROVAL_ID),
            )
            return false
        }

        val apiKey = settingsStore.readApiKey()
        val cleanReason = reason?.trim()?.takeIf { it.isNotEmpty() }
            ?.let { AiSecretScrubber.scrubError(it, "User rejected.", apiKey, maxLength = 160) }
        val rejectionJson = buildJsonObject {
            put("ok", false)
            put("rejected_by_user", true)
            put("tool", pending.tool.name)
            put(
                "message",
                cleanReason ?: "User rejected this tool call. Do not retry without explicit instruction.",
            )
        }.toString()

        displayMessages.add(
            ChatDisplayMessage.ToolEvent(
                id = idGenerator(),
                toolName = pending.tool.name,
                tier = pending.tool.tier,
                status = ToolExecutionStatus.REJECTED,
                summary = cleanReason ?: "rejected_by_user",
                timestampMs = clockMs(),
            ),
        )
        publishState(isBusy = true, lastError = null)
        recordBatchResolutionLocked(
            toolCallId = pending.card.toolCallId,
            toolName = pending.tool.name,
            contentJson = rejectionJson,
        )
        true
    }

    /** 清空对话历史与全部挂起确认卡。 */
    suspend fun clearConversation() = mutex.withLock {
        history.clear()
        displayMessages.clear()
        pendingDetails.clear()
        activeBatch = null
        publishState(isBusy = false, lastError = null)
    }

    /**
     * 安全中止未完成批次并闭合 `history` 末尾的 `assistant(tool_calls)`：
     * - 保留同批次已执行工具的真实 `role=tool` 结果，仅为未决议项补齐 `cancelled` 响应；
     * - 若已无活跃批次但末尾意外残留孤立 `assistant(tool_calls)`，则直接回滚该消息。
     */
    private fun abortPendingBatchLocked(
        reason: String,
        inFlightBatch: PendingToolBatch? = null,
    ) {
        val batch = inFlightBatch ?: activeBatch
        if (batch != null) {
            for (call in batch.orderedCalls) {
                if (call.id !in batch.resolvedMessages) {
                    batch.resolvedMessages[call.id] = AiChatMessage(
                        role = AiMessageRole.TOOL,
                        toolCallId = call.id,
                        name = call.name,
                        content = buildJsonObject {
                            put("ok", false)
                            put("cancelled", true)
                            put("tool", call.name)
                            put("reason", reason)
                        }.toString(),
                    )
                }
            }
            history.addAll(batch.orderedResults())
            trimHistoryLocked()
        } else if (
            history.lastOrNull()?.let { it.role == AiMessageRole.ASSISTANT && it.toolCalls.isNotEmpty() } == true
        ) {
            history.removeAt(history.lastIndex)
        }
        pendingDetails.clear()
        activeBatch = null
    }

    private suspend fun recordBatchResolutionLocked(
        toolCallId: String,
        toolName: String,
        contentJson: String,
    ) {
        val batch = activeBatch
        if (batch == null) {
            publishState(isBusy = false, lastError = null)
            return
        }
        batch.resolvedMessages[toolCallId] = AiChatMessage(
            role = AiMessageRole.TOOL,
            toolCallId = toolCallId,
            name = toolName,
            content = contentJson,
        )
        if (!batch.isComplete()) {
            // 同批次仍有其他待审批项，保持等待状态
            publishState(isBusy = false, lastError = null)
            return
        }
        history.addAll(batch.orderedResults())
        activeBatch = null
        trimHistoryLocked()

        val gateError = checkGateError()
        if (gateError != null) {
            publishState(isBusy = false, lastError = gateError)
            return
        }
        runAssistantLoopLocked(initialAutoRounds = 0)
    }

    private suspend fun runAssistantLoopLocked(initialAutoRounds: Int) {
        var autoRounds = initialAutoRounds
        val toolDefs = buildToolDefinitions()

        while (true) {
            val settings = settingsStore.current()
            val allowToolsThisCall = autoRounds < maxRounds && toolDefs.isNotEmpty()
            val requestMessages = buildList(history.size + 1) {
                add(AiChatMessage(role = AiMessageRole.SYSTEM, content = SYSTEM_PROMPT))
                addAll(history)
                if (!allowToolsThisCall && autoRounds >= maxRounds) {
                    add(
                        AiChatMessage(
                            role = AiMessageRole.SYSTEM,
                            content = "Auto tool call limit reached for this turn. Summarize findings directly without calling more tools.",
                        ),
                    )
                }
            }
            val request = AiChatRequest(
                model = settings.textModel,
                messages = requestMessages,
                tools = if (allowToolsThisCall) toolDefs else emptyList(),
                temperature = 0.2,
                maxTokens = 1200,
            )

            val res = try {
                client.chatCompletion(request)
            } catch (ce: CancellationException) {
                publishState(isBusy = false, lastError = null)
                throw ce
            }
            when (res) {
                is AiClientResult.Failure -> {
                    publishState(
                        isBusy = false,
                        lastError = AiChatError(
                            code = AiChatErrorCode.CLIENT_ERROR,
                            detail = formatClientError(res.error),
                            clientError = res.error,
                        ),
                    )
                    return
                }
                is AiClientResult.Success -> {
                    val reply = res.value
                    val apiKey = settingsStore.readApiKey()
                    val cleanText = AiSecretScrubber.scrub(reply.content.trim(), apiKey)

                    if (reply.toolCalls.isEmpty() || !allowToolsThisCall) {
                        if (cleanText.isNotEmpty()) {
                            history.add(AiChatMessage(role = AiMessageRole.ASSISTANT, content = cleanText))
                            displayMessages.add(
                                ChatDisplayMessage.Assistant(
                                    id = idGenerator(),
                                    text = cleanText,
                                    timestampMs = clockMs(),
                                ),
                            )
                        }
                        trimHistoryLocked()
                        publishState(isBusy = false, lastError = null)
                        return
                    }

                    // 记录 assistant 发出的 tool_calls 消息
                    history.add(
                        AiChatMessage(
                            role = AiMessageRole.ASSISTANT,
                            content = cleanText.takeIf { it.isNotEmpty() },
                            toolCalls = reply.toolCalls,
                        ),
                    )
                    if (cleanText.isNotEmpty()) {
                        displayMessages.add(
                            ChatDisplayMessage.Assistant(
                                id = idGenerator(),
                                text = cleanText,
                                timestampMs = clockMs(),
                            ),
                        )
                    }

                    val batch = PendingToolBatch(orderedCalls = reply.toolCalls)
                    for (call in reply.toolCalls) {
                        val tool = registry.findTool(call.name)
                        if (tool == null || tool.tier !in exposedTiers) {
                            batch.resolvedMessages[call.id] = AiChatMessage(
                                role = AiMessageRole.TOOL,
                                toolCallId = call.id,
                                name = call.name,
                                content = buildJsonObject {
                                    put("ok", false)
                                    put("error", "unknown_tool")
                                    put("tool", call.name)
                                }.toString(),
                            )
                            continue
                        }

                        val parsedArgs = parseToolArgs(call.argumentsJson)
                        if (parsedArgs == null) {
                            batch.resolvedMessages[call.id] = AiChatMessage(
                                role = AiMessageRole.TOOL,
                                toolCallId = call.id,
                                name = call.name,
                                content = buildJsonObject {
                                    put("ok", false)
                                    put("error", "invalid_arguments_json")
                                }.toString(),
                            )
                            continue
                        }

                        if (requiresUserApproval(tool)) {
                            val approvalId = idGenerator()
                            val card = PendingToolApproval(
                                id = approvalId,
                                toolCallId = call.id,
                                toolName = tool.name,
                                tier = tool.tier,
                                description = tool.description,
                                redactedArgsSummary = formatRedactedArgs(tool.name, parsedArgs, apiKey),
                                createdAtMs = clockMs(),
                            )
                            pendingDetails[approvalId] = InternalPendingCall(
                                card = card,
                                tool = tool,
                                args = parsedArgs,
                            )
                        } else {
                            // 仅 READ_ONLY 且 !requiresConfirmationInAi 允许自动执行
                            val readOnlyTier = setOf(PermissionTier.READ_ONLY)
                            val toolResult = try {
                                registry.invokeTool(
                                    name = tool.name,
                                    args = parsedArgs,
                                    allowedTiers = readOnlyTier,
                                    ctx = AiScopedCapabilityContext(capabilityContext, readOnlyTier),
                                )
                            } catch (ce: CancellationException) {
                                abortPendingBatchLocked(reason = "cancelled", inFlightBatch = batch)
                                publishState(isBusy = false, lastError = null)
                                throw ce
                            } catch (e: Exception) {
                                CapabilityResult.Failure(
                                    code = "execution_exception",
                                    message = AiSecretScrubber.scrubError(e.message, "Tool execution failed.", apiKey),
                                )
                            }
                            val ok = toolResult is CapabilityResult.Success
                            displayMessages.add(
                                ChatDisplayMessage.ToolEvent(
                                    id = idGenerator(),
                                    toolName = tool.name,
                                    tier = tool.tier,
                                    status = if (ok) ToolExecutionStatus.AUTO_SUCCEEDED else ToolExecutionStatus.AUTO_FAILED,
                                    summary = summarizeToolResult(toolResult, apiKey),
                                    timestampMs = clockMs(),
                                ),
                            )
                            batch.resolvedMessages[call.id] = AiChatMessage(
                                role = AiMessageRole.TOOL,
                                toolCallId = call.id,
                                name = tool.name,
                                content = encodeToolResult(tool.name, toolResult, apiKey),
                            )
                        }
                    }

                    if (!batch.isComplete()) {
                        activeBatch = batch
                        publishState(isBusy = false, lastError = null)
                        return
                    }

                    history.addAll(batch.orderedResults())
                    autoRounds++
                    trimHistoryLocked()
                    publishState(isBusy = true, lastError = null)
                }
            }
        }
    }

    private fun buildToolDefinitions(): List<AiToolDefinition> =
        registry.listTools(exposedTiers).map { tool ->
            AiToolDefinition(
                name = tool.name,
                description = tool.description,
                parametersSchema = tool.inputSchema,
            )
        }

    private fun checkGateError(): AiChatError? {
        val settings = settingsStore.current()
        return when {
            !settings.consentAccepted -> AiChatError(AiChatErrorCode.CONSENT_REQUIRED)
            !settings.enabled -> AiChatError(AiChatErrorCode.MASTER_DISABLED)
            !settings.chatAssistantEnabled -> AiChatError(AiChatErrorCode.SUBSWITCH_OFF)
            settings.textModel.isBlank() -> AiChatError(AiChatErrorCode.MISSING_TEXT_MODEL)
            else -> null
        }
    }

    private fun trimHistoryLocked() {
        while (history.size > MAX_HISTORY_MESSAGES) {
            history.removeAt(0)
            // 避免把 assistant(tool_calls) 裁掉后留下孤立的 role=tool 消息破坏 OpenAI 协议
            while (history.isNotEmpty() && history.first().role == AiMessageRole.TOOL) {
                history.removeAt(0)
            }
        }
    }

    private fun publishState(isBusy: Boolean, lastError: AiChatError?) {
        _state.value = AiChatState(
            messages = displayMessages.toList(),
            pendingApprovals = pendingDetails.values.map { it.card },
            isBusy = isBusy,
            lastError = lastError,
        )
    }

    private fun parseToolArgs(raw: String): JsonObject? {
        val trimmed = raw.trim()
        if (trimmed.isEmpty()) return EMPTY_JSON_OBJECT
        return runCatching {
            JSON.parseToJsonElement(trimmed) as? JsonObject
        }.getOrNull()
    }

    private fun encodeToolResult(
        toolName: String,
        result: CapabilityResult,
        apiKey: String?,
    ): String {
        val raw = when (result) {
            is CapabilityResult.Success -> buildJsonObject {
                put("ok", true)
                put("tool", toolName)
                put("data", redactJsonElement(toolName, null, result.data, apiKey))
                if (result.imageBlocks.isNotEmpty()) {
                    put("image_count", result.imageBlocks.size)
                    put(
                        "images_meta",
                        buildJsonArray {
                            result.imageBlocks.forEach { img ->
                                add(
                                    buildJsonObject {
                                        put("mime_type", img.mimeType)
                                        put("width", img.width)
                                        put("height", img.height)
                                    },
                                )
                            }
                        },
                    )
                }
            }.toString()
            is CapabilityResult.Failure -> buildJsonObject {
                put("ok", false)
                put("tool", toolName)
                put("code", result.code)
                put("message", AiSecretScrubber.scrubError(result.message, result.code, apiKey))
                put("retryable", result.retryable)
            }.toString()
        }
        val scrubbed = AiSecretScrubber.scrub(raw, apiKey)
        return if (scrubbed.length <= MAX_TOOL_RESULT_CHARS) {
            scrubbed
        } else {
            scrubbed.take(MAX_TOOL_RESULT_CHARS) + "...(truncated)"
        }
    }

    private fun summarizeToolResult(result: CapabilityResult, apiKey: String?): String = when (result) {
        is CapabilityResult.Success -> {
            val preview = AiSecretScrubber.scrub(result.data.toString(), apiKey)
            if (preview.length <= MAX_DISPLAY_SUMMARY_CHARS) preview
            else preview.take(MAX_DISPLAY_SUMMARY_CHARS) + "..."
        }
        is CapabilityResult.Failure -> AiSecretScrubber.scrubError(
            rawMessage = "${result.code}: ${result.message}",
            fallback = result.code,
            apiKey = apiKey,
            maxLength = MAX_DISPLAY_SUMMARY_CHARS,
        )
    }

    private fun formatClientError(error: AiClientError): String = when (error) {
        is AiClientError.InvalidConfig -> error.message
        is AiClientError.QuotaExceeded -> "Daily quota reached (${error.used}/${error.limit})."
        is AiClientError.RedirectBlocked -> "HTTP ${error.statusCode} redirect blocked."
        is AiClientError.HttpError -> "HTTP ${error.statusCode}: ${error.message}"
        is AiClientError.NetworkError -> error.message
        is AiClientError.ParseError -> error.message
    }

    companion object {
        const val DEFAULT_MAX_AUTO_TOOL_ROUNDS = 4
        private const val MAX_ALLOWED_AUTO_ROUNDS = 8
        private const val MAX_HISTORY_MESSAGES = 40
        private const val MAX_TOOL_RESULT_CHARS = 8_000
        // 本地 UI 确认卡适当放宽至 1024 字符便于复核批量配置，日志与执行回显仍走短截断
        private const val MAX_ARGS_SUMMARY_CHARS = 1_024
        private const val MAX_DISPLAY_SUMMARY_CHARS = 220
        private val EMPTY_JSON_OBJECT = JsonObject(emptyMap())
        private val JSON = Json { ignoreUnknownKeys = true }

        private val SYSTEM_PROMPT =
            "You are the built-in PetitMeow assistant. " +
                "Help the user inspect status, tasks, anchors, and logs, and propose safe configuration or virtual display actions via the declared tools. " +
                "Write and virtual display control tools require explicit user confirmation; if the user rejects a call, respect the decision and do not retry it automatically. " +
                "Never ask for or output player UIDs, passwords, unlock PINs, API keys, or raw unmasked secrets. " +
                "Never attempt to bypass CAPTCHA or human verification, trigger in-app purchases, spend currency without instruction, or log out accounts."

        /** 任何非只读档位或显式声明需确认的工具都必须挂起等待用户批准。 */
        fun requiresUserApproval(tool: CapabilityTool): Boolean =
            tool.tier != PermissionTier.READ_ONLY || tool.requiresConfirmationInAi

        /** 生成展示在确认卡上的脱敏参数摘要。 */
        internal fun formatRedactedArgs(
            toolName: String,
            args: JsonObject,
            apiKey: String? = null,
        ): String {
            if (args.isEmpty()) return "{}"
            val redacted = redactJsonElement(toolName, null, args, apiKey).toString()
            val clean = AiSecretScrubber.scrub(redacted, apiKey)
            return if (clean.length <= MAX_ARGS_SUMMARY_CHARS) clean
            else clean.take(MAX_ARGS_SUMMARY_CHARS) + "..."
        }

        private fun redactJsonElement(
            toolName: String,
            parentKey: String?,
            element: JsonElement,
            apiKey: String?,
            depth: Int = 0,
        ): JsonElement {
            if (depth > 6) return JsonPrimitive("[TRUNCATED]")
            if (parentKey != null) {
                val lowerKey = parentKey.lowercase()
                if (toolName == "game_input_text" && lowerKey == "text") {
                    return JsonPrimitive(TelemetryScrubber.REDACTED_SECRET)
                }
                if (toolName == "manage_redeem_codes" && (lowerKey == "codes" || lowerKey == "code")) {
                    return JsonPrimitive(TelemetryScrubber.REDACTED_CODE)
                }
                if (TelemetryScrubber.isSensitiveKey(parentKey)) {
                    return JsonPrimitive(TelemetryScrubber.redactionForKey(parentKey))
                }
            }
            return when (element) {
                is JsonObject -> buildJsonObject {
                    element.forEach { (k, v) ->
                        put(k, redactJsonElement(toolName, k, v, apiKey, depth + 1))
                    }
                }
                is JsonArray -> buildJsonArray {
                    element.forEach { item ->
                        add(redactJsonElement(toolName, null, item, apiKey, depth + 1))
                    }
                }
                is JsonPrimitive -> {
                    if (element.isString) {
                        JsonPrimitive(AiSecretScrubber.scrub(element.content, apiKey))
                    } else {
                        element
                    }
                }
            }
        }
    }
}
