package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.maa.MaaFrameworkLoader
import com.aliothmoon.maafw.maa.MaaStatus
import com.aliothmoon.maafw.runner.PetitAgentEnv
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import com.sun.jna.Library
import com.sun.jna.Memory
import com.sun.jna.Native
import com.sun.jna.Pointer
import com.sun.jna.ptr.ByteByReference
import com.sun.jna.ptr.IntByReference
import com.sun.jna.ptr.LongByReference
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import java.io.ByteArrayOutputStream
import java.io.DataOutputStream
import java.io.File
import java.io.IOException
import java.util.zip.CRC32
import java.util.zip.Deflater
import kotlin.math.roundToInt

/**
 * 离线 OCR 所需的 `libMaaFramework.so` 扩展 JNA 声明（对照 `.maa-cache/v5.16.1-sdk/include/MaaFramework/`）。
 * ProGuard 必须 keep：`-keep class com.aliothmoon.maafw.capability.CapabilityOcrMaaLibrary** { *; }`
 * （契约 §8）。
 */
interface CapabilityOcrMaaLibrary : Library {

    fun MaaVersion(): String?

    fun MaaResourceCreate(): Pointer?
    fun MaaResourceDestroy(res: Pointer?)
    fun MaaResourcePostBundle(res: Pointer?, path: String): Long
    fun MaaResourceWait(res: Pointer?, id: Long): Int

    fun MaaDbgControllerCreate(readPath: String): Pointer?
    fun MaaControllerDestroy(ctrl: Pointer?)
    fun MaaControllerPostConnection(ctrl: Pointer?): Long
    fun MaaControllerWait(ctrl: Pointer?, id: Long): Int

    fun MaaTaskerCreate(): Pointer?
    fun MaaTaskerDestroy(tasker: Pointer?)
    fun MaaTaskerBindResource(tasker: Pointer?, res: Pointer?): Byte
    fun MaaTaskerBindController(tasker: Pointer?, ctrl: Pointer?): Byte
    fun MaaTaskerInited(tasker: Pointer?): Byte
    fun MaaTaskerPostRecognition(tasker: Pointer?, recoType: String, recoParam: String, image: Pointer?): Long
    fun MaaTaskerWait(tasker: Pointer?, id: Long): Int
    fun MaaTaskerClearCache(tasker: Pointer?): Byte

    fun MaaTaskerGetTaskDetail(
        tasker: Pointer?,
        taskId: Long,
        entry: Pointer?,
        nodeIdList: LongArray?,
        nodeIdListSize: LongByReference,
        status: IntByReference?,
    ): Byte

    fun MaaTaskerGetNodeDetail(
        tasker: Pointer?,
        nodeId: Long,
        nodeName: Pointer?,
        recoId: LongByReference,
        actionId: LongByReference?,
        completed: ByteByReference?,
    ): Byte

    fun MaaTaskerGetRecognitionDetail(
        tasker: Pointer?,
        recoId: Long,
        nodeName: Pointer?,
        algorithm: Pointer?,
        hit: ByteByReference?,
        box: Pointer?,
        detailJson: Pointer?,
        raw: Pointer?,
        draws: Pointer?,
    ): Byte

    fun MaaStringBufferCreate(): Pointer?
    fun MaaStringBufferDestroy(handle: Pointer?)
    fun MaaStringBufferGet(handle: Pointer?): String?

    fun MaaImageBufferCreate(): Pointer?
    fun MaaImageBufferDestroy(handle: Pointer?)
    fun MaaImageBufferSetEncoded(handle: Pointer?, data: Pointer?, size: Long): Byte

    fun MaaRectCreate(): Pointer?
    fun MaaRectDestroy(handle: Pointer?)
}

/**
 * 进程内离线 PP-OCRv6 引擎：复用 `libMaaFramework.so` 惰性 `(res, dbgCtrl, tasker)` 会话。
 *
 * - 命中结果自动过滤右下角 UID 框（[UidMasker.isUidCornerBox]）并经 [TelemetryScrubber.scrubText] 脱敏。
 * - `reload_runtime` 时调用 [invalidate] 在锁内销毁并重建会话。
 */
class OfflineOcrEngine(
    private val piRootProvider: () -> File,
    private val cacheDirProvider: () -> File,
    private val libraryLoader: () -> CapabilityOcrMaaLibrary? = { loadDefaultLibrary(cacheDirProvider()) },
) {
    private data class Session(
        val lib: CapabilityOcrMaaLibrary,
        val piRootPath: String,
        val resource: Pointer,
        val controller: Pointer,
        val tasker: Pointer,
    )

    private val lock = Any()
    private var cachedSession: Session? = null
    private val json = Json { ignoreUnknownKeys = true }

    fun isLibraryAvailable(): Boolean = runCatching { libraryLoader() != null }.getOrDefault(false)

    /** 销毁当前缓存会话；下次识别时自动按最新资源与 overrides 重建 */
    fun invalidate() = synchronized(lock) {
        destroySessionLocked()
    }

    suspend fun recognize(
        imagePath: String,
        roi: List<Int> = DEFAULT_ROI,
        expected: List<String> = DEFAULT_EXPECTED,
    ): Result<JsonObject> = withContext(Dispatchers.IO) {
        runCatching {
            require(roi.size == 4 && roi[2] > 0 && roi[3] > 0 && roi[0] >= 0 && roi[1] >= 0) {
                "Invalid OCR roi; expected [x, y, w, h] with positive width and height"
            }
            val patterns = expected.ifEmpty { DEFAULT_EXPECTED }
            for (pat in patterns) {
                require(pat.isNotEmpty()) { "OCR expected regex pattern must not be empty" }
                runCatching { Regex(pat) }.getOrElse { err ->
                    throw IllegalArgumentException("Invalid expected regex '$pat': ${err.message}")
                }
            }
            val file = File(imagePath)
            if (!file.isFile) {
                throw IOException("OCR image file not found")
            }
            val bytes = file.readBytes()
            if (bytes.isEmpty()) {
                throw IOException("OCR image file is empty")
            }
            val (frameW, frameH) = readImageDimensions(bytes) ?: (UidMasker.REF_WIDTH to UidMasker.REF_HEIGHT)

            synchronized(lock) {
                val session = getOrCreateSessionLocked()
                val detailJsonText = runRecognitionLocked(session, bytes, roi, patterns)
                val hits = parseAndFilterHits(detailJsonText, frameW, frameH)
                buildJsonObject {
                    put("image_path", file.absolutePath)
                    put("roi", buildJsonArray { roi.forEach { add(JsonPrimitive(it)) } })
                    put("count", hits.size)
                    put("hits", JsonArray(hits))
                }
            }
        }
    }

    private fun getOrCreateSessionLocked(): Session {
        val piRoot = piRootProvider()
        val piPath = runCatching { piRoot.canonicalPath }.getOrDefault(piRoot.absolutePath)
        cachedSession?.let { existing ->
            if (existing.piRootPath == piPath) return existing
            destroySessionLocked()
        }

        val lib = libraryLoader()
            ?: throw IllegalStateException("Failed to load libMaaFramework.so for offline OCR")
        val bundleDir = File(piRoot, "resource")
        if (!bundleDir.isDirectory) {
            throw IOException("PI resource bundle directory not found")
        }
        val seedDir = ensureSeedDir(cacheDirProvider())

        var res: Pointer? = null
        var ctrl: Pointer? = null
        var tasker: Pointer? = null
        try {
            res = lib.MaaResourceCreate()
                ?: throw IllegalStateException("MaaResourceCreate returned null")
            val loadPaths = PetitAgentEnv.appendOverridesLayer(piRoot, listOf(bundleDir.absolutePath))
            for (path in loadPaths) {
                val resId = lib.MaaResourcePostBundle(res, path)
                if (resId == INVALID_ID || lib.MaaResourceWait(res, resId) != MaaStatus.SUCCEEDED) {
                    throw IOException("MaaResourcePostBundle failed for OCR resource")
                }
            }

            ctrl = lib.MaaDbgControllerCreate(seedDir.absolutePath)
                ?: throw IllegalStateException("MaaDbgControllerCreate returned null")
            val connId = lib.MaaControllerPostConnection(ctrl)
            if (connId == INVALID_ID || lib.MaaControllerWait(ctrl, connId) != MaaStatus.SUCCEEDED) {
                throw IllegalStateException("MaaDbgController connection failed")
            }

            tasker = lib.MaaTaskerCreate()
                ?: throw IllegalStateException("MaaTaskerCreate returned null")
            if (lib.MaaTaskerBindResource(tasker, res).toInt() == 0 ||
                lib.MaaTaskerBindController(tasker, ctrl).toInt() == 0 ||
                lib.MaaTaskerInited(tasker).toInt() == 0
            ) {
                throw IllegalStateException("MaaTasker initialization failed for offline OCR")
            }

            val created = Session(lib, piPath, res, ctrl, tasker)
            cachedSession = created
            return created
        } catch (t: Throwable) {
            tasker?.let { runCatching { lib.MaaTaskerDestroy(it) } }
            ctrl?.let { runCatching { lib.MaaControllerDestroy(it) } }
            res?.let { runCatching { lib.MaaResourceDestroy(it) } }
            throw t
        }
    }

    private fun destroySessionLocked() {
        val current = cachedSession ?: return
        cachedSession = null
        runCatching { current.lib.MaaTaskerDestroy(current.tasker) }
        runCatching { current.lib.MaaControllerDestroy(current.controller) }
        runCatching { current.lib.MaaResourceDestroy(current.resource) }
    }

    private fun runRecognitionLocked(
        session: Session,
        encodedImage: ByteArray,
        roi: List<Int>,
        expected: List<String>,
    ): String {
        val lib = session.lib
        val imgBuf = lib.MaaImageBufferCreate()
            ?: throw IllegalStateException("MaaImageBufferCreate returned null")
        val entryBuf = lib.MaaStringBufferCreate()
        val nodeNameBuf = lib.MaaStringBufferCreate()
        val algoBuf = lib.MaaStringBufferCreate()
        val detailBuf = lib.MaaStringBufferCreate()
        val rectBuf = lib.MaaRectCreate()
        try {
            val encodedOk = Memory(encodedImage.size.toLong()).use { mem ->
                mem.write(0L, encodedImage, 0, encodedImage.size)
                lib.MaaImageBufferSetEncoded(imgBuf, mem, encodedImage.size.toLong()).toInt() != 0
            }
            if (!encodedOk) {
                throw IOException("MaaImageBufferSetEncoded failed to decode image")
            }
            val recoParam = buildJsonObject {
                put("roi", buildJsonArray { roi.forEach { add(JsonPrimitive(it)) } })
                put("expected", buildJsonArray { expected.forEach { add(JsonPrimitive(it)) } })
            }.toString()

            val taskId = lib.MaaTaskerPostRecognition(session.tasker, "OCR", recoParam, imgBuf)
            if (taskId == INVALID_ID) {
                throw IllegalStateException("MaaTaskerPostRecognition rejected request")
            }
            lib.MaaTaskerWait(session.tasker, taskId)

            val sizeRef = LongByReference(0L)
            val statusRef = IntByReference(0)
            if (lib.MaaTaskerGetTaskDetail(session.tasker, taskId, entryBuf, null, sizeRef, statusRef).toInt() == 0) {
                return "{}"
            }
            val count = sizeRef.value.toInt().coerceIn(0, 64)
            if (count == 0) return "{}"

            val nodeIds = LongArray(count)
            sizeRef.value = count.toLong()
            if (lib.MaaTaskerGetTaskDetail(session.tasker, taskId, entryBuf, nodeIds, sizeRef, statusRef).toInt() == 0) {
                return "{}"
            }
            val targetNodeId = nodeIds[(sizeRef.value.toInt().coerceIn(1, count)) - 1]
            val recoIdRef = LongByReference(0L)
            val actIdRef = LongByReference(0L)
            val completedRef = ByteByReference(0)
            if (lib.MaaTaskerGetNodeDetail(
                    session.tasker,
                    targetNodeId,
                    nodeNameBuf,
                    recoIdRef,
                    actIdRef,
                    completedRef,
                ).toInt() == 0 || recoIdRef.value == INVALID_ID
            ) {
                return "{}"
            }

            val hitRef = ByteByReference(0)
            if (lib.MaaTaskerGetRecognitionDetail(
                    session.tasker,
                    recoIdRef.value,
                    nodeNameBuf,
                    algoBuf,
                    hitRef,
                    rectBuf,
                    detailBuf,
                    null,
                    null,
                ).toInt() == 0
            ) {
                return "{}"
            }
            return lib.MaaStringBufferGet(detailBuf).orEmpty().ifBlank { "{}" }
        } finally {
            runCatching { lib.MaaTaskerClearCache(session.tasker) }
            rectBuf?.let { runCatching { lib.MaaRectDestroy(it) } }
            detailBuf?.let { runCatching { lib.MaaStringBufferDestroy(it) } }
            algoBuf?.let { runCatching { lib.MaaStringBufferDestroy(it) } }
            nodeNameBuf?.let { runCatching { lib.MaaStringBufferDestroy(it) } }
            entryBuf?.let { runCatching { lib.MaaStringBufferDestroy(it) } }
            runCatching { lib.MaaImageBufferDestroy(imgBuf) }
        }
    }

    internal fun parseAndFilterHits(
        detailJsonText: String,
        frameWidth: Int = UidMasker.REF_WIDTH,
        frameHeight: Int = UidMasker.REF_HEIGHT,
    ): List<JsonObject> {
        val root = runCatching { json.parseToJsonElement(detailJsonText).jsonObject }.getOrNull()
            ?: return emptyList()
        val rawArray: JsonArray = when {
            root["filtered"] is JsonArray -> root["filtered"] as JsonArray
            root["all"] is JsonArray -> root["all"] as JsonArray
            root["best"] is JsonObject -> JsonArray(listOf(root["best"]!!))
            else -> return emptyList()
        }
        val out = ArrayList<JsonObject>(rawArray.size)
        for (el in rawArray) {
            val obj = el as? JsonObject ?: continue
            val rawText = obj["text"]?.jsonPrimitive?.content ?: continue
            val boxArr = (obj["box"] as? JsonArray)?.mapNotNull { it.jsonPrimitive.intOrNull } ?: emptyList()
            if (UidMasker.isUidCornerBox(rawText, boxArr, frameWidth, frameHeight)) {
                continue
            }
            val score = obj["score"]?.jsonPrimitive?.doubleOrNull ?: 0.0
            val roundedScore = (score * 10_000.0).roundToInt() / 10_000.0
            val scrubbedText = TelemetryScrubber.scrubText(rawText)
            out += buildJsonObject {
                put("text", scrubbedText)
                put("score", roundedScore)
                put("box", buildJsonArray { boxArr.forEach { add(JsonPrimitive(it)) } })
            }
        }
        return out
    }

    companion object {
        private const val INVALID_ID = 0L
        private const val LIBRARY_NAME = "MaaFramework"
        private val DEFAULT_ROI = listOf(0, 0, UidMasker.REF_WIDTH, UidMasker.REF_HEIGHT)
        private val DEFAULT_EXPECTED = listOf(".*")

        @Volatile
        private var cachedLib: CapabilityOcrMaaLibrary? = null

        private fun loadDefaultLibrary(cacheDir: File): CapabilityOcrMaaLibrary? {
            cachedLib?.let { return it }
            return synchronized(this) {
                cachedLib?.let { return it }
                runCatching {
                    val jnaTmp = File(cacheDir, "jna-tmp").apply { mkdirs() }
                    MaaFrameworkLoader.configureTmpDir(jnaTmp.absolutePath)
                    System.setProperty("jna.tmpdir", jnaTmp.absolutePath)
                    Native.load(LIBRARY_NAME, CapabilityOcrMaaLibrary::class.java).also {
                        cachedLib = it
                    }
                }.getOrNull()
            }
        }

        private fun ensureSeedDir(cacheDir: File): File {
            val dir = File(cacheDir, "ocr-seed").apply { mkdirs() }
            val seed = File(dir, "seed.png")
            if (!seed.isFile || seed.length() == 0L) {
                seed.writeBytes(buildSolidPng(16, 16))
            }
            return dir
        }

        /** 生成纯黑 8-bit RGB PNG（纯 JDK 实现，零 Android Bitmap 依赖，供 DbgController 建连占位） */
        internal fun buildSolidPng(width: Int, height: Int): ByteArray {
            val raw = ByteArray(height * (1 + width * 3))
            val deflater = Deflater()
            deflater.setInput(raw)
            deflater.finish()
            val compressed = ByteArrayOutputStream()
            val tmp = ByteArray(256)
            while (!deflater.finished()) {
                val n = deflater.deflate(tmp)
                if (n > 0) compressed.write(tmp, 0, n)
            }
            deflater.end()

            val out = ByteArrayOutputStream()
            val dos = DataOutputStream(out)
            dos.write(byteArrayOf(0x89.toByte(), 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A))
            val ihdr = ByteArrayOutputStream().also { b ->
                DataOutputStream(b).apply {
                    writeInt(width)
                    writeInt(height)
                    writeByte(8) // bit depth
                    writeByte(2) // RGB
                    writeByte(0)
                    writeByte(0)
                    writeByte(0)
                }
            }.toByteArray()
            writeChunk(dos, "IHDR", ihdr)
            writeChunk(dos, "IDAT", compressed.toByteArray())
            writeChunk(dos, "IEND", ByteArray(0))
            dos.flush()
            return out.toByteArray()
        }

        private fun writeChunk(dos: DataOutputStream, type: String, data: ByteArray) {
            val typeBytes = type.toByteArray(Charsets.US_ASCII)
            dos.writeInt(data.size)
            dos.write(typeBytes)
            dos.write(data)
            val crc = CRC32()
            crc.update(typeBytes)
            crc.update(data)
            dos.writeInt(crc.value.toInt())
        }

        /** 从 PNG IHDR 或 JPEG SOF 头部读取宽高（无需整帧解码） */
        internal fun readImageDimensions(bytes: ByteArray): Pair<Int, Int>? {
            // PNG signature + IHDR
            if (bytes.size >= 24 &&
                bytes[0] == 0x89.toByte() && bytes[1] == 0x50.toByte() &&
                bytes[2] == 0x4E.toByte() && bytes[3] == 0x47.toByte()
            ) {
                val w = readBeInt(bytes, 16)
                val h = readBeInt(bytes, 20)
                if (w > 0 && h > 0) return w to h
            }
            // JPEG SOF0/SOF2
            if (bytes.size >= 4 && bytes[0] == 0xFF.toByte() && bytes[1] == 0xD8.toByte()) {
                var i = 2
                while (i + 9 < bytes.size) {
                    if (bytes[i] != 0xFF.toByte()) {
                        i++
                        continue
                    }
                    val marker = bytes[i + 1].toInt() and 0xFF
                    if (marker == 0xD9 || marker == 0xDA) break
                    if (marker == 0x00 || marker in 0xD0..0xD7 || marker == 0x01) {
                        i += 2
                        continue
                    }
                    val segLen = ((bytes[i + 2].toInt() and 0xFF) shl 8) or (bytes[i + 3].toInt() and 0xFF)
                    if (segLen < 2 || i + 2 + segLen > bytes.size) break
                    if (marker in listOf(0xC0, 0xC1, 0xC2, 0xC3)) {
                        val h = ((bytes[i + 5].toInt() and 0xFF) shl 8) or (bytes[i + 6].toInt() and 0xFF)
                        val w = ((bytes[i + 7].toInt() and 0xFF) shl 8) or (bytes[i + 8].toInt() and 0xFF)
                        if (w > 0 && h > 0) return w to h
                    }
                    i += 2 + segLen
                }
            }
            return null
        }

        private fun readBeInt(b: ByteArray, offset: Int): Int =
            ((b[offset].toInt() and 0xFF) shl 24) or
                ((b[offset + 1].toInt() and 0xFF) shl 16) or
                ((b[offset + 2].toInt() and 0xFF) shl 8) or
                (b[offset + 3].toInt() and 0xFF)
    }
}
