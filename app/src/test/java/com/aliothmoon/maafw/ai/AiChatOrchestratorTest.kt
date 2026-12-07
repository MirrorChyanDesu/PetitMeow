package com.aliothmoon.maafw.ai

import com.aliothmoon.maafw.capability.CapabilityContext
import com.aliothmoon.maafw.capability.CapabilityRegistry
import com.aliothmoon.maafw.capability.CapabilityResult
import com.aliothmoon.maafw.capability.CapabilityTool
import com.aliothmoon.maafw.capability.PermissionTier
import com.aliothmoon.maafw.capability.ToolCategory
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import io.mockk.mockk
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.test.runTest
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.atomic.AtomicInteger

class AiChatOrchestratorTest {

    private val emptySchema = buildJsonObject { put("type", "object") }

    private fun createStore(
        enableMaster: Boolean = true,
        chatEnabled: Boolean = true,
        textModel: String = "gpt-test",
    ): AiSettingsStore {
        val store = AiSettingsStore(InMemorySharedPreferences(), JvmAesGcmSecretCipher())
        if (enableMaster) store.acceptConsentAndEnable()
        store.setChatAssistantEnabled(chatEnabled)
        store.setTextModel(textModel)
        store.saveApiKey("sk-test-fake-chat-secret-123456")
        return store
    }

    private fun okResponse(
        content: String = "",
        toolCalls: List<AiToolCall> = emptyList(),
    ): AiClientResult<AiChatResponse> = AiClientResult.Success(
        AiChatResponse(
            content = content,
            toolCalls = toolCalls,
            finishReason = if (toolCalls.isEmpty()) "stop" else "tool_calls",
            model = "gpt-test",
            usage = null,
            latencyMs = 20L,
        ),
    )

    @Test
    fun `read-only tool without confirmation runs automatically and caps auto rounds at 4`() = runTest {
        val readCalls = AtomicInteger(0)
        val readTool = CapabilityTool(
            name = "get_setup_status",
            description = "Inspect setup status",
            category = ToolCategory.STATUS_AND_HEALTH,
            tier = PermissionTier.READ_ONLY,
            inputSchema = emptySchema,
            requiresConfirmationInAi = false,
            execute = { _, _ ->
                val n = readCalls.incrementAndGet()
                CapabilityResult.Success(buildJsonObject { put("step", n) })
            },
        )
        val registry = CapabilityRegistry(listOf(readTool), emptyList())
        val ctx = mockk<CapabilityContext>(relaxed = true)
        val transport = FakeAiChatTransport(
            okResponse(toolCalls = listOf(AiToolCall("c1", "get_setup_status", "{}"))),
            okResponse(toolCalls = listOf(AiToolCall("c2", "get_setup_status", "{}"))),
            okResponse(toolCalls = listOf(AiToolCall("c3", "get_setup_status", "{}"))),
            okResponse(toolCalls = listOf(AiToolCall("c4", "get_setup_status", "{}"))),
            okResponse(content = "Summary after hitting auto round cap."),
        )
        val orchestrator = AiChatOrchestrator(
            settingsStore = createStore(),
            client = transport,
            registry = registry,
            capabilityContext = ctx,
            maxAutoToolRounds = 4,
        )

        assertTrue(orchestrator.sendUserMessage("check everything"))
        assertEquals(4, readCalls.get())
        // 第 5 次请求必须清空 tools 以阻止继续循环
        assertEquals(5, transport.recordedRequests.size)
        assertTrue(transport.recordedRequests.last().tools.isEmpty())
        assertTrue(orchestrator.state.value.pendingApprovals.isEmpty())
        val lastMsg = orchestrator.state.value.messages.last() as ChatDisplayMessage.Assistant
        assertEquals("Summary after hitting auto round cap.", lastMsg.text)
    }

    @Test
    fun `config write and touch tools suspend for PendingToolApproval and reject never executes`() = runTest {
        val writeCount = AtomicInteger(0)
        val writeTool = CapabilityTool(
            name = "manage_redeem_codes",
            description = "Manage redeem codes",
            category = ToolCategory.CONFIG_AND_ASSETS,
            tier = PermissionTier.CONFIG_WRITE,
            inputSchema = emptySchema,
            requiresConfirmationInAi = true,
            execute = { _, _ ->
                writeCount.incrementAndGet()
                CapabilityResult.Success(buildJsonObject { put("added", 1) })
            },
        )
        val registry = CapabilityRegistry(listOf(writeTool), emptyList())
        val ctx = mockk<CapabilityContext>(relaxed = true)
        val transport = FakeAiChatTransport(
            okResponse(
                toolCalls = listOf(
                    AiToolCall(
                        id = "call_write_1",
                        name = "manage_redeem_codes",
                        argumentsJson = """{"action":"add","codes":["XBGD999999"],"uid":"123456789"}""",
                    ),
                ),
            ),
            okResponse(content = "Understood, I did not modify redeem codes."),
        )
        val orchestrator = AiChatOrchestrator(
            settingsStore = createStore(),
            client = transport,
            registry = registry,
            capabilityContext = ctx,
        )

        assertTrue(orchestrator.sendUserMessage("add a code"))
        // 挂起期间零执行
        assertEquals(0, writeCount.get())
        val pending = orchestrator.state.value.pendingApprovals
        assertEquals(1, pending.size)
        assertEquals("manage_redeem_codes", pending[0].toolName)
        assertEquals(PermissionTier.CONFIG_WRITE, pending[0].tier)
        // 确认卡摘要必须脱敏 codes 与 uid
        assertFalse(pending[0].redactedArgsSummary.contains("XBGD999999"))
        assertFalse(pending[0].redactedArgsSummary.contains("123456789"))
        assertTrue(pending[0].redactedArgsSummary.contains(TelemetryScrubber.REDACTED_CODE))

        // 有未处理确认卡时拒绝新消息，避免破坏 tool_call_id 顺序
        assertFalse(orchestrator.sendUserMessage("another message"))
        assertEquals(AiChatErrorCode.PENDING_APPROVALS_FIRST, orchestrator.state.value.lastError?.code)

        // 拒绝后依然零执行，并把拒绝消息回传给模型继续回复
        assertTrue(orchestrator.rejectPending(pending[0].id))
        assertEquals(0, writeCount.get())
        assertTrue(orchestrator.state.value.pendingApprovals.isEmpty())
        val secondReq = transport.recordedRequests[1]
        val toolReply = secondReq.messages.last { it.role == AiMessageRole.TOOL }
        assertTrue(toolReply.content.orEmpty().contains("\"rejected_by_user\":true"))
        val assistantReply = orchestrator.state.value.messages.last() as ChatDisplayMessage.Assistant
        assertEquals("Understood, I did not modify redeem codes.", assistantReply.text)
    }

    @Test
    fun `approvePending executes virtual display tool once and ignores duplicate approval`() = runTest {
        val touchCount = AtomicInteger(0)
        val inputTool = CapabilityTool(
            name = "game_input_text",
            description = "Type text on virtual display",
            category = ToolCategory.INPUT_CONTROL,
            tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
            inputSchema = emptySchema,
            requiresConfirmationInAi = true,
            execute = { _, _ ->
                touchCount.incrementAndGet()
                CapabilityResult.Success(buildJsonObject { put("typed", true) })
            },
        )
        val registry = CapabilityRegistry(listOf(inputTool), emptyList())
        val transport = FakeAiChatTransport(
            okResponse(
                toolCalls = listOf(
                    AiToolCall("call_touch", "game_input_text", """{"text":"SuperSecretText123"}"""),
                ),
            ),
            okResponse(content = "Done typing on virtual display."),
        )
        val orchestrator = AiChatOrchestrator(
            settingsStore = createStore(),
            client = transport,
            registry = registry,
            capabilityContext = mockk(relaxed = true),
        )

        assertTrue(orchestrator.sendUserMessage("type secret"))
        assertEquals(0, touchCount.get())
        val approval = orchestrator.state.value.pendingApprovals.single()
        assertFalse(approval.redactedArgsSummary.contains("SuperSecretText123"))

        assertTrue(orchestrator.approvePending(approval.id))
        assertEquals(1, touchCount.get())
        // 重复审批同一个 id 绝不二次执行
        assertFalse(orchestrator.approvePending(approval.id))
        assertEquals(1, touchCount.get())
        assertTrue(orchestrator.state.value.pendingApprovals.isEmpty())
    }

    @Test
    fun `read-only tool with requiresConfirmationInAi true must also require approval`() = runTest {
        val calls = AtomicInteger(0)
        val sensitiveRead = CapabilityTool(
            name = "sensitive_read",
            description = "Sensitive read",
            category = ToolCategory.STATUS_AND_HEALTH,
            tier = PermissionTier.READ_ONLY,
            inputSchema = emptySchema,
            requiresConfirmationInAi = true,
            execute = { _, _ ->
                calls.incrementAndGet()
                CapabilityResult.Success(buildJsonObject { put("ok", true) })
            },
        )
        val orchestrator = AiChatOrchestrator(
            settingsStore = createStore(),
            client = FakeAiChatTransport(
                okResponse(toolCalls = listOf(AiToolCall("c1", "sensitive_read", "{}"))),
            ),
            registry = CapabilityRegistry(listOf(sensitiveRead), emptyList()),
            capabilityContext = mockk(relaxed = true),
        )

        assertTrue(orchestrator.sendUserMessage("read sensitive"))
        assertEquals(0, calls.get())
        assertEquals(1, orchestrator.state.value.pendingApprovals.size)
    }

    @Test
    fun `mixed batch auto-runs read-only suspends write and preserves tool_call_id order`() = runTest {
        val readCalls = AtomicInteger(0)
        val writeCalls = AtomicInteger(0)
        val readTool = CapabilityTool(
            name = "list_tasks",
            description = "List tasks",
            category = ToolCategory.STATUS_AND_HEALTH,
            tier = PermissionTier.READ_ONLY,
            inputSchema = emptySchema,
            requiresConfirmationInAi = false,
            execute = { _, _ ->
                readCalls.incrementAndGet()
                CapabilityResult.Success(buildJsonObject { put("count", 3) })
            },
        )
        val writeTool = CapabilityTool(
            name = "set_task_enabled",
            description = "Toggle task",
            category = ToolCategory.CONFIG_AND_ASSETS,
            tier = PermissionTier.CONFIG_WRITE,
            inputSchema = emptySchema,
            requiresConfirmationInAi = true,
            execute = { _, _ ->
                writeCalls.incrementAndGet()
                CapabilityResult.Success(buildJsonObject { put("enabled", true) })
            },
        )
        val transport = FakeAiChatTransport(
            okResponse(
                toolCalls = listOf(
                    AiToolCall("id_first_write", "set_task_enabled", """{"task":"Fishing","enabled":true}"""),
                    AiToolCall("id_second_read", "list_tasks", "{}"),
                ),
            ),
            okResponse(content = "Both complete."),
        )
        val orchestrator = AiChatOrchestrator(
            settingsStore = createStore(),
            client = transport,
            registry = CapabilityRegistry(listOf(readTool, writeTool), emptyList()),
            capabilityContext = mockk(relaxed = true),
        )

        assertTrue(orchestrator.sendUserMessage("list and enable"))
        assertEquals(1, readCalls.get())
        assertEquals(0, writeCalls.get())

        val pendingId = orchestrator.state.value.pendingApprovals.single().id
        assertTrue(orchestrator.approvePending(pendingId))
        assertEquals(1, writeCalls.get())

        val toolMsgs = transport.recordedRequests[1].messages.filter { it.role == AiMessageRole.TOOL }
        assertEquals(listOf("id_first_write", "id_second_read"), toolMsgs.map { it.toolCallId })
    }

    @Test
    fun `sendUserMessage blocked when disabled or subswitch off`() = runTest {
        val registry = CapabilityRegistry(emptyList(), emptyList())
        val transport = FakeAiChatTransport()
        val disabled = AiChatOrchestrator(
            settingsStore = createStore(enableMaster = false),
            client = transport,
            registry = registry,
            capabilityContext = mockk(relaxed = true),
        )
        assertFalse(disabled.sendUserMessage("hello"))
        assertEquals(AiChatErrorCode.CONSENT_REQUIRED, disabled.state.value.lastError?.code)
        assertTrue(transport.recordedRequests.isEmpty())

        val subOff = AiChatOrchestrator(
            settingsStore = createStore(enableMaster = true, chatEnabled = false),
            client = transport,
            registry = registry,
            capabilityContext = mockk(relaxed = true),
        )
        assertFalse(subOff.sendUserMessage("hello"))
        assertEquals(AiChatErrorCode.SUBSWITCH_OFF, subOff.state.value.lastError?.code)
        assertTrue(transport.recordedRequests.isEmpty())
    }

    @Test
    fun `approvePending gate failure closes pending tool_calls so next turn stays valid`() = runTest {
        val readCalls = AtomicInteger(0)
        val writeCalls = AtomicInteger(0)
        val readTool = CapabilityTool(
            name = "list_tasks",
            description = "List tasks",
            category = ToolCategory.STATUS_AND_HEALTH,
            tier = PermissionTier.READ_ONLY,
            inputSchema = emptySchema,
            requiresConfirmationInAi = false,
            execute = { _, _ ->
                readCalls.incrementAndGet()
                CapabilityResult.Success(buildJsonObject { put("count", 2) })
            },
        )
        val writeTool = CapabilityTool(
            name = "set_task_enabled",
            description = "Toggle task",
            category = ToolCategory.CONFIG_AND_ASSETS,
            tier = PermissionTier.CONFIG_WRITE,
            inputSchema = emptySchema,
            requiresConfirmationInAi = true,
            execute = { _, _ ->
                writeCalls.incrementAndGet()
                CapabilityResult.Success(buildJsonObject { put("enabled", true) })
            },
        )
        val store = createStore()
        val transport = FakeAiChatTransport(
            okResponse(
                toolCalls = listOf(
                    AiToolCall("call_w", "set_task_enabled", """{"task":"Fishing","enabled":true}"""),
                    AiToolCall("call_r", "list_tasks", "{}"),
                ),
            ),
            okResponse(content = "Recovered cleanly."),
        )
        val orchestrator = AiChatOrchestrator(
            settingsStore = store,
            client = transport,
            registry = CapabilityRegistry(listOf(readTool, writeTool), emptyList()),
            capabilityContext = mockk(relaxed = true),
        )

        assertTrue(orchestrator.sendUserMessage("run mixed"))
        assertEquals(1, readCalls.get())
        val pendingId = orchestrator.state.value.pendingApprovals.single().id

        // 挂起期间关闭总开关，批准必须失败且闭合未完成批次
        store.setEnabled(false)
        assertFalse(orchestrator.approvePending(pendingId))
        assertEquals(0, writeCalls.get())
        assertEquals(AiChatErrorCode.MASTER_DISABLED, orchestrator.state.value.lastError?.code)
        assertTrue(orchestrator.state.value.pendingApprovals.isEmpty())

        // 恢复开关后继续对话，history 中 assistant(tool_calls) 必须紧跟完整有序的 role=tool 响应
        assertTrue(store.setEnabled(true))
        assertTrue(orchestrator.sendUserMessage("follow up"))
        val secondMessages = transport.recordedRequests[1].messages
        val assistantIdx = secondMessages.indexOfFirst {
            it.role == AiMessageRole.ASSISTANT && it.toolCalls.isNotEmpty()
        }
        assertTrue(assistantIdx >= 0)
        val firstTool = secondMessages[assistantIdx + 1]
        val secondTool = secondMessages[assistantIdx + 2]
        assertEquals(AiMessageRole.TOOL, firstTool.role)
        assertEquals("call_w", firstTool.toolCallId)
        assertTrue(firstTool.content.orEmpty().contains("\"cancelled\":true"))
        assertEquals(AiMessageRole.TOOL, secondTool.role)
        assertEquals("call_r", secondTool.toolCallId)
        assertTrue(secondTool.content.orEmpty().contains("\"count\":2"))
        assertEquals(AiMessageRole.USER, secondMessages[assistantIdx + 3].role)
    }

    @Test
    fun `auto and approved tool invocations rethrow CancellationException and close history`() = runTest {
        val cancellingRead = CapabilityTool(
            name = "slow_read",
            description = "Slow read",
            category = ToolCategory.STATUS_AND_HEALTH,
            tier = PermissionTier.READ_ONLY,
            inputSchema = emptySchema,
            requiresConfirmationInAi = false,
            execute = { _, _ -> throw CancellationException("read cancelled") },
        )
        val cancellingWrite = CapabilityTool(
            name = "slow_write",
            description = "Slow write",
            category = ToolCategory.CONFIG_AND_ASSETS,
            tier = PermissionTier.CONFIG_WRITE,
            inputSchema = emptySchema,
            requiresConfirmationInAi = true,
            execute = { _, _ -> throw CancellationException("write cancelled") },
        )
        val transport = FakeAiChatTransport(
            okResponse(toolCalls = listOf(AiToolCall("c_read", "slow_read", "{}"))),
            okResponse(toolCalls = listOf(AiToolCall("c_write", "slow_write", "{}"))),
            okResponse(content = "Still valid after cancellations."),
        )
        val orchestrator = AiChatOrchestrator(
            settingsStore = createStore(),
            client = transport,
            registry = CapabilityRegistry(listOf(cancellingRead, cancellingWrite), emptyList()),
            capabilityContext = mockk(relaxed = true),
        )

        var readCancelled = false
        try {
            orchestrator.sendUserMessage("trigger read cancel")
        } catch (_: CancellationException) {
            readCancelled = true
        }
        assertTrue("Expected CancellationException from auto tool", readCancelled)
        assertFalse(orchestrator.state.value.isBusy)

        assertTrue(orchestrator.sendUserMessage("trigger write pending"))
        val approvalId = orchestrator.state.value.pendingApprovals.single().id
        var writeCancelled = false
        try {
            orchestrator.approvePending(approvalId)
        } catch (_: CancellationException) {
            writeCancelled = true
        }
        assertTrue("Expected CancellationException from approved tool", writeCancelled)
        assertFalse(orchestrator.state.value.isBusy)
        assertTrue(orchestrator.state.value.pendingApprovals.isEmpty())

        assertTrue(orchestrator.sendUserMessage("after both cancels"))
        val finalMsgs = transport.recordedRequests.last().messages
        val toolReplies = finalMsgs.filter { it.role == AiMessageRole.TOOL }
        assertEquals(listOf("c_read", "c_write"), toolReplies.map { it.toolCallId })
        assertTrue(toolReplies.all { it.content.orEmpty().contains("\"cancelled\":true") })
    }

    @Test
    fun `formatRedactedArgs allows up to 1024 chars before truncating`() {
        val medium = "a".repeat(600)
        val mediumSummary = AiChatOrchestrator.formatRedactedArgs(
            toolName = "apply_task_config_batch",
            args = buildJsonObject { put("payload", medium) },
        )
        assertFalse("600-char args should not be truncated at 320", mediumSummary.endsWith("..."))
        assertTrue(mediumSummary.contains(medium))

        val huge = "b".repeat(1_400)
        val hugeSummary = AiChatOrchestrator.formatRedactedArgs(
            toolName = "apply_task_config_batch",
            args = buildJsonObject { put("payload", huge) },
        )
        assertTrue(hugeSummary.endsWith("..."))
        assertEquals(1_024 + 3, hugeSummary.length)
    }
}
