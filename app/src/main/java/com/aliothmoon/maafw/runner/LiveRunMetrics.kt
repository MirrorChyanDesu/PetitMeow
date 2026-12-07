package com.aliothmoon.maafw.runner

import android.content.Context
import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.service.ThermalLevel
import com.aliothmoon.maafw.service.ThermalPreferences
import com.aliothmoon.maafw.service.ThermalSnapshot
import com.aliothmoon.maafw.service.ThermalThresholds
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.longOrNull
import java.io.File
import kotlin.math.floor

/** Prefix for structured agent telemetry metric lines emitted on stdout (`@@PETIT:METRIC@@ <json>`). */
const val PETIT_METRIC_PREFIX = "@@PETIT:METRIC@@"

private val METRIC_JSON = Json {
    ignoreUnknownKeys = true
    isLenient = true
}

private val KNOWN_METRIC_KEYS = setOf(
    "phase",
    "fps",
    "gate_ms",
    "bite_cc",
    "gold_ratio",
    "sigma_xy",
    "targets_done",
    "targets_total",
    "reprobes",
    "revision",
    "island_id",
    "error_code",
    "task",
    "step_count",
    "counters",
    "match_scores",
)

/** Sliding-window FPS statistics computed with linear-interpolated percentiles. */
data class FpsStats(
    val current: Double = 0.0,
    val avg: Double = 0.0,
    val p50: Double = 0.0,
    val p95: Double = 0.0,
    val sampleCount: Int = 0,
) {
    val hasSamples: Boolean get() = sampleCount > 0
}

/**
 * Bounded sliding window tracker for exact FPS average, P50, and P95 calculations.
 * Rejects non-finite, negative, or unrealistically large (> 240 FPS) samples.
 */
class SlidingFpsTracker(
    private val windowSize: Int = DEFAULT_WINDOW_SIZE,
) {
    private val safeWindow = windowSize.coerceAtLeast(1)
    private val samples = ArrayDeque<Double>(safeWindow)
    private var lastSample: Double = 0.0

    fun record(fps: Double) {
        if (!fps.isFinite() || fps < 0.0 || fps > MAX_VALID_FPS) return
        lastSample = fps
        if (samples.size >= safeWindow) {
            samples.removeFirst()
        }
        samples.addLast(fps)
    }

    fun reset() {
        samples.clear()
        lastSample = 0.0
    }

    fun snapshot(): FpsStats {
        if (samples.isEmpty()) return FpsStats()
        val sorted = samples.toDoubleArray()
        sorted.sort()
        val sum = sorted.sum()
        val n = sorted.size
        return FpsStats(
            current = lastSample,
            avg = sum / n,
            p50 = percentileLinear(sorted, 0.50),
            p95 = percentileLinear(sorted, 0.95),
            sampleCount = n,
        )
    }

    companion object {
        const val DEFAULT_WINDOW_SIZE = 120
        private const val MAX_VALID_FPS = 240.0

        /** Linear-interpolated percentile over a non-empty ascending sorted array. */
        internal fun percentileLinear(sorted: DoubleArray, p: Double): Double {
            if (sorted.isEmpty()) return 0.0
            if (sorted.size == 1) return sorted[0]
            val clamped = p.coerceIn(0.0, 1.0)
            val pos = clamped * (sorted.size - 1)
            val lo = floor(pos).toInt().coerceIn(0, sorted.lastIndex)
            val hi = (lo + 1).coerceIn(0, sorted.lastIndex)
            val frac = pos - lo
            return sorted[lo] + (sorted[hi] - sorted[lo]) * frac
        }
    }
}

/** Parsed payload from a single `@@PETIT:METRIC@@ <json>` stdout line. */
data class ParsedMetricPayload(
    val phase: String? = null,
    val fps: Double? = null,
    val gateMs: Double? = null,
    val biteCc: Double? = null,
    val goldRatio: Double? = null,
    val sigmaXy: Double? = null,
    val targetsDone: Int? = null,
    val targetsTotal: Int? = null,
    val reprobes: Int? = null,
    val revision: Long? = null,
    val islandId: String? = null,
    val errorCode: String? = null,
    val task: String? = null,
    val stepCount: Int? = null,
    val counters: Map<String, Double> = emptyMap(),
    val matchScores: Map<String, Double> = emptyMap(),
    val extras: Map<String, String> = emptyMap(),
)

/**
 * Returns true if [line] is a single stdout line carrying the `@@PETIT:METRIC@@` prefix.
 * Malformed JSON bodies still return true so raw metric lines never spam user-visible logs.
 */
fun isPetitMetricLine(line: String): Boolean {
    if ('\n' in line || '\r' in line) return false
    if (!line.startsWith(PETIT_METRIC_PREFIX)) return false
    if (line.length == PETIT_METRIC_PREFIX.length) return true
    return line[PETIT_METRIC_PREFIX.length].isWhitespace()
}

/**
 * Parses a single `@@PETIT:METRIC@@ <json>` stdout line into [ParsedMetricPayload].
 * Returns null if the line lacks the prefix or does not contain a valid JSON object.
 */
fun parsePetitMetricLine(line: String): ParsedMetricPayload? {
    if (!isPetitMetricLine(line)) return null
    val rawJson = line.substring(PETIT_METRIC_PREFIX.length).trim()
    if (rawJson.isEmpty() || !rawJson.startsWith('{')) return null
    val obj = runCatching { METRIC_JSON.parseToJsonElement(rawJson) }.getOrNull() as? JsonObject
        ?: return null

    val counters = LinkedHashMap<String, Double>()
    (obj["counters"] as? JsonObject)?.forEach { (k, v) ->
        val num = (v as? JsonPrimitive)?.doubleOrNull
        if (k.isNotBlank() && num != null && num.isFinite()) {
            counters[k] = num
        }
    }

    val matchScores = LinkedHashMap<String, Double>()
    (obj["match_scores"] as? JsonObject)?.forEach { (k, v) ->
        val num = (v as? JsonPrimitive)?.doubleOrNull
        if (k.isNotBlank() && num != null && num.isFinite()) {
            matchScores[k] = num
        }
    }

    val extras = LinkedHashMap<String, String>()
    obj.forEach { (k, v) ->
        if (k in KNOWN_METRIC_KEYS || k.isBlank()) return@forEach
        val prim = v as? JsonPrimitive ?: return@forEach
        if (!prim.isString) {
            val num = prim.doubleOrNull
            if (num != null && num.isFinite()) {
                counters[k] = num
                return@forEach
            }
        }
        prim.contentOrNull?.takeIf(String::isNotBlank)?.let { extras[k] = it }
    }

    val biteCc = obj.finiteDouble("bite_cc")
    val goldRatio = obj.finiteDouble("gold_ratio")
    if (biteCc != null && "bite_cc" !in matchScores) matchScores["bite_cc"] = biteCc
    if (goldRatio != null && "gold_ratio" !in matchScores) matchScores["gold_ratio"] = goldRatio

    return ParsedMetricPayload(
        phase = obj.nonBlankString("phase"),
        fps = obj.finiteDouble("fps"),
        gateMs = obj.finiteDouble("gate_ms"),
        biteCc = biteCc,
        goldRatio = goldRatio,
        sigmaXy = obj.finiteDouble("sigma_xy"),
        targetsDone = obj.intValue("targets_done"),
        targetsTotal = obj.intValue("targets_total"),
        reprobes = obj.intValue("reprobes"),
        revision = obj.longValue("revision"),
        islandId = obj.nonBlankString("island_id"),
        errorCode = obj.nonBlankString("error_code"),
        task = obj.nonBlankString("task"),
        stepCount = obj.intValue("step_count"),
        counters = counters,
        matchScores = matchScores,
        extras = extras,
    )
}

/** Immutable snapshot of live execution telemetry consumed by UI strips and diagnostics. */
data class LiveRunMetricsSnapshot(
    val runId: String? = null,
    val activeTaskName: String? = null,
    val activeTaskLabel: String? = null,
    val phase: String? = null,
    val startedAtMs: Long = 0L,
    val updatedAtMs: Long = 0L,
    val fps: FpsStats = FpsStats(),
    val gateMs: Double? = null,
    val biteCc: Double? = null,
    val goldRatio: Double? = null,
    val sigmaXy: Double? = null,
    val targetsDone: Int? = null,
    val targetsTotal: Int? = null,
    val reprobes: Int? = null,
    val revision: Long? = null,
    val islandId: String? = null,
    val errorCode: String? = null,
    val stepCount: Int = 0,
    val counters: Map<String, Double> = emptyMap(),
    val matchScores: Map<String, Double> = emptyMap(),
    val thermalTempC: Float? = null,
    val thermalPeakC: Float? = null,
    val thermalLevel: ThermalLevel = ThermalLevel.NORMAL,
) {
    val hasMetrics: Boolean
        get() = fps.hasSamples ||
            phase != null ||
            stepCount > 0 ||
            targetsTotal != null ||
            counters.isNotEmpty() ||
            matchScores.isNotEmpty() ||
            thermalTempC != null ||
            errorCode != null

    /** Returns the highest-signal active vision match score for compact strip rendering. */
    fun primaryMatchScore(): Pair<String, Double>? = when {
        biteCc != null -> "bite_cc" to biteCc
        goldRatio != null -> "gold_ratio" to goldRatio
        matchScores.isNotEmpty() -> matchScores.entries.last().toPair()
        else -> null
    }

    companion object {
        val EMPTY = LiveRunMetricsSnapshot()
    }
}

/**
 * Thread-safe accumulator merging `@@PETIT:METRIC@@` lines, runner lifecycle ticks,
 * FPS sliding samples, and thermal snapshots into a reactive [StateFlow].
 */
class LiveRunMetricsAccumulator(
    windowSize: Int = SlidingFpsTracker.DEFAULT_WINDOW_SIZE,
    private val clock: () -> Long = System::currentTimeMillis,
) {
    private val lock = Any()
    private val fpsTracker = SlidingFpsTracker(windowSize)
    private val counters = LinkedHashMap<String, Double>()
    private val matchScores = LinkedHashMap<String, Double>()
    private var current = LiveRunMetricsSnapshot.EMPTY

    private val _state = MutableStateFlow(LiveRunMetricsSnapshot.EMPTY)
    val state: StateFlow<LiveRunMetricsSnapshot> = _state.asStateFlow()

    fun beginRun(runId: String, startedAtMs: Long = clock()) {
        synchronized(lock) {
            fpsTracker.reset()
            counters.clear()
            matchScores.clear()
            val prevTemp = current.thermalTempC
            val prevLevel = current.thermalLevel
            current = LiveRunMetricsSnapshot(
                runId = runId,
                startedAtMs = startedAtMs,
                updatedAtMs = startedAtMs,
                thermalTempC = prevTemp,
                thermalPeakC = prevTemp,
                thermalLevel = prevLevel,
            )
            _state.value = current
        }
    }

    fun onTaskStarted(taskName: String, taskLabel: String? = null) {
        synchronized(lock) {
            val now = clock()
            counters.clear()
            matchScores.clear()
            current = current.copy(
                activeTaskName = taskName,
                activeTaskLabel = taskLabel?.takeIf(String::isNotBlank) ?: taskName,
                phase = null,
                startedAtMs = if (current.startedAtMs == 0L) now else current.startedAtMs,
                updatedAtMs = now,
                gateMs = null,
                biteCc = null,
                goldRatio = null,
                sigmaXy = null,
                targetsDone = null,
                targetsTotal = null,
                reprobes = null,
                errorCode = null,
                stepCount = 0,
                counters = emptyMap(),
                matchScores = emptyMap(),
            )
            _state.value = current
        }
    }

    fun onStepIncrement() {
        synchronized(lock) {
            val now = clock()
            current = current.copy(
                stepCount = current.stepCount + 1,
                updatedAtMs = now,
            )
            _state.value = current
        }
    }

    /** Consumes a single stdout line; returns true if the line was a `@@PETIT:METRIC@@` line. */
    fun onAgentStdoutLine(line: String): Boolean {
        if (!isPetitMetricLine(line)) return false
        parsePetitMetricLine(line)?.let(::mergeMetric)
        return true
    }

    fun mergeMetric(payload: ParsedMetricPayload) {
        synchronized(lock) {
            val now = clock()
            payload.fps?.let(fpsTracker::record)
            if (payload.counters.isNotEmpty()) {
                payload.counters.forEach { (k, v) ->
                    if (counters.size < MAX_MAP_ENTRIES || k in counters) {
                        counters[k] = v
                    }
                }
            }
            if (payload.matchScores.isNotEmpty()) {
                payload.matchScores.forEach { (k, v) ->
                    if (matchScores.size < MAX_MAP_ENTRIES || k in matchScores) {
                        matchScores[k] = v
                    }
                }
            }
            current = current.copy(
                activeTaskName = payload.task ?: current.activeTaskName,
                phase = payload.phase ?: current.phase,
                startedAtMs = if (current.startedAtMs == 0L) now else current.startedAtMs,
                updatedAtMs = now,
                fps = if (payload.fps != null) fpsTracker.snapshot() else current.fps,
                gateMs = payload.gateMs ?: current.gateMs,
                biteCc = payload.biteCc ?: current.biteCc,
                goldRatio = payload.goldRatio ?: current.goldRatio,
                sigmaXy = payload.sigmaXy ?: current.sigmaXy,
                targetsDone = payload.targetsDone ?: current.targetsDone,
                targetsTotal = payload.targetsTotal ?: current.targetsTotal,
                reprobes = payload.reprobes ?: current.reprobes,
                revision = payload.revision ?: current.revision,
                islandId = payload.islandId ?: current.islandId,
                errorCode = payload.errorCode ?: current.errorCode,
                stepCount = payload.stepCount ?: current.stepCount,
                counters = counters.toMap(),
                matchScores = matchScores.toMap(),
            )
            _state.value = current
        }
    }

    fun updateThermal(snapshot: ThermalSnapshot) {
        synchronized(lock) {
            val temp = snapshot.tempC.takeIf { it.isFinite() && it > -30f && it < 120f } ?: return
            val peak = current.thermalPeakC?.let { maxOf(it, temp) } ?: temp
            current = current.copy(
                thermalTempC = temp,
                thermalPeakC = peak,
                thermalLevel = snapshot.level,
                updatedAtMs = maxOf(current.updatedAtMs, snapshot.updatedMs),
            )
            _state.value = current
        }
    }

    fun reset() {
        synchronized(lock) {
            fpsTracker.reset()
            counters.clear()
            matchScores.clear()
            current = LiveRunMetricsSnapshot.EMPTY
            _state.value = current
        }
    }

    fun snapshot(): LiveRunMetricsSnapshot = synchronized(lock) { current }

    private companion object {
        const val MAX_MAP_ENTRIES = 32
    }
}

/**
 * Process-scoped default metrics bus linking [RunLogComposer], [com.aliothmoon.maafw.telemetry.TelemetryController],
 * and the Tasks workspace live progress strip without requiring mandatory DI changes.
 */
object LiveRunMetricsBus {
    val default = LiveRunMetricsAccumulator()
    val state: StateFlow<LiveRunMetricsSnapshot> get() = default.state

    fun recordMetric(payload: ParsedMetricPayload) {
        default.mergeMetric(payload)
    }

    fun updateThermal(snapshot: ThermalSnapshot) {
        default.updateThermal(snapshot)
    }
}

/** Non-blocking IO reader for `thermal_state.json` and [ThermalPreferences]. */
object ThermalStateReader {

    fun parseThermalJson(raw: String): ThermalSnapshot? {
        val obj = runCatching { METRIC_JSON.parseToJsonElement(raw.trim()) }.getOrNull() as? JsonObject
            ?: return null
        val levelWire = obj.nonBlankString("level")?.lowercase() ?: return null
        val level = ThermalLevel.entries.firstOrNull { it.wire == levelWire } ?: ThermalLevel.NORMAL
        val tempC = obj.finiteDouble("temp_c")?.toFloat() ?: return null
        val fpsScale = obj.finiteDouble("fps_scale") ?: level.fpsScale
        val updatedMs = obj.longValue("updated_ms") ?: 0L
        return ThermalSnapshot(
            level = level,
            tempC = tempC,
            fpsScale = fpsScale,
            updatedMs = updatedMs,
        )
    }

    suspend fun readSnapshot(stateFile: File): ThermalSnapshot? = withContext(MaaDispatchers.IO) {
        if (!stateFile.isFile) return@withContext null
        runCatching { parseThermalJson(stateFile.readText(Charsets.UTF_8)) }.getOrNull()
    }

    suspend fun readThresholds(context: Context): ThermalThresholds = withContext(MaaDispatchers.IO) {
        runCatching { ThermalPreferences.load(context) }.getOrDefault(ThermalThresholds())
    }
}

private fun JsonObject.nonBlankString(key: String): String? =
    (this[key] as? JsonPrimitive)?.contentOrNull?.trim()?.takeIf(String::isNotEmpty)

private fun JsonObject.finiteDouble(key: String): Double? =
    (this[key] as? JsonPrimitive)?.doubleOrNull?.takeIf(Double::isFinite)

private fun JsonObject.intValue(key: String): Int? =
    (this[key] as? JsonPrimitive)?.intOrNull

private fun JsonObject.longValue(key: String): Long? =
    (this[key] as? JsonPrimitive)?.longOrNull
