package com.aliothmoon.maafw.telemetry

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import com.aliothmoon.maafw.capability.UidMasker
import com.aliothmoon.maafw.constant.AppPaths
import com.aliothmoon.maafw.log.LogExportCollector
import kotlinx.serialization.SerialName
import kotlinx.serialization.Serializable
import kotlinx.serialization.encodeToString
import kotlinx.serialization.json.Json
import timber.log.Timber
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.Locale
import kotlin.math.max
import kotlin.math.roundToInt

/** Per-task structured execution diagnostics stored inside `debug/runs/<run_id>/report.json`. */
@Serializable
data class RunTaskDiagnostic(
    @SerialName("task_id") val taskId: String,
    val label: String = "",
    val group: String = "",
    val status: String = STATUS_OK,
    @SerialName("duration_ms") val durationMs: Long = 0L,
    @SerialName("step_count") val stepCount: Int = 0,
    val counters: Map<String, Double> = emptyMap(),
    @SerialName("match_scores") val matchScores: Map<String, Double> = emptyMap(),
    @SerialName("error_code") val errorCode: String? = null,
    @SerialName("error_message") val errorMessage: String? = null,
    @SerialName("failure_node") val failureNode: String? = null,
    @SerialName("failure_stage") val failureStage: String? = null,
) {
    companion object {
        const val STATUS_OK = "ok"
        const val STATUS_FAILED = "failed"
        const val STATUS_CANCELLED = "cancelled"
        const val STATUS_RUNNING = "running"
    }
}

/** Structured per-run diagnostic snapshot persisted under `<filesDir>/debug/runs/<run_id>/report.json`. */
@Serializable
data class RunDiagnosticReport(
    @SerialName("run_id") val runId: String,
    @SerialName("started_at_ms") val startedAtMs: Long,
    @SerialName("duration_ms") val durationMs: Long = 0L,
    val outcome: String = OUTCOME_OK,
    val backend: String = "",
    @SerialName("display_mode") val displayMode: String = "",
    val resolution: String = "",
    @SerialName("safe_insets") val safeInsets: String = "0,0,0,0",
    @SerialName("fps_avg") val fpsAvg: Double = 0.0,
    @SerialName("fps_p50") val fpsP50: Double = 0.0,
    @SerialName("fps_p95") val fpsP95: Double = 0.0,
    @SerialName("thermal_peak_c") val thermalPeakC: Float? = null,
    @SerialName("thermal_level") val thermalLevel: String = "normal",
    val tasks: List<RunTaskDiagnostic> = emptyList(),
    @SerialName("recent_logs") val recentLogs: List<String> = emptyList(),
    @SerialName("stderr_tail") val stderrTail: List<String> = emptyList(),
    val screenshots: List<String> = emptyList(),
) {
    companion object {
        const val OUTCOME_OK = "ok"
        const val OUTCOME_FAILED = "failed"
        const val OUTCOME_CANCELLED = "cancelled"
    }
}

/** Origin bucket for local debug screenshots surfaced in the in-app gallery. */
enum class SnapshotSource {
    RUN_DIAGNOSTICS,
    ON_ERROR,
    INSPECT,
}

/** Lazy screenshot metadata entry; raw bitmaps are decoded & UID-masked only on display. */
data class SnapshotItem(
    val file: File,
    val name: String,
    val source: SnapshotSource,
    val runId: String?,
    val modifiedAtMs: Long,
    val sizeBytes: Long,
    val alreadyMasked: Boolean,
)

/** Classified error category used by UI to render localized contextual remediation hints. */
enum class ErrorHintKind {
    VIRTUAL_DISPLAY_DISCONNECTED,
    WHITE_SPLASH_TIMEOUT,
    LOW_STAMINA,
    ACCESSIBILITY_PINCH,
    ADB_INPUT_RESTRICTED,
    AGENT_CRASH,
    TEMPLATE_NOT_FOUND,
    THERMAL_PAUSED,
    UNKNOWN,
}

/**
 * Local offline diagnostics repository managing:
 * - Structured JSON snapshots under `<filesDir>/debug/runs/<run_id>/report.json` (retaining latest 30 runs).
 * - UID-masked JPEG compression (`<= 250 KiB`, bottom-right `(1010..1280, 675..720)` blacked out via [UidMasker]).
 * - Lazy snapshot discovery across `debug/runs/`, `log/on_error/`, and `debug/inspect/`.
 */
class RunDiagnosticsStore(
    val runsDir: File,
    private val maxRetainedRuns: Int = MAX_RETAINED_RUNS,
) {
    private val safeMaxRuns = maxRetainedRuns.coerceAtLeast(1)

    fun runDir(runId: String): File {
        val safeId = requireSafeRunId(runId)
        return File(runsDir, safeId)
    }

    fun reportFile(runId: String): File = File(runDir(runId), REPORT_FILE_NAME)

    /** Scrubs text fields, atomically writes `report.json`, and prunes runs beyond [maxRetainedRuns]. */
    fun saveReport(
        report: RunDiagnosticReport,
        dynamicSecrets: Collection<String> = emptyList(),
    ): File {
        val safeId = sanitizeRunId(report.runId)
        val dir = File(runsDir, safeId).apply { mkdirs() }
        val existingShots = dir.listFiles()
            ?.asSequence()
            ?.filter { it.isFile && it.extension.lowercase(Locale.ROOT) in IMAGE_EXTENSIONS }
            ?.map { it.name }
            ?.sorted()
            ?.toList()
            .orEmpty()
        val mergedShots = (report.screenshots + existingShots)
            .map { it.substringAfterLast('/').substringAfterLast('\\') }
            .filter { it.isNotBlank() && isSafeFileName(it) }
            .distinct()
        val scrubbed = report.scrubbed(safeId, mergedShots, dynamicSecrets)
        val encoded = STORE_JSON.encodeToString(scrubbed)
        val target = File(dir, REPORT_FILE_NAME)
        writeAtomically(target, encoded)
        pruneOldRuns(safeMaxRuns)
        return target
    }

    fun loadReport(runId: String): RunDiagnosticReport? {
        if (!isSafeRunId(runId)) return null
        val file = File(File(runsDir, runId), REPORT_FILE_NAME)
        if (!file.isFile) return null
        return runCatching {
            STORE_JSON.decodeFromString<RunDiagnosticReport>(file.readText(Charsets.UTF_8))
        }.onFailure {
            Timber.w(it, "Failed to parse run diagnostic report: %s", file.name)
        }.getOrNull()
    }

    fun listReports(limit: Int = safeMaxRuns): List<RunDiagnosticReport> {
        if (!runsDir.isDirectory) return emptyList()
        val dirs = runsDir.listFiles()?.filter { it.isDirectory && isSafeRunId(it.name) }.orEmpty()
        return dirs.mapNotNull { dir ->
            val file = File(dir, REPORT_FILE_NAME)
            if (!file.isFile) return@mapNotNull null
            runCatching {
                STORE_JSON.decodeFromString<RunDiagnosticReport>(file.readText(Charsets.UTF_8))
            }.getOrNull()
        }
            .sortedByDescending { it.startedAtMs }
            .take(limit.coerceAtLeast(1))
    }

    fun latestReport(): RunDiagnosticReport? = listReports(limit = 1).firstOrNull()

    /** Keeps at most [maxRuns] newest run directories sorted by `started_at_ms` (fallback `lastModified`). */
    fun pruneOldRuns(maxRuns: Int = safeMaxRuns): Int {
        if (!runsDir.isDirectory) return 0
        val keep = maxRuns.coerceAtLeast(1)
        val dirs = runsDir.listFiles()?.filter { it.isDirectory }.orEmpty()
        if (dirs.size <= keep) return 0
        val ranked = dirs.sortedByDescending { dir ->
            val report = File(dir, REPORT_FILE_NAME)
            val parsedTs = if (report.isFile) {
                runCatching {
                    STORE_JSON.decodeFromString<RunDiagnosticReport>(report.readText(Charsets.UTF_8)).startedAtMs
                }.getOrNull()
            } else {
                null
            }
            parsedTs ?: max(report.lastModified(), dir.lastModified())
        }
        var deleted = 0
        ranked.drop(keep).forEach { stale ->
            if (stale.deleteRecursively()) deleted++
        }
        return deleted
    }

    /** Masks bottom-right UID and writes JPEG `<= 250 KiB` into `debug/runs/<runId>/<label>.jpg`. */
    fun saveMaskedScreenshot(
        runId: String,
        label: String,
        bitmap: Bitmap,
        maxBytes: Int = MAX_SCREENSHOT_BYTES,
    ): File? {
        val jpeg = maskAndCompressToJpegBytes(bitmap, maxBytes) ?: return null
        return writeMaskedScreenshotBytes(runId, label, jpeg)
    }

    /** Decodes [sourceFile] OOM-safely, masks bottom-right UID, and stores JPEG `<= 250 KiB` in `debug/runs/<runId>/`. */
    fun saveMaskedScreenshot(
        runId: String,
        label: String,
        sourceFile: File,
        maxBytes: Int = MAX_SCREENSHOT_BYTES,
    ): File? {
        if (!sourceFile.isFile) return null
        val decoded = decodeMaskedBitmap(sourceFile, maxSidePx = MAX_DECODE_SIDE_PX) ?: return null
        return try {
            saveMaskedScreenshot(runId, label, decoded, maxBytes)
        } finally {
            decoded.recycle()
        }
    }

    private fun writeMaskedScreenshotBytes(runId: String, label: String, jpegBytes: ByteArray): File? {
        if (jpegBytes.isEmpty() || jpegBytes.size > MAX_SCREENSHOT_BYTES) return null
        val safeId = sanitizeRunId(runId)
        val dir = File(runsDir, safeId).apply { mkdirs() }
        val safeLabel = sanitizeLabel(label)
        val fileName = if (safeLabel.endsWith(".jpg", ignoreCase = true)) safeLabel else "$safeLabel.jpg"
        val outFile = File(dir, fileName)
        return runCatching {
            writeBytesAtomically(outFile, jpegBytes)
            appendScreenshotToReportIfPresent(safeId, fileName)
            pruneOldRuns(safeMaxRuns)
            outFile
        }.onFailure {
            Timber.w(it, "Failed to write masked diagnostic screenshot: %s", fileName)
        }.getOrNull()
    }

    private fun appendScreenshotToReportIfPresent(safeRunId: String, fileName: String) {
        val existing = loadReport(safeRunId) ?: return
        if (fileName in existing.screenshots) return
        val updated = existing.copy(screenshots = existing.screenshots + fileName)
        writeAtomically(File(File(runsDir, safeRunId), REPORT_FILE_NAME), STORE_JSON.encodeToString(updated))
    }

    /**
     * Scans screenshot metadata from:
     * 1. `<runsDir>/<run_id>/` images (`jpg/jpeg/png`, [SnapshotSource.RUN_DIAGNOSTICS], already masked)
     * 2. `<logDir>/on_error/` images (`png/jpg/jpeg`, [SnapshotSource.ON_ERROR], must mask before display/share)
     * 3. `<debugDir>/inspect/` & `<piRoot>/debug/inspect/` ([SnapshotSource.INSPECT], must mask before display/share)
     */
    fun scanAvailableSnapshots(
        logDir: File,
        piRoot: File? = null,
        limit: Int = DEFAULT_SNAPSHOT_LIMIT,
    ): List<SnapshotItem> {
        val seen = HashSet<String>()
        val items = ArrayList<SnapshotItem>()

        fun addFile(file: File, source: SnapshotSource, runId: String?, alreadyMasked: Boolean) {
            if (!file.isFile) return
            if (file.extension.lowercase(Locale.ROOT) !in IMAGE_EXTENSIONS) return
            val key = runCatching { file.canonicalPath }.getOrElse { file.absolutePath }
            if (!seen.add(key)) return
            items += SnapshotItem(
                file = file,
                name = file.name,
                source = source,
                runId = runId,
                modifiedAtMs = file.lastModified(),
                sizeBytes = file.length(),
                alreadyMasked = alreadyMasked,
            )
        }

        if (runsDir.isDirectory) {
            runsDir.listFiles()?.forEach { child ->
                if (child.isDirectory && isSafeRunId(child.name)) {
                    child.listFiles()?.forEach { file ->
                        addFile(file, SnapshotSource.RUN_DIAGNOSTICS, runId = child.name, alreadyMasked = true)
                    }
                }
            }
        }

        val onErrorDir = File(logDir, ON_ERROR_DIR_NAME)
        if (onErrorDir.isDirectory) {
            onErrorDir.listFiles()?.forEach { file ->
                addFile(file, SnapshotSource.ON_ERROR, runId = null, alreadyMasked = false)
            }
        }

        val debugInspectDirs = buildList {
            runsDir.parentFile?.let { add(File(it, INSPECT_DIR_NAME)) }
            piRoot?.let { add(File(File(it, DEBUG_DIR_NAME), INSPECT_DIR_NAME)) }
        }
        debugInspectDirs.forEach { dir ->
            if (dir.isDirectory) {
                dir.walkTopDown().maxDepth(2).filter { it.isFile }.forEach { file ->
                    addFile(file, SnapshotSource.INSPECT, runId = null, alreadyMasked = false)
                }
            }
        }

        return items
            .sortedByDescending { it.modifiedAtMs }
            .take(limit.coerceAtLeast(1))
    }

    /**
     * Loads the newest error screenshot (preferring the active [runId] or recent `on_error/`),
     * unconditionally re-masks the bottom-right UID via [UidMasker.maskBottomRightUid],
     * and compresses to a JPEG strictly `<= maxBytes` (`250 KiB`).
     */
    fun prepareLatestMaskedAttachment(
        logDir: File,
        piRoot: File? = null,
        runId: String? = null,
        minTimestampMs: Long = 0L,
        maxBytes: Int = MAX_SCREENSHOT_BYTES,
    ): ByteArray? {
        val candidates = scanAvailableSnapshots(logDir, piRoot, limit = 20)
            .filter { item ->
                (minTimestampMs <= 0L || item.modifiedAtMs >= minTimestampMs - TIMESTAMP_SKEW_MS) &&
                    (item.source == SnapshotSource.RUN_DIAGNOSTICS || item.source == SnapshotSource.ON_ERROR)
            }
        val preferred = if (!runId.isNullOrBlank()) {
            candidates.firstOrNull { it.runId == runId } ?: candidates.firstOrNull()
        } else {
            candidates.firstOrNull()
        } ?: return null

        val masked = decodeMaskedBitmap(preferred.file, maxSidePx = MAX_DECODE_SIDE_PX) ?: return null
        return try {
            maskAndCompressToJpegBytes(masked, maxBytes)
        } finally {
            masked.recycle()
        }
    }

    companion object {
        const val MAX_RETAINED_RUNS = 30
        const val MAX_SCREENSHOT_BYTES = 250 * 1024
        const val MASKED_ATTACHMENT_FILENAME = "masked_error_snapshot.jpg"
        const val REPORT_FILE_NAME = "report.json"
        const val ON_ERROR_DIR_NAME = "on_error"
        const val INSPECT_DIR_NAME = "inspect"
        private const val DEBUG_DIR_NAME = "debug"
        private const val MAX_RUN_ID_LENGTH = 96
        private const val MAX_DECODE_SIDE_PX = 1600
        private const val MIN_DOWNSCALE_SIDE_PX = 320
        private const val DOWNSCALE_FACTOR = 0.75
        private const val MAX_DOWNSCALE_ROUNDS = 5
        private const val DEFAULT_SNAPSHOT_LIMIT = 60
        private const val TIMESTAMP_SKEW_MS = 10_000L
        private const val MAX_STORED_LOG_LINES = 80
        private const val MAX_STORED_STDERR_LINES = 60
        private const val OPAQUE_BLACK_ARGB = 0xFF000000.toInt()

        val JPEG_QUALITY_STEPS = intArrayOf(82, 68, 52)
        private val EMERGENCY_QUALITY_STEPS = intArrayOf(40, 30)
        private val IMAGE_EXTENSIONS = setOf("jpg", "jpeg", "png")
        private val SAFE_LABEL_RE = Regex("""[^A-Za-z0-9._-]""")

        internal val STORE_JSON = Json {
            ignoreUnknownKeys = true
            isLenient = true
            prettyPrint = true
            encodeDefaults = true
        }

        /** Safely builds the default app store under `<filesDir>/debug/runs/`, or null if [AppPaths] is uninitialized. */
        fun defaultOrNull(): RunDiagnosticsStore? = runCatching {
            RunDiagnosticsStore(File(AppPaths.DEBUG_DIR, LogExportCollector.RUN_DIAGNOSTICS_DIR_NAME))
        }.getOrNull()

        fun isSafeRunId(id: String): Boolean {
            if (id.isBlank() || id.length > MAX_RUN_ID_LENGTH) return false
            if (id == "." || id == ".." || id.contains("..")) return false
            if ('/' in id || '\\' in id || ':' in id || '\u0000' in id) return false
            return true
        }

        fun requireSafeRunId(id: String): String {
            require(isSafeRunId(id)) { "Unsafe runId: '$id'" }
            return id
        }

        fun sanitizeRunId(raw: String): String {
            val cleaned = raw.trim().replace(SAFE_LABEL_RE, "_").replace("..", "_").take(MAX_RUN_ID_LENGTH)
            return if (isSafeRunId(cleaned)) cleaned else "run_${System.currentTimeMillis()}"
        }

        private fun sanitizeLabel(raw: String): String {
            val cleaned = raw.trim().replace(SAFE_LABEL_RE, "_").replace("..", "_").take(64)
            return cleaned.ifBlank { "snapshot_${System.currentTimeMillis()}" }
        }

        private fun isSafeFileName(name: String): Boolean =
            name.isNotBlank() &&
                name.length <= 128 &&
                !name.contains("..") &&
                '/' !in name &&
                '\\' !in name &&
                '\u0000' !in name

        /**
         * Pure-JVM ARGB pixel masker matching [UidMasker.uidRectPx] (`1010..1280, 675..720` scaled).
         * Sets every pixel inside the bottom-right UID rectangle to opaque black (`0xFF000000`).
         */
        fun maskPixelsBottomRightUid(pixels: IntArray, width: Int, height: Int): IntArray {
            if (width <= 0 || height <= 0 || pixels.size < width * height) return pixels.copyOf()
            val out = pixels.copyOf()
            val rect = UidMasker.uidRectPx(width, height)
            val rx = rect[0].coerceIn(0, width)
            val ry = rect[1].coerceIn(0, height)
            val rw = rect[2].coerceIn(0, width - rx)
            val rh = rect[3].coerceIn(0, height - ry)
            for (y in ry until (ry + rh)) {
                val rowStart = y * width
                for (x in rx until (rx + rw)) {
                    out[rowStart + x] = OPAQUE_BLACK_ARGB
                }
            }
            return out
        }

        /**
         * Iterative quality (`82 -> 68 -> 52`) + optional `0.75x` downscale selector enforcing `<= maxBytes`.
         * Extracted for pure-JVM unit testing without requiring Robolectric.
         */
        internal fun selectCompressedPayload(
            width: Int,
            height: Int,
            maxBytes: Int = MAX_SCREENSHOT_BYTES,
            encode: (targetW: Int, targetH: Int, quality: Int) -> ByteArray?,
        ): ByteArray? {
            if (width <= 0 || height <= 0 || maxBytes <= 0) return null
            var curW = width
            var curH = height
            for (round in 0..MAX_DOWNSCALE_ROUNDS) {
                for (q in JPEG_QUALITY_STEPS) {
                    val bytes = encode(curW, curH, q) ?: continue
                    if (bytes.isNotEmpty() && bytes.size <= maxBytes) return bytes
                }
                val minSide = minOf(curW, curH)
                if (minSide <= MIN_DOWNSCALE_SIDE_PX) break
                val nextW = max(1, (curW * DOWNSCALE_FACTOR).roundToInt())
                val nextH = max(1, (curH * DOWNSCALE_FACTOR).roundToInt())
                if (nextW == curW && nextH == curH) break
                curW = nextW
                curH = nextH
            }
            for (q in EMERGENCY_QUALITY_STEPS) {
                val bytes = encode(curW, curH, q) ?: continue
                if (bytes.isNotEmpty() && bytes.size <= maxBytes) return bytes
            }
            return null
        }

        /**
         * Masks bottom-right UID using [UidMasker.maskBottomRightUid] and encodes JPEG strictly `<= maxBytes`.
         * Never mutates or recycles the caller's original [bitmap] if a copy is made.
         */
        fun maskAndCompressToJpegBytes(
            bitmap: Bitmap,
            maxBytes: Int = MAX_SCREENSHOT_BYTES,
        ): ByteArray? {
            if (bitmap.width <= 0 || bitmap.height <= 0) return null
            val workingCopy = bitmap.copy(Bitmap.Config.ARGB_8888, true) ?: return null
            val masked = UidMasker.maskBottomRightUid(workingCopy)
            var cachedScaleW = masked.width
            var cachedScaleH = masked.height
            var cachedScaled: Bitmap? = null
            try {
                return selectCompressedPayload(masked.width, masked.height, maxBytes) { targetW, targetH, quality ->
                    val target = if (targetW == masked.width && targetH == masked.height) {
                        masked
                    } else {
                        if (cachedScaled == null || cachedScaleW != targetW || cachedScaleH != targetH) {
                            cachedScaled?.recycle()
                            val scaled = Bitmap.createScaledBitmap(masked, targetW, targetH, true)
                            cachedScaled = UidMasker.maskBottomRightUid(scaled)
                            if (cachedScaled !== scaled) scaled.recycle()
                            cachedScaleW = targetW
                            cachedScaleH = targetH
                        }
                        cachedScaled
                    }
                    val baos = ByteArrayOutputStream(minOf(maxBytes, 64 * 1024))
                    val ok = target.compress(Bitmap.CompressFormat.JPEG, quality, baos)
                    if (ok) baos.toByteArray() else null
                }
            } finally {
                cachedScaled?.recycle()
                if (masked !== workingCopy) masked.recycle()
                workingCopy.recycle()
            }
        }

        /**
         * OOM-safe file decoder that caps longest side at [maxSidePx] and ALWAYS masks bottom-right UID
         * via [UidMasker.maskBottomRightUid] before returning.
         */
        fun decodeMaskedBitmap(file: File, maxSidePx: Int = MAX_DECODE_SIDE_PX): Bitmap? {
            if (!file.isFile) return null
            val safeMax = maxSidePx.coerceIn(128, 2560)
            return runCatching {
                val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeFile(file.absolutePath, bounds)
                val rawW = bounds.outWidth
                val rawH = bounds.outHeight
                if (rawW <= 0 || rawH <= 0) return@runCatching null
                var sample = 1
                while (max(rawW / sample, rawH / sample) > safeMax) {
                    sample *= 2
                }
                val opts = BitmapFactory.Options().apply {
                    inSampleSize = sample
                    inMutable = true
                    inPreferredConfig = Bitmap.Config.ARGB_8888
                }
                val decoded = BitmapFactory.decodeFile(file.absolutePath, opts) ?: return@runCatching null
                val masked = UidMasker.maskBottomRightUid(decoded)
                if (masked !== decoded) decoded.recycle()
                masked
            }.onFailure {
                Timber.w(it, "Failed to decode masked snapshot: %s", file.name)
            }.getOrNull()
        }

        /** Classifies error code / reason into a contextual remediation category for the UI inspector. */
        fun classifyErrorHint(
            errorCode: String?,
            errorMessage: String?,
            failureNode: String? = null,
        ): ErrorHintKind {
            val haystack = listOfNotNull(errorCode, errorMessage, failureNode)
                .joinToString(" ")
                .lowercase(Locale.ROOT)
            if (haystack.isBlank()) return ErrorHintKind.UNKNOWN
            return when {
                "virtual_display" in haystack || "display_disconnected" in haystack ||
                    "left_display" in haystack || "vd_lost" in haystack || "surface" in haystack ->
                    ErrorHintKind.VIRTUAL_DISPLAY_DISCONNECTED
                "splash" in haystack || "white_screen" in haystack || "boot_timeout" in haystack ||
                    "startgame" in haystack || "launch_timeout" in haystack ->
                    ErrorHintKind.WHITE_SPLASH_TIMEOUT
                "stamina" in haystack || "energy" in haystack || "tired" in haystack ->
                    ErrorHintKind.LOW_STAMINA
                "pinch" in haystack || "zoom" in haystack || "accessibility" in haystack ||
                    "a11y" in haystack ->
                    ErrorHintKind.ACCESSIBILITY_PINCH
                "inject_events" in haystack || "adb_input" in haystack || "security_settings" in haystack ->
                    ErrorHintKind.ADB_INPUT_RESTRICTED
                "agent_exit" in haystack || "sigsegv" in haystack || "sigabrt" in haystack ||
                    "sigkill" in haystack || "agent crashed" in haystack ->
                    ErrorHintKind.AGENT_CRASH
                "thermal" in haystack || "overheat" in haystack ->
                    ErrorHintKind.THERMAL_PAUSED
                "template" in haystack || "recognition" in haystack || "not_found" in haystack ||
                    "match_timeout" in haystack || "timeout" in haystack ->
                    ErrorHintKind.TEMPLATE_NOT_FOUND
                else -> ErrorHintKind.UNKNOWN
            }
        }

        /** Formats a pre-redacted plain-text diagnostic summary suitable for clipboard sharing. */
        fun formatRedactedTextSummary(
            report: RunDiagnosticReport,
            dynamicSecrets: Collection<String> = emptyList(),
        ): String {
            val scrubbed = report.scrubbed(report.runId, report.screenshots, dynamicSecrets)
            val sb = StringBuilder()
            sb.append("PetitMeow Run Diagnostics (Redacted)\n")
            sb.append("run_id: ").append(scrubbed.runId).append('\n')
            sb.append("outcome: ").append(scrubbed.outcome).append('\n')
            sb.append("duration_ms: ").append(scrubbed.durationMs).append('\n')
            if (scrubbed.backend.isNotBlank()) sb.append("backend: ").append(scrubbed.backend).append('\n')
            if (scrubbed.displayMode.isNotBlank()) sb.append("display_mode: ").append(scrubbed.displayMode).append('\n')
            if (scrubbed.resolution.isNotBlank()) sb.append("resolution: ").append(scrubbed.resolution).append('\n')
            sb.append("safe_insets: ").append(scrubbed.safeInsets).append('\n')
            sb.append(
                String.format(
                    Locale.ROOT,
                    "fps: avg=%.1f p50=%.1f p95=%.1f\n",
                    scrubbed.fpsAvg,
                    scrubbed.fpsP50,
                    scrubbed.fpsP95,
                ),
            )
            val tempStr = scrubbed.thermalPeakC?.let { String.format(Locale.ROOT, "%.1fC", it) } ?: "n/a"
            sb.append("thermal: peak=").append(tempStr).append(" level=").append(scrubbed.thermalLevel).append('\n')
            if (scrubbed.tasks.isNotEmpty()) {
                sb.append("\n[Tasks]\n")
                scrubbed.tasks.forEach { t ->
                    sb.append("- ").append(t.taskId)
                    if (t.group.isNotBlank()) sb.append(" [").append(t.group).append(']')
                    sb.append(": status=").append(t.status)
                    sb.append(" duration_ms=").append(t.durationMs)
                    sb.append(" steps=").append(t.stepCount)
                    t.errorCode?.let { sb.append(" error_code=").append(it) }
                    t.failureNode?.let { sb.append(" node=").append(it) }
                    t.failureStage?.let { sb.append('/').append(it) }
                    sb.append('\n')
                    t.errorMessage?.takeIf(String::isNotBlank)?.let {
                        sb.append("  reason: ").append(it).append('\n')
                    }
                    if (t.counters.isNotEmpty()) {
                        sb.append("  counters: ")
                            .append(t.counters.entries.joinToString(", ") { (k, v) -> "$k=${formatCompactNum(v)}" })
                            .append('\n')
                    }
                    if (t.matchScores.isNotEmpty()) {
                        sb.append("  match_scores: ")
                            .append(t.matchScores.entries.joinToString(", ") { (k, v) -> "$k=${String.format(Locale.ROOT, "%.3f", v)}" })
                            .append('\n')
                    }
                }
            }
            if (scrubbed.recentLogs.isNotEmpty()) {
                sb.append("\n[Recent Logs]\n")
                scrubbed.recentLogs.takeLast(25).forEach { sb.append(it).append('\n') }
            }
            if (scrubbed.stderrTail.isNotEmpty()) {
                sb.append("\n[Stderr Tail]\n")
                scrubbed.stderrTail.takeLast(20).forEach { sb.append(it).append('\n') }
            }
            return TelemetryScrubber.scrubText(sb.toString().trimEnd(), dynamicSecrets)
        }

        private fun formatCompactNum(v: Double): String =
            if (v == v.toLong().toDouble()) v.toLong().toString() else String.format(Locale.ROOT, "%.2f", v)

        private fun RunDiagnosticReport.scrubbed(
            safeId: String,
            mergedShots: List<String>,
            dynamicSecrets: Collection<String>,
        ): RunDiagnosticReport = copy(
            runId = safeId,
            backend = TelemetryScrubber.scrubText(backend, dynamicSecrets),
            displayMode = TelemetryScrubber.scrubText(displayMode, dynamicSecrets),
            resolution = TelemetryScrubber.scrubText(resolution, dynamicSecrets),
            safeInsets = TelemetryScrubber.scrubText(safeInsets, dynamicSecrets),
            thermalLevel = TelemetryScrubber.scrubText(thermalLevel, dynamicSecrets),
            tasks = tasks.map { t ->
                t.copy(
                    taskId = TelemetryScrubber.scrubText(t.taskId, dynamicSecrets),
                    label = TelemetryScrubber.scrubText(t.label, dynamicSecrets),
                    group = TelemetryScrubber.scrubText(t.group, dynamicSecrets),
                    errorCode = t.errorCode?.let { TelemetryScrubber.scrubText(it, dynamicSecrets) },
                    errorMessage = t.errorMessage?.let { TelemetryScrubber.scrubText(it, dynamicSecrets) },
                    failureNode = t.failureNode?.let { TelemetryScrubber.scrubText(it, dynamicSecrets) },
                    failureStage = t.failureStage?.let { TelemetryScrubber.scrubText(it, dynamicSecrets) },
                )
            },
            recentLogs = recentLogs
                .takeLast(MAX_STORED_LOG_LINES)
                .map { TelemetryScrubber.scrubText(it, dynamicSecrets) },
            stderrTail = stderrTail
                .takeLast(MAX_STORED_STDERR_LINES)
                .map { TelemetryScrubber.scrubText(it, dynamicSecrets) },
            screenshots = mergedShots,
        )

        private fun writeAtomically(target: File, content: String) {
            writeBytesAtomically(target, content.toByteArray(Charsets.UTF_8))
        }

        private fun writeBytesAtomically(target: File, bytes: ByteArray) {
            target.parentFile?.mkdirs()
            val tmp = File(target.parentFile, "${target.name}.tmp")
            tmp.writeBytes(bytes)
            if (!tmp.renameTo(target)) {
                target.writeBytes(bytes)
                tmp.delete()
            }
        }
    }
}
