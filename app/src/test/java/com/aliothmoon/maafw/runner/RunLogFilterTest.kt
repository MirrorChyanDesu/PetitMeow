package com.aliothmoon.maafw.runner

import com.aliothmoon.maafw.i18n.uiTextFromFramework
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.long
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.time.LocalDateTime
import java.time.ZoneOffset

class RunLogFilterTest {

    private fun entry(
        id: Long,
        kind: RunLogKind,
        text: String,
        atMillis: Long = 1_700_000_000_000L + id * 100L,
        detail: String? = null,
        task: RunLogTaskMark? = null,
    ) = RunLogEntry(
        id = id,
        atMillis = atMillis,
        kind = kind,
        text = uiTextFromFramework(text),
        detail = detail,
        task = task,
    )

    @Test
    fun `severity filtering preserves accurate badge counts across base stream`() {
        val base = listOf(
            entry(1, RunLogKind.Info, "booting system"),
            entry(2, RunLogKind.Focus, "focus hint"),
            entry(3, RunLogKind.Agent, "agent stdout heartbeat"),
            entry(4, RunLogKind.Verbose, "verbose callback dump"),
            entry(5, RunLogKind.Success, "connected ok"),
            entry(6, RunLogKind.Warning, "low battery warning"),
            entry(7, RunLogKind.Error, "task failed"),
            entry(8, RunLogKind.AgentError, "stderr traceback"),
        )

        val errOnly = filterRunLogEntries(base, RunLogFilterState(severity = LogSeverityFilter.ERROR))
        assertEquals(listOf(7L, 8L), errOnly.entries.map { it.id })
        assertEquals(listOf(0, 1), errOnly.errorPositions)
        assertEquals(8, errOnly.totalCount)
        assertEquals(4, errOnly.infoCount)
        assertEquals(1, errOnly.successCount)
        assertEquals(1, errOnly.warnCount)
        assertEquals(2, errOnly.errorCount)

        val warnOnly = filterRunLogEntries(base, RunLogFilterState(severity = LogSeverityFilter.WARN))
        assertEquals(listOf(6L), warnOnly.entries.map { it.id })
        assertTrue(warnOnly.errorPositions.isEmpty())
        assertEquals(2, warnOnly.errorCount)

        val okOnly = filterRunLogEntries(base, RunLogFilterState(severity = LogSeverityFilter.SUCCESS))
        assertEquals(listOf(5L), okOnly.entries.map { it.id })
        assertEquals(1, okOnly.successCount)

        val all = filterRunLogEntries(base, RunLogFilterState(severity = LogSeverityFilter.ALL))
        assertEquals(8, all.entries.size)
        assertEquals(listOf(6, 7), all.errorPositions)
    }

    @Test
    fun `inferLogChannel classifies all six channels without false substring hits`() {
        // NAV
        assertEquals(LogChannel.NAV, inferLogChannel(entry(1, RunLogKind.Info, "[nav] moving to dock")))
        assertEquals(LogChannel.NAV, inferLogChannel(entry(2, RunLogKind.Agent, "island_reprobe started")))
        assertEquals(LogChannel.NAV, inferLogChannel(entry(3, RunLogKind.Info, "astar route pose=(12,34)")))
        assertEquals(LogChannel.NAV, inferLogChannel(entry(4, RunLogKind.Info, "map loaded")))

        // VISION
        assertEquals(LogChannel.VISION, inferLogChannel(entry(5, RunLogKind.Info, "fish bite detected on redline")))
        assertEquals(LogChannel.VISION, inferLogChannel(entry(6, RunLogKind.Agent, "coral onnx infer 14ms")))
        assertEquals(LogChannel.VISION, inferLogChannel(entry(7, RunLogKind.Info, "ocr template beacon hit")))
        assertEquals(LogChannel.VISION, inferLogChannel(entry(8, RunLogKind.Info, "vision roi ready")))

        // AGENT (raw @@PETIT prefix always routes to AGENT; plain Agent/AgentError falls back to AGENT)
        assertEquals(LogChannel.AGENT, inferLogChannel(entry(9, RunLogKind.Info, "@@PETIT:INFO@@ heartbeat")))
        assertEquals(LogChannel.AGENT, inferLogChannel(entry(10, RunLogKind.Info, "@@PETIT:WARN@@ fish check")))
        assertEquals(LogChannel.AGENT, inferLogChannel(entry(11, RunLogKind.Agent, "worker initialized")))
        assertEquals(LogChannel.AGENT, inferLogChannel(entry(12, RunLogKind.AgentError, "ValueError: bad state")))

        // FRAMEWORK
        assertEquals(LogChannel.FRAMEWORK, inferLogChannel(entry(13, RunLogKind.Info, "maafw pipeline node callback")))
        assertEquals(LogChannel.FRAMEWORK, inferLogChannel(entry(14, RunLogKind.Verbose, "raw dump")))
        assertEquals(
            LogChannel.FRAMEWORK,
            inferLogChannel(
                entry(
                    15,
                    RunLogKind.Info,
                    "starting daily",
                    task = RunLogTaskMark(RunLogTaskEdge.Start, "Daily"),
                ),
            ),
        )

        // APP
        assertEquals(LogChannel.APP, inferLogChannel(entry(16, RunLogKind.Info, "mcp bridge listening")))
        assertEquals(LogChannel.APP, inferLogChannel(entry(17, RunLogKind.Info, "ai assistant request ok")))
        assertEquals(LogChannel.APP, inferLogChannel(entry(18, RunLogKind.Info, "overlay attached")))

        // SYSTEM (default + word-boundary protection against fail/wait/bitmap/selfish)
        assertEquals(LogChannel.SYSTEM, inferLogChannel(entry(19, RunLogKind.Info, "device wake completed")))
        assertEquals(LogChannel.SYSTEM, inferLogChannel(entry(20, RunLogKind.Warning, "wait fail bitmap selfish")))
    }

    @Test
    fun `channel filter narrows entries while keeping base channel counts`() {
        val base = listOf(
            entry(1, RunLogKind.Info, "astar reprobe"),
            entry(2, RunLogKind.Info, "onnx ocr ok"),
            entry(3, RunLogKind.Agent, "worker idle"),
            entry(4, RunLogKind.Info, "mcp ready"),
        )
        val result = filterRunLogEntries(base, RunLogFilterState(channel = LogChannel.VISION))
        assertEquals(listOf(2L), result.entries.map { it.id })
        assertEquals(1, result.channelCounts[LogChannel.NAV])
        assertEquals(1, result.channelCounts[LogChannel.VISION])
        assertEquals(1, result.channelCounts[LogChannel.AGENT])
        assertEquals(1, result.channelCounts[LogChannel.APP])
        assertEquals(0, result.channelCounts[LogChannel.SYSTEM])
    }

    @Test
    fun `keyword and regex search match case-insensitively across text, detail, and ANSI`() {
        val base = listOf(
            entry(1, RunLogKind.Info, "Connecting to controller"),
            entry(2, RunLogKind.Agent, "\u001B[31mTimeout\u001B[0m waiting for frame 42"),
            entry(3, RunLogKind.Error, "Task failed", detail = """{"error_code":"ERR_NET_503"}"""),
            entry(4, RunLogKind.Info, "Done", task = RunLogTaskMark(RunLogTaskEdge.Start, "CoralHarvest")),
        )

        val kw = filterRunLogEntries(base, RunLogFilterState(query = "err_net_503"))
        assertEquals(listOf(3L), kw.entries.map { it.id })
        assertEquals(listOf(0), kw.errorPositions)
        assertFalse(kw.regexError)

        val taskKw = filterRunLogEntries(base, RunLogFilterState(query = "coralharvest"))
        assertEquals(listOf(4L), taskKw.entries.map { it.id })

        val rx = filterRunLogEntries(base, RunLogFilterState(query = """frame\s+\d+""", useRegex = true))
        assertEquals(listOf(2L), rx.entries.map { it.id })
        assertFalse(rx.regexError)
        assertNotNull(rx.compiledRegex)
    }

    @Test
    fun `invalid or overly long regex sets regexError without throwing and preserves safe fallback`() {
        val base = listOf(
            entry(1, RunLogKind.Info, "alpha"),
            entry(2, RunLogKind.Error, "beta"),
        )

        val badSyntax = filterRunLogEntries(
            base,
            RunLogFilterState(query = "[unclosed(", useRegex = true, severity = LogSeverityFilter.ERROR),
        )
        assertTrue(badSyntax.regexError)
        assertNull(badSyntax.compiledRegex)
        // Still respects severity filter when regex is invalid
        assertEquals(listOf(2L), badSyntax.entries.map { it.id })

        val tooLongPattern = "a".repeat(MAX_LOG_REGEX_LENGTH + 1)
        val tooLong = filterRunLogEntries(base, RunLogFilterState(query = tooLongPattern, useRegex = true))
        assertTrue(tooLong.regexError)
        assertNull(tooLong.compiledRegex)
        assertEquals(2, tooLong.entries.size)
    }

    @Test
    fun `computeMatchRanges caps highlight count and skips zero-length regex matches`() {
        val repeated = "foo ".repeat(40)
        val capped = computeMatchRanges(repeated, "foo", useRegex = false, compiledRegex = null, maxMatches = 16)
        assertEquals(16, capped.size)
        assertEquals(0..2, capped.first())

        val zeroLenRegex = Regex("a*")
        val ranges = computeMatchRanges("abaa", "a*", useRegex = true, compiledRegex = zeroLenRegex)
        assertEquals(listOf(0..0, 2..3), ranges)
    }

    @Test
    fun `timestamp formatting handles CLOCK_MS, DELTA_MS, and ELAPSED accurately`() {
        val baseMillis = LocalDateTime.of(2026, 12, 7, 8, 5, 9, 42_000_000)
            .toInstant(ZoneOffset.UTC)
            .toEpochMilli()

        assertEquals(
            "08:05:09.042",
            formatLogTimestamp(baseMillis, LogTimestampMode.CLOCK_MS, zoneId = ZoneOffset.UTC),
        )
        assertEquals("+0ms", formatLogTimestamp(baseMillis, LogTimestampMode.DELTA_MS, prevMillis = null))
        assertEquals("+124ms", formatLogTimestamp(baseMillis + 124L, LogTimestampMode.DELTA_MS, prevMillis = baseMillis))
        assertEquals("+2.3s", formatLogTimestamp(baseMillis + 2_300L, LogTimestampMode.DELTA_MS, prevMillis = baseMillis))
        assertEquals("+1m05s", formatLogTimestamp(baseMillis + 65_000L, LogTimestampMode.DELTA_MS, prevMillis = baseMillis))
        assertEquals("-40ms", formatLogTimestamp(baseMillis - 40L, LogTimestampMode.DELTA_MS, prevMillis = baseMillis))

        assertEquals("+00:00.0", formatLogTimestamp(baseMillis, LogTimestampMode.ELAPSED, startMillis = baseMillis))
        assertEquals(
            "+01:12.4",
            formatLogTimestamp(baseMillis + 72_450L, LogTimestampMode.ELAPSED, startMillis = baseMillis),
        )
        assertEquals(
            "+1:02:03.5",
            formatLogTimestamp(baseMillis + 3_723_500L, LogTimestampMode.ELAPSED, startMillis = baseMillis),
        )
    }

    @Test
    fun `prettyPrintJsonSafe formats objects and arrays, enforces cap, and falls back on malformed JSON`() {
        val prettyObj = prettyPrintJsonSafe("""{"node":"FishCast","score":0.95}""")
        assertTrue(prettyObj.contains("\n"))
        assertTrue(prettyObj.contains("\"node\": \"FishCast\""))

        val prettyArr = prettyPrintJsonSafe("""[1,{"ok":true}]""")
        assertTrue(prettyArr.contains("\n"))
        assertTrue(prettyArr.contains("\"ok\": true"))

        val malformed = "{not valid json: [1, 2"
        assertEquals(malformed, prettyPrintJsonSafe(malformed))

        val huge = """{"payload":"${"x".repeat(500)}"}"""
        val truncated = prettyPrintJsonSafe(huge, maxChars = 80)
        assertTrue("Expected <= 80 chars, got ${truncated.length}", truncated.length <= 80)
        assertTrue(truncated.endsWith("... (truncated)"))

        assertEquals("", prettyPrintJsonSafe("   "))
    }

    @Test
    fun `redacted text and jsonl exporters scrub bearer tokens, API keys, redeem codes, UIDs, and paths`() {
        val t0 = LocalDateTime.of(2026, 12, 7, 10, 0, 0, 0).toInstant(ZoneOffset.UTC).toEpochMilli()
        val entries = listOf(
            entry(
                id = 1,
                kind = RunLogKind.Info,
                atMillis = t0,
                text = "Authorization: Bearer eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9_secret " +
                    "bare=sk-proj-abc1234567890XYZ key2=sk-9876543210abcdef",
                task = RunLogTaskMark(RunLogTaskEdge.Start, "DailyTask"),
            ),
            entry(
                id = 2,
                kind = RunLogKind.Error,
                atMillis = t0 + 250L,
                text = "UID: 123456789 nickname=StarCat redeem XBGD2026GIFT file /data/user/0/com.app/secret.txt",
                detail = """{"uid":"987654321","api_key":"sk-ant-secretkey12345","code":"MWDX9988","note":"line1\n\"quoted\""}""",
            ),
            entry(
                id = 3,
                kind = RunLogKind.Success,
                atMillis = t0 + 1_500L,
                text = "Finished win=C:\\Users\\alice\\token.txt email=alice@example.com",
                task = RunLogTaskMark(RunLogTaskEdge.Succeeded, "DailyTask"),
            ),
        )

        val forbidden = listOf(
            "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9_secret",
            "sk-proj-abc1234567890XYZ",
            "sk-9876543210abcdef",
            "sk-ant-secretkey12345",
            "123456789",
            "987654321",
            "StarCat",
            "XBGD2026GIFT",
            "MWDX9988",
            "/data/user/0/com.app/secret.txt",
            "C:\\Users\\alice\\token.txt",
            "alice@example.com",
        )

        val textExport = formatEntriesRedactedText(
            entries = entries,
            timestampMode = LogTimestampMode.CLOCK_MS,
            zoneId = ZoneOffset.UTC,
        )
        for (secret in forbidden) {
            assertFalse("Plain text export leaked secret: $secret\n$textExport", secret in textExport)
        }
        assertTrue(textExport.contains(TelemetryScrubber.REDACTED_SECRET))
        assertTrue(textExport.contains(TelemetryScrubber.REDACTED_UID))
        assertTrue(textExport.contains(TelemetryScrubber.REDACTED_CODE))
        assertTrue(textExport.contains(TelemetryScrubber.REDACTED_PATH))
        assertTrue(textExport.contains(TelemetryScrubber.REDACTED_EMAIL))
        assertTrue(textExport.contains("[10:00:00.000] [INFO]"))

        val jsonl = formatEntriesRedactedJsonl(entries)
        for (secret in forbidden) {
            assertFalse("JSONL export leaked secret: $secret\n$jsonl", secret in jsonl)
        }
        val lines = jsonl.lines()
        assertEquals(3, lines.size)

        val obj0 = Json.parseToJsonElement(lines[0]).jsonObject
        assertEquals(t0, obj0["ts_ms"]!!.jsonPrimitive.long)
        assertEquals("INFO", obj0["level"]!!.jsonPrimitive.content)
        assertEquals("DailyTask", obj0["task"]!!.jsonPrimitive.content)
        assertNull(obj0["details_json"])

        val obj1 = Json.parseToJsonElement(lines[1]).jsonObject
        assertEquals(t0 + 250L, obj1["ts_ms"]!!.jsonPrimitive.long)
        assertEquals("ERROR", obj1["level"]!!.jsonPrimitive.content)
        // Inherited active task name between Start and Succeeded marks
        assertEquals("DailyTask", obj1["task"]!!.jsonPrimitive.content)
        assertNotNull(obj1["details_json"])

        // Standalone entry outside a task emits JsonNull task
        val standalone = formatEntriesRedactedJsonl(listOf(entry(9, RunLogKind.Info, "idle")))
        val objStandalone = Json.parseToJsonElement(standalone).jsonObject
        assertEquals(JsonNull, objStandalone["task"])

        // Idempotent redaction
        assertEquals(textExport, redactLogText(textExport))
    }

    @Test
    fun `filterAppLogLines parses single-letter levels, keeps stack continuations, and locates errors`() {
        val lines = listOf(
            "[2026-12-07 12:00:00.001] D Boot: debug line",
            "[2026-12-07 12:00:00.010] I Runner: started",
            "[2026-12-07 12:00:00.020] W Thermal: warm state",
            "[2026-12-07 12:00:00.030] E Agent: IllegalStateException: boom",
            "    at com.aliothmoon.maafw.Agent.run(Agent.kt:42)",
            "    at java.lang.Thread.run(Thread.java:1012)",
            "[2026-12-07 12:00:00.040] A Fatal: assert failed",
            "[2026-12-07 12:00:00.050] V Trace: verbose note",
        )

        val all = filterAppLogLines(lines)
        assertEquals(8, all.totalCount)
        assertEquals(1, all.verboseCount)
        assertEquals(1, all.debugCount)
        assertEquals(1, all.infoCount)
        assertEquals(1, all.warnCount)
        assertEquals(2, all.errorCount)
        assertEquals(listOf(3, 6), all.errorLinePositions)

        val errOnly = filterAppLogLines(lines, minOrExactLevel = AppLogLevelFilter.ERROR, exactLevel = true)
        assertEquals(listOf(3, 4, 5, 6), errOnly.lines.map { it.sourceIndex })
        assertTrue(errOnly.lines[1].isContinuation)
        assertTrue(errOnly.lines[2].isContinuation)
        assertEquals(listOf(0, 3), errOnly.errorLinePositions)

        val warnAndUp = filterAppLogLines(lines, minOrExactLevel = AppLogLevelFilter.WARN, exactLevel = false)
        assertEquals(listOf(2, 3, 4, 5, 6), warnAndUp.lines.map { it.sourceIndex })

        val regexSearch = filterAppLogLines(lines, query = """Agent\.kt:\d+""", useRegex = true)
        assertEquals(listOf(4), regexSearch.lines.map { it.sourceIndex })
        assertFalse(regexSearch.regexError)

        val badRegex = filterAppLogLines(lines, query = "(unclosed", useRegex = true)
        assertTrue(badRegex.regexError)
        assertEquals(8, badRegex.lines.size)
    }

    @Test
    fun `filterSessionLogLines and diagnostic tail JSONL work cleanly`() {
        val sessionLines = listOf(
            RunSessionRecord.Line(atMillis = 1000L, kind = RunLogKind.Info, text = "onnx model loaded"),
            RunSessionRecord.Line(atMillis = 1500L, kind = RunLogKind.Error, text = "UID 555666777 failed sk-test12345678"),
        )
        val filtered = filterSessionLogLines(sessionLines, RunLogFilterState(severity = LogSeverityFilter.ERROR))
        assertEquals(1, filtered.entries.size)
        assertEquals(listOf(0), filtered.errorPositions)

        val sessionJsonl = formatSessionLinesRedactedJsonl(sessionLines)
        assertFalse("555666777" in sessionJsonl)
        assertFalse("sk-test12345678" in sessionJsonl)
        sessionJsonl.lines().forEach { line ->
            assertNotNull(Json.parseToJsonElement(line).jsonObject["message"])
        }

        val diagJsonl = formatDiagnosticTailRedactedJsonl(
            recentLogs = listOf("[12:00:00] W low fps UID=444555666"),
            stderrTail = listOf("Traceback: Bearer secret_token_value_12345"),
        )
        assertFalse("444555666" in diagJsonl)
        assertFalse("secret_token_value_12345" in diagJsonl)
        assertEquals(2, diagJsonl.lines().size)
        diagJsonl.lines().forEach { line ->
            assertNotNull(Json.parseToJsonElement(line).jsonObject["stream"])
        }
    }

    @Test
    fun `catastrophic backtracking regex trips step budget fast and falls back safely`() {
        val evilPattern = "(a+a+)+b"
        val evilInput = "a".repeat(60) + "c"
        val base = listOf(
            entry(1, RunLogKind.Info, "ok normal prefix"),
            entry(2, RunLogKind.Error, evilInput),
            entry(3, RunLogKind.Error, "trailing error after timeout"),
        )

        val t0 = System.nanoTime()
        val result = filterRunLogEntries(
            base,
            RunLogFilterState(
                query = evilPattern,
                useRegex = true,
                severity = LogSeverityFilter.ERROR,
            ),
        )
        val elapsedMs = (System.nanoTime() - t0) / 1_000_000L

        assertTrue("ReDoS guard took too long: ${elapsedMs}ms", elapsedMs < 1_000L)
        assertTrue(result.regexError)
        assertNull(result.compiledRegex)
        // Safe fallback keeps all severity-matched entries (not partially truncated)
        assertEquals(listOf(2L, 3L), result.entries.map { it.id })
        assertEquals(listOf(0, 1), result.errorPositions)

        val appResult = filterAppLogLines(
            lines = listOf(
                "[2026-12-07 12:00:00.000] I Tag: normal",
                "[2026-12-07 12:00:00.010] E Tag: $evilInput",
            ),
            query = evilPattern,
            useRegex = true,
            minOrExactLevel = AppLogLevelFilter.ERROR,
        )
        assertTrue(appResult.regexError)
        assertNull(appResult.compiledRegex)
        assertEquals(1, appResult.lines.size)
        assertEquals(listOf(0), appResult.errorLinePositions)

        val ranges = computeMatchRanges(evilInput, evilPattern, useRegex = true, compiledRegex = Regex(evilPattern))
        assertTrue(ranges.isEmpty())

        // Detail search haystack is bounded at 8192 chars so massive details_json blobs cannot stall UI
        val giantDetail = "x".repeat(9_000) + "NEEDLE_BEYOND_CAP"
        val detailBounded = filterRunLogEntries(
            listOf(entry(10, RunLogKind.Error, "short msg", detail = giantDetail)),
            RunLogFilterState(query = "NEEDLE_BEYOND_CAP"),
        )
        assertTrue(detailBounded.entries.isEmpty())
    }

    @Test
    fun `filtered ERROR-only JSONL export preserves task attribution from full base stream`() {
        val base = listOf(
            entry(1, RunLogKind.Info, "Task started", task = RunLogTaskMark(RunLogTaskEdge.Start, "FishingTask")),
            entry(2, RunLogKind.Error, "Bite timeout on UID 123456789"),
            entry(3, RunLogKind.Success, "Task done", task = RunLogTaskMark(RunLogTaskEdge.Succeeded, "FishingTask")),
            entry(4, RunLogKind.Error, "Post-task error outside task"),
        )
        val taskByEntryId = inferEntryTaskNames(base)
        val filtered = filterRunLogEntries(base, RunLogFilterState(severity = LogSeverityFilter.ERROR))
        assertEquals(listOf(2L, 4L), filtered.entries.map { it.id })

        val jsonl = formatEntriesRedactedJsonl(filtered.entries, taskByEntryId = taskByEntryId)
        val lines = jsonl.lines()
        assertEquals(2, lines.size)
        val firstObj = Json.parseToJsonElement(lines[0]).jsonObject
        val secondObj = Json.parseToJsonElement(lines[1]).jsonObject
        assertEquals("FishingTask", firstObj["task"]!!.jsonPrimitive.content)
        assertFalse("123456789" in firstObj["message"]!!.jsonPrimitive.content)
        assertEquals(JsonNull, secondObj["task"])

        // Same invariant for RunSessionRecord.Line using object identity
        val sessionBase = listOf(
            RunSessionRecord.Line(1000L, RunLogKind.Info, "Start", task = RunLogTaskMark(RunLogTaskEdge.Start, "IslandNav")),
            RunSessionRecord.Line(1200L, RunLogKind.Error, "Stuck"),
            RunSessionRecord.Line(1400L, RunLogKind.Info, "Start", task = RunLogTaskMark(RunLogTaskEdge.Start, "CoralRun")),
            RunSessionRecord.Line(1600L, RunLogKind.Error, "Stuck"),
        )
        val taskByLine = inferSessionLineTaskNames(sessionBase)
        val filteredSession = filterSessionLogLines(sessionBase, RunLogFilterState(severity = LogSeverityFilter.ERROR))
        val sessionJsonl = formatSessionLinesRedactedJsonl(filteredSession.entries, taskByLine = taskByLine).lines()
        assertEquals(2, sessionJsonl.size)
        assertEquals("IslandNav", Json.parseToJsonElement(sessionJsonl[0]).jsonObject["task"]!!.jsonPrimitive.content)
        assertEquals("CoralRun", Json.parseToJsonElement(sessionJsonl[1]).jsonObject["task"]!!.jsonPrimitive.content)
    }
}
