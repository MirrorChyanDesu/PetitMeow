package com.aliothmoon.maafw.runner

import org.junit.Assert.assertEquals
import org.junit.Test

class AgentOutputTextTest {

    private fun output(vararg lines: String) = RunnerEvent.AgentOutput(lines.joinToString("\n"), fromStderr = false)

    @Test
    fun `a batch without html stays whole`() {
        val batch = output("first log", "second log")
        assertEquals(listOf(batch), batch.splitUserFacing())
    }

    /** go-service 的 ERR 日志与紧跟着的 HTML 警告常被攒进同一批 */
    @Test
    fun `html lines are split out of a mixed batch`() {
        val batch = output("ERR resolution check failed", "<span>警告</span> <br/>已停止", "next log", "another log")
        assertEquals(
            listOf(
                output("ERR resolution check failed"),
                output("<span>警告</span> <br/>已停止"),
                output("next log", "another log"),
            ),
            batch.splitUserFacing(),
        )
    }

    @Test
    fun `adjacent html lines stay together`() {
        val batch = output("<b>one</b>", "<b>two</b>")
        assertEquals(listOf(batch), batch.splitUserFacing())
    }

    /** go-service 的模板除了 span / div / br，还有表格和内联样式 */
    @Test
    fun `table and style tags count as html`() {
        assertEquals(true, isUserFacingAgentLine("""<table style="width: 100%;"><tr><td>武器</td></tr></table>"""))
        assertEquals(true, isUserFacingAgentLine("<style>.card { color: red; }</style><div>卡片</div>"))
        assertEquals(false, isUserFacingAgentLine("map<string, int> table"))
    }

    @Test
    fun `the stream is kept on every part`() {
        val batch = RunnerEvent.AgentOutput("log\n<b>html</b>", fromStderr = true)
        assertEquals(listOf(true, true), batch.splitUserFacing().map { it.fromStderr })
    }

    @Test
    fun `structured petit lines are parsed and split individually on stdout`() {
        val batch = output(
            "[petit-agent] debug boot",
            "@@PETIT:INFO@@ 开始批量兑换：共 11 个",
            "@@PETIT:OK@@ [1/11] CODE_A -> 兑换成功",
            "@@PETIT:WARN@@ [2/11] CODE_B -> 兑换码已被使用",
            "@@PETIT:ERR@@ 截屏失败",
            "[petit-agent] tail diag",
        )
        val parts = batch.splitUserFacing()
        assertEquals(6, parts.size)
        val composer = RunLogComposer()
        val entries = parts.mapIndexed { idx, ev -> composer.compose(ev, idx.toLong(), 100L, RunLogContext())!! }
        assertEquals(
            listOf(
                RunLogKind.Agent,
                RunLogKind.Info,
                RunLogKind.Success,
                RunLogKind.Warning,
                RunLogKind.Error,
                RunLogKind.Agent,
            ),
            entries.map { it.kind },
        )
        assertEquals(listOf(false, true, true, true, true, false), entries.map { it.isEssential })
        assertEquals("[1/11] CODE_A -> 兑换成功", parseStructuredAgentLine(parts[2].line)?.text)
        assertEquals("[1/11] CODE_A -> 兑换成功", parts[2].toLogText())
    }

    @Test
    fun `structured petit prefix on stderr stays AgentError`() {
        val ev = RunnerEvent.AgentOutput("@@PETIT:OK@@ spoofed", fromStderr = true)
        val entry = RunLogComposer().compose(ev, 1L, 100L, RunLogContext())!!
        assertEquals(RunLogKind.AgentError, entry.kind)
        assertEquals(false, entry.isEssential)
    }
}
