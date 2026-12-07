package com.aliothmoon.maafw.capability

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.RunMode
import com.aliothmoon.maafw.runner.PetitAgentEnv
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.util.Locale
import java.util.concurrent.TimeUnit

class ProbeException(
    val errorCode: String,
    message: String,
    val exitCode: Int = -1,
) : IOException(message)

/**
 * 离线 C++ 视觉探针桥：经 `ProcessBuilder` 调用 `<nativeLibraryDir>/libpetit_agent.so --probe <req.json>`。
 *
 * 约束（契约 §3.2–§3.3）：
 * - `libpetit_agent.so` 仅支持 `.png` 解码，入参遇到 `.jpg`/`.jpeg` 时先转写临时 `.png`，结束后统一清理。
 * - `waitFor(timeoutMs)` 超时强制 `destroyForcibly()`，防子进程挂死。
 * - 并发排空 stdout/stderr 并设缓冲上限，防管道写满死锁或 OOM。
 */
class AgentProbeBridge(
    private val nativeLibraryDirProvider: () -> File,
    private val piRootProvider: () -> File,
    private val cacheDirProvider: () -> File,
    private val envProvider: () -> Map<String, String> = {
        PetitAgentEnv.build(
            backend = RemoteBackend.SHIZUKU,
            runMode = RunMode.BACKGROUND,
            piRoot = piRootProvider(),
            foregroundSafeInsets = PetitAgentEnv.SafeInsets.ZERO,
        )
    },
    private val jpegToPngConverter: (File, File) -> Boolean = ::defaultJpegToPng,
    private val defaultTimeoutMs: Long = DEFAULT_TIMEOUT_MS,
) {
    private val json = Json {
        ignoreUnknownKeys = true
        encodeDefaults = true
    }

    fun agentBinaryFile(): File = File(nativeLibraryDirProvider(), AGENT_SO_NAME)

    fun isAvailable(): Boolean {
        val bin = agentBinaryFile()
        return bin.isFile && bin.canRead()
    }

    suspend fun execute(
        request: JsonObject,
        timeoutMs: Long = defaultTimeoutMs,
    ): Result<JsonObject> = withContext(Dispatchers.IO) {
        runCatching {
            val nativeDir = nativeLibraryDirProvider()
            val binary = File(nativeDir, AGENT_SO_NAME)
            if (!binary.isFile) {
                throw ProbeException("agent_missing", "Agent binary not found: $AGENT_SO_NAME")
            }
            val piRoot = piRootProvider()
            val overridesDir = PetitAgentEnv.overridesDir(piRoot)
            val tmpDir = File(cacheDirProvider(), PROBE_TMP_DIR).apply { mkdirs() }
            val tempFiles = mutableListOf<File>()

            try {
                val prepared = prepareRequestWithPngs(request, piRoot, overridesDir, tmpDir, tempFiles)
                val reqFile = File(tmpDir, "probe_req_${System.nanoTime()}.json")
                tempFiles += reqFile
                reqFile.writeText(json.encodeToString(JsonObject.serializer(), prepared), Charsets.UTF_8)

                val pb = ProcessBuilder(
                    binary.absolutePath,
                    "--probe",
                    reqFile.absolutePath,
                    "--pi-root",
                    piRoot.absolutePath,
                    "--overrides-dir",
                    overridesDir.absolutePath,
                )
                pb.directory(if (piRoot.isDirectory) piRoot else tmpDir)
                val env = pb.environment()
                val prevLd = env["LD_LIBRARY_PATH"].orEmpty()
                env["LD_LIBRARY_PATH"] = if (prevLd.isBlank()) {
                    nativeDir.absolutePath
                } else {
                    "${nativeDir.absolutePath}:$prevLd"
                }
                for ((k, v) in envProvider()) {
                    env[k] = v
                }

                val process = pb.start()
                val stdoutBuf = ByteArrayOutputStream()
                val stderrBuf = ByteArrayOutputStream()
                val outThread = drainAsync(process.inputStream, stdoutBuf, MAX_STDOUT_BYTES, "probe-stdout")
                val errThread = drainAsync(process.errorStream, stderrBuf, MAX_STDERR_BYTES, "probe-stderr")

                val safeTimeout = timeoutMs.coerceIn(1_000L, MAX_TIMEOUT_MS)
                val finished = process.waitFor(safeTimeout, TimeUnit.MILLISECONDS)
                if (!finished) {
                    process.destroyForcibly()
                    runCatching { process.waitFor(1_000L, TimeUnit.MILLISECONDS) }
                    outThread.join(300L)
                    errThread.join(300L)
                    throw ProbeException("probe_timeout", "Offline probe timed out after ${safeTimeout}ms")
                }
                outThread.join(1_000L)
                errThread.join(1_000L)

                val exitCode = process.exitValue()
                val stdoutText = stdoutBuf.toString(Charsets.UTF_8.name()).trim()
                val stderrText = TelemetryScrubber.scrubText(stderrBuf.toString(Charsets.UTF_8.name()).trim())

                parseProbeOutput(exitCode, stdoutText, stderrText)
            } finally {
                for (f in tempFiles) {
                    runCatching { f.delete() }
                }
            }
        }
    }

    private fun prepareRequestWithPngs(
        request: JsonObject,
        piRoot: File,
        overridesDir: File,
        tmpDir: File,
        tempFiles: MutableList<File>,
    ): JsonObject {
        val map = LinkedHashMap<String, JsonElement>(request.size + 2)
        for ((k, v) in request) {
            map[k] = when {
                k in SINGLE_IMAGE_KEYS && v is JsonPrimitive && v.isString ->
                    JsonPrimitive(ensurePngPath(v.content, tmpDir, tempFiles))

                k in LIST_IMAGE_KEYS && v is JsonArray ->
                    JsonArray(
                        v.map { item ->
                            if (item is JsonPrimitive && item.isString) {
                                JsonPrimitive(ensurePngPath(item.content, tmpDir, tempFiles))
                            } else {
                                item
                            }
                        },
                    )

                else -> v
            }
        }
        map.putIfAbsent("pi_root", JsonPrimitive(piRoot.absolutePath))
        map.putIfAbsent("overrides_dir", JsonPrimitive(overridesDir.absolutePath))
        return JsonObject(map)
    }

    private fun ensurePngPath(
        rawPath: String,
        tmpDir: File,
        tempFiles: MutableList<File>,
    ): String {
        val lower = rawPath.lowercase(Locale.ROOT)
        if (!lower.endsWith(".jpg") && !lower.endsWith(".jpeg")) return rawPath
        val src = File(rawPath)
        if (!src.isFile) return rawPath
        val dst = File(tmpDir, "probe_img_${System.nanoTime()}.png")
        tempFiles += dst
        if (!jpegToPngConverter(src, dst)) {
            throw ProbeException("io_error", "Failed to convert JPEG input to temporary PNG")
        }
        return dst.absolutePath
    }

    private fun parseProbeOutput(
        exitCode: Int,
        stdoutText: String,
        stderrText: String,
    ): JsonObject {
        val candidateLine = stdoutText.lineSequence()
            .map { it.trim() }
            .lastOrNull { it.startsWith("{") && it.endsWith("}") }
        val parsed = candidateLine?.let { line ->
            runCatching { json.parseToJsonElement(line).jsonObject }.getOrNull()
        }
        if (exitCode == 0 && parsed != null && parsed["ok"]?.jsonPrimitive?.booleanOrNull != false) {
            return parsed
        }
        val mappedCode = parsed?.get("error_code")?.jsonPrimitive?.content
            ?: when (exitCode) {
                2 -> "invalid_request"
                3 -> "io_error"
                4 -> "internal_error"
                else -> "probe_failed"
            }
        val rawErr = parsed?.get("error")?.jsonPrimitive?.content
            ?: stderrText.take(300).ifBlank { "Probe exited with code $exitCode" }
        throw ProbeException(mappedCode, TelemetryScrubber.scrubText(rawErr), exitCode)
    }

    private fun drainAsync(
        stream: InputStream,
        sink: ByteArrayOutputStream,
        maxBytes: Int,
        threadName: String,
    ): Thread = Thread {
        val buf = ByteArray(8192)
        var total = 0
        runCatching {
            stream.use { input ->
                while (true) {
                    val n = input.read(buf)
                    if (n < 0) break
                    val allowed = (maxBytes - total).coerceAtLeast(0)
                    if (allowed > 0) {
                        val toWrite = minOf(n, allowed)
                        sink.write(buf, 0, toWrite)
                        total += toWrite
                    }
                }
            }
        }
    }.apply {
        name = threadName
        isDaemon = true
        start()
    }

    companion object {
        const val AGENT_SO_NAME = "libpetit_agent.so"
        private const val PROBE_TMP_DIR = "probe-tmp"
        const val DEFAULT_TIMEOUT_MS = 15_000L
        private const val MAX_TIMEOUT_MS = 60_000L
        private const val MAX_STDOUT_BYTES = 4 * 1024 * 1024
        private const val MAX_STDERR_BYTES = 256 * 1024

        private val SINGLE_IMAGE_KEYS = setOf("image_path", "template_path")
        private val LIST_IMAGE_KEYS = setOf("positive_frames", "negative_frames")

        private fun defaultJpegToPng(src: File, dst: File): Boolean {
            var bitmap: Bitmap? = null
            return try {
                bitmap = BitmapFactory.decodeFile(src.absolutePath) ?: return false
                dst.outputStream().use { out ->
                    bitmap.compress(Bitmap.CompressFormat.PNG, 100, out)
                }
            } catch (_: Throwable) {
                false
            } finally {
                bitmap?.recycle()
            }
        }
    }
}
