package com.aliothmoon.maafw.map

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import com.aliothmoon.maafw.project.UnsafeZipEntryException
import com.aliothmoon.maafw.project.ZipSafety
import kotlinx.serialization.ExperimentalSerializationApi
import kotlinx.serialization.builtins.ListSerializer
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.floatOrNull
import kotlinx.serialization.json.intOrNull
import timber.log.Timber
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.time.Instant
import java.time.OffsetDateTime
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter
import java.util.UUID
import java.util.zip.Inflater
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import kotlin.math.max

/** `.zip` 离线导入结果摘要。 */
data class ImportedIslandResult(
    val islandId: String,
    val importedFiles: List<String>,
)

/**
 * 岛屿全景缓存轻量校验戳（仅读取 `pano_meta.json` 与 `pano_rect.png` 文件元信息，不解码像素）。
 */
data class PanoCacheStamp(
    val islandId: String,
    val metaUpdatedAt: Long = 0L,
    val panoFileLastModified: Long = 0L,
    val panoFileLength: Long = 0L,
    val panoW: Int = 0,
    val panoH: Int = 0,
) {
    /** 判断磁盘元数据、文件时间/长度或全景原始尺寸是否相较 [previous] 发生变化。 */
    fun hasChangedSince(previous: PanoCacheStamp?): Boolean {
        if (previous == null) return true
        if (islandId != previous.islandId) return true
        if (metaUpdatedAt != previous.metaUpdatedAt) return true
        if (panoFileLastModified != previous.panoFileLastModified) return true
        if (panoFileLength != previous.panoFileLength) return true
        if (panoW > 0 && panoH > 0 && (panoW != previous.panoW || panoH != previous.panoH)) {
            return true
        }
        return false
    }
}

/** 解码后的全景图及其原始未下采样像素尺寸。 */
internal data class DecodedPanorama(
    val bitmap: Bitmap,
    val sourceWidth: Int,
    val sourceHeight: Int,
)

/**
 * 岛屿地图缓存仓库（`<piRoot>/cache/islands/<island_id>/`）。
 *
 * 职责：
 * - 严格路径与 `island_id` 校验（防穿越）
 * - OOM 安全 `pano_rect.png` 解码（`inSampleSize` 限幅 `<= 2048px`）
 * - 原子写入 `user_overrides.json`（临时文件 `fsync` + 原子替换，`revision` 单调递增）
 * - 离线 SAF `.zip` 导出/导入（白名单 7 文件、`<= 64 MiB`、canonical 路径防 zip-slip）
 */
class IslandMapRepository(
    private val piRootProvider: () -> File?,
) {
    constructor(piRoot: File) : this({ piRoot })

    private val saveLock = Any()

    fun islandsRootOrNull(): File? = piRootProvider()?.let { islandsRoot(it) }

    fun islandDirOrNull(islandId: String): File? {
        if (!isSafeIslandId(islandId)) return null
        val root = islandsRootOrNull() ?: return null
        return resolveSafeIslandDir(root, islandId)
    }

    fun listIslands(): List<IslandSummary> {
        val root = islandsRootOrNull() ?: return emptyList()
        if (!root.isDirectory) return emptyList()
        val dirs = root.listFiles().orEmpty()
            .filter { it.isDirectory && !it.name.startsWith(".") && isSafeIslandId(it.name) }
            .sortedBy { it.name }
        val result = ArrayList<IslandSummary>(dirs.size)
        for (dir in dirs) {
            val hasAnyKnownFile = ALLOWED_ISLAND_FILES.any { File(dir, it).isFile }
            if (!hasAnyKnownFile) continue
            val id = dir.name
            val meta = readMetaFile(File(dir, FILE_PANO_META), fallbackId = id)
            val objects = readObjectsFile(File(dir, FILE_OBJECTS))
            val overrides = readOverridesFile(File(dir, FILE_USER_OVERRIDES), fallbackId = id)
            val merged = IslandTargetFilter.mergeObjects(objects, overrides)
            result += IslandSummary(
                islandId = id,
                displayName = meta.displayName.ifBlank { id },
                objectCount = merged.size,
                treeCount = merged.count { it.isTree },
                overrideRevision = overrides.revision,
                includeZoneCount = overrides.includeZones.size,
                excludeZoneCount = overrides.excludeZones.size,
                updatedAt = meta.updatedAt,
                hasPanorama = File(dir, FILE_PANO_RECT).isFile,
            )
        }
        return result.sortedWith(
            compareByDescending<IslandSummary> { it.updatedAt }.thenBy { it.islandId },
        )
    }

    fun loadMeta(islandId: String): IslandMeta? {
        val dir = islandDirOrNull(islandId) ?: return null
        val file = File(dir, FILE_PANO_META)
        if (!file.isFile) return null
        return readMetaFile(file, fallbackId = islandId)
    }

    fun loadObjects(islandId: String): List<MapObject> {
        val dir = islandDirOrNull(islandId) ?: return emptyList()
        return readObjectsFile(File(dir, FILE_OBJECTS))
    }

    fun loadOverrides(islandId: String): UserMapOverrides {
        val dir = islandDirOrNull(islandId)
            ?: return UserMapOverrides(islandId = islandId)
        return readOverridesFile(File(dir, FILE_USER_OVERRIDES), fallbackId = islandId)
    }

    fun loadDailyProgress(
        islandId: String,
        expectedGameDay: String = computeGameDayKeyUtc8(),
    ): DailyProgress {
        val dir = islandDirOrNull(islandId) ?: return DailyProgress(gameDay = expectedGameDay)
        val file = File(dir, FILE_DAILY_PROGRESS)
        if (!file.isFile) return DailyProgress(gameDay = expectedGameDay)
        val decoded = runCatching {
            json.decodeFromString(DailyProgress.serializer(), file.readText(Charsets.UTF_8))
        }.onFailure {
            Timber.w(it, "Failed to parse %s for island %s", FILE_DAILY_PROGRESS, islandId)
        }.getOrNull() ?: return DailyProgress(gameDay = expectedGameDay)
        return if (decoded.gameDay == expectedGameDay) {
            decoded
        } else {
            DailyProgress(gameDay = expectedGameDay, completedIds = emptySet(), shakenIds = emptyList())
        }
    }

    /** Writes an atomic snapshot of existing `user_overrides.json` before automated MCP mutation. */
    fun backupOverrides(islandId: String): File? {
        val dir = islandDirOrNull(islandId) ?: return null
        synchronized(saveLock) {
            val src = File(dir, FILE_USER_OVERRIDES)
            if (!src.isFile) return null
            val dst = File(dir, FILE_OVERRIDES_BACKUP)
            return runCatching {
                atomicWriteBytes(dst, src.readBytes())
                dst
            }.onFailure {
                Timber.w(it, "Failed to back up %s for island %s", FILE_USER_OVERRIDES, islandId)
            }.getOrNull()
        }
    }

    fun loadCalibration(islandId: String): IslandNavCalibration? {
        val dir = islandDirOrNull(islandId) ?: return null
        val file = File(dir, FILE_CALIBRATION)
        if (!file.isFile) return null
        return runCatching {
            json.decodeFromString(IslandNavCalibration.serializer(), file.readText(Charsets.UTF_8))
        }.onFailure {
            Timber.w(it, "Failed to parse %s for island %s", FILE_CALIBRATION, islandId)
        }.getOrNull()
    }

    fun loadMinimapState(islandId: String): MinimapStateSnapshot? {
        val dir = islandDirOrNull(islandId) ?: return null
        val file = File(dir, FILE_MINIMAP_STATE)
        return readMinimapStateFile(file, logIslandId = islandId)
    }

    /**
     * 扫描 `<piRoot>/cache/islands/` 下所有安全子目录的 `minimap_state.json`，
     * 返回当前磁盘上的 `(maxUpdatedAtMs, maxLastModified)` 水位线（无任何快照时返回 `0L to Long.MIN_VALUE`）。
     * 用于在手动选岛或导入新岛时定格历史快照水位，防止旧的静态 `phase="ready"` 兄弟岛反向劫持当前视图。
     */
    fun readMaxMinimapWatermark(): Pair<Long, Long> {
        val root = islandsRootOrNull() ?: return 0L to Long.MIN_VALUE
        if (!root.isDirectory) return 0L to Long.MIN_VALUE
        var maxUpdatedAtMs = 0L
        var maxLastModified = Long.MIN_VALUE
        for (dir in root.listFiles().orEmpty()) {
            val dirName = dir.name
            if (dirName.startsWith(".") || !dir.isDirectory || !isSafeIslandId(dirName)) continue
            val stateFile = File(dir, FILE_MINIMAP_STATE)
            if (!stateFile.isFile) continue
            val mtime = stateFile.lastModified()
            if (mtime > maxLastModified) {
                maxLastModified = mtime
            }
            val parsed = readMinimapStateFile(stateFile, logIslandId = dirName) ?: continue
            if (parsed.updatedAtMs > maxUpdatedAtMs) {
                maxUpdatedAtMs = parsed.updatedAtMs
            }
        }
        return maxUpdatedAtMs to maxLastModified
    }

    /**
     * 读取当前岛屿及同级岛屿目录中最新活跃的 `minimap_state.json`。
     *
     * C++20 Agent 将每个岛屿的实时快照写入各自的 `cache/islands/<island_id>/minimap_state.json`，
     * 跨岛切换或首次新建 `isle_<dhash>` 缓存目录时需轻量扫描同级安全目录：
     * 结合当前岛基线与选岛时刻水位线 `[minSiblingUpdatedAtMs, minSiblingFileMtimeMs]`，
     * 仅对 `lastModified() >= effMinMtime` 的同级文件解析 JSON，并在其 `updatedAtMs > effMinUpdatedAt` 且
     * 处于活跃态（`status != "idle" || phase == "ready"`）时返回该同级快照（保证 `islandId` 非空且安全）。
     */
    fun loadLatestActiveMinimapState(
        currentIslandId: String,
        minSiblingUpdatedAtMs: Long = 0L,
        minSiblingFileMtimeMs: Long = Long.MIN_VALUE,
    ): MinimapStateSnapshot? {
        val currentFile = islandDirOrNull(currentIslandId)?.let { File(it, FILE_MINIMAP_STATE) }
        val currentSnap = if (currentFile != null) {
            readMinimapStateFile(currentFile, logIslandId = currentIslandId)
        } else {
            null
        }
        val currentFileMtime = if (currentSnap != null && currentFile != null) {
            currentFile.lastModified()
        } else {
            Long.MIN_VALUE
        }
        val baselineUpdatedAtMs = currentSnap?.updatedAtMs ?: 0L
        val effMinUpdatedAt = maxOf(baselineUpdatedAtMs, minSiblingUpdatedAtMs)
        val effMinMtime = maxOf(currentFileMtime, minSiblingFileMtimeMs)

        val root = islandsRootOrNull() ?: return currentSnap
        if (!root.isDirectory) return currentSnap

        var bestSibling: MinimapStateSnapshot? = null
        var bestUpdatedAtMs = effMinUpdatedAt
        var bestFileMtime = effMinMtime

        for (dir in root.listFiles().orEmpty()) {
            val dirName = dir.name
            if (dirName == currentIslandId || dirName.startsWith(".") || !dir.isDirectory) continue
            if (!isSafeIslandId(dirName)) continue
            val candidateFile = File(dir, FILE_MINIMAP_STATE)
            if (!candidateFile.isFile) continue
            val mtime = candidateFile.lastModified()
            // 仅按文件 mtime 轻量剪枝：严格早于基线/水位线的历史目录无需读取 JSON
            if (mtime < effMinMtime) continue
            val parsed = readMinimapStateFile(candidateFile, logIslandId = dirName) ?: continue
            val isActive = !parsed.status.equals("idle", ignoreCase = true) ||
                parsed.phase.equals(PanoCacheTracker.PHASE_READY, ignoreCase = true)
            if (!isActive) continue
            if (parsed.updatedAtMs <= effMinUpdatedAt) continue
            val beatsBest = bestSibling == null ||
                parsed.updatedAtMs > bestUpdatedAtMs ||
                (parsed.updatedAtMs == bestUpdatedAtMs && mtime > bestFileMtime)
            if (beatsBest) {
                val normalizedId = parsed.islandId.trim()
                    .takeIf { it.isNotEmpty() && isSafeIslandId(it) }
                    ?: dirName
                bestSibling = if (parsed.islandId == normalizedId) parsed else parsed.copy(islandId = normalizedId)
                bestUpdatedAtMs = parsed.updatedAtMs
                bestFileMtime = mtime
            }
        }
        return bestSibling ?: currentSnap
    }

    private fun readMinimapStateFile(file: File, logIslandId: String): MinimapStateSnapshot? {
        if (!file.isFile) return null
        return runCatching {
            json.decodeFromString(MinimapStateSnapshot.serializer(), file.readText(Charsets.UTF_8))
        }.onFailure {
            Timber.w(it, "Failed to parse %s for island %s", FILE_MINIMAP_STATE, logIslandId)
        }.getOrNull()
    }

    fun loadGrid(islandId: String): IslandGridData? {
        val dir = islandDirOrNull(islandId) ?: return null
        val file = File(dir, FILE_GRID_BIN)
        if (!file.isFile) return null
        return runCatching { parseGridBin(file.readBytes()) }
            .onFailure { Timber.w(it, "Failed to parse %s for island %s", FILE_GRID_BIN, islandId) }
            .getOrNull()
    }

    fun loadIslandBundle(islandId: String): IslandMapBundle? {
        if (!isSafeIslandId(islandId)) return null
        val dir = islandDirOrNull(islandId) ?: return null
        if (!dir.isDirectory) return null
        val meta = readMetaFile(File(dir, FILE_PANO_META), fallbackId = islandId)
        val objects = readObjectsFile(File(dir, FILE_OBJECTS))
        val overrides = readOverridesFile(File(dir, FILE_USER_OVERRIDES), fallbackId = islandId)
        val progress = loadDailyProgress(islandId)
        val calibration = loadCalibration(islandId)
        val live = loadMinimapState(islandId)
        val grid = loadGrid(islandId)
        return IslandMapBundle(
            islandId = islandId,
            meta = meta,
            objects = objects,
            overrides = overrides,
            dailyProgress = progress,
            calibration = calibration,
            minimapState = live,
            grid = grid,
            hasPanorama = File(dir, FILE_PANO_RECT).isFile,
        )
    }

    /**
     * 轻量读取指定岛屿的全景缓存校验戳（`pano_meta.json` 更新时间/分辨率 + `pano_rect.png` 文件属性）。
     * 用于 4Hz 轮询中低开销检测建图/增量更新导致的磁盘全景替换，不触发 PNG 像素解码。
     */
    fun readPanoCacheStamp(islandId: String): PanoCacheStamp? {
        val dir = islandDirOrNull(islandId) ?: return null
        if (!dir.isDirectory) return null
        val metaFile = File(dir, FILE_PANO_META)
        val panoFile = File(dir, FILE_PANO_RECT)
        if (!metaFile.isFile && !panoFile.isFile) return null
        val meta = if (metaFile.isFile) readMetaFile(metaFile, fallbackId = islandId) else null
        val metaUpdatedAt = parseMetaUpdatedAtEpochSec(meta?.updatedAt.orEmpty())
        val panoLastMod = if (panoFile.isFile) panoFile.lastModified() else 0L
        val panoLen = if (panoFile.isFile) panoFile.length() else 0L
        return PanoCacheStamp(
            islandId = islandId,
            metaUpdatedAt = metaUpdatedAt,
            panoFileLastModified = panoLastMod,
            panoFileLength = panoLen,
            panoW = meta?.panoW ?: 0,
            panoH = meta?.panoH ?: 0,
        )
    }

    /**
     * OOM 安全解码 `pano_rect.png`：先探测尺寸，再以 2 的幂 `inSampleSize` 缩放至最长边 `<= maxSidePx`。
     * 使用 `RGB_565` 降低约一半显存占用（小地图底图无透明需求）。
     */
    fun decodePanoramaBitmap(
        islandId: String,
        maxSidePx: Int = MAX_PANO_SIDE_PX,
    ): Bitmap? = decodePanoramaWithBounds(islandId, maxSidePx)?.bitmap

    internal fun decodePanoramaWithBounds(
        islandId: String,
        maxSidePx: Int = MAX_PANO_SIDE_PX,
    ): DecodedPanorama? {
        val dir = islandDirOrNull(islandId) ?: return null
        val file = File(dir, FILE_PANO_RECT)
        if (!file.isFile) return null
        val safeMax = maxSidePx.coerceIn(256, 4096)
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(file.absolutePath, bounds)
        val outW = bounds.outWidth
        val outH = bounds.outHeight
        if (outW <= 0 || outH <= 0) return null
        val sample = computeInSampleSize(outW, outH, safeMax)
        val decodeOpts = BitmapFactory.Options().apply {
            inSampleSize = sample
            inPreferredConfig = Bitmap.Config.RGB_565
        }
        return try {
            val bmp = BitmapFactory.decodeFile(file.absolutePath, decodeOpts) ?: return null
            DecodedPanorama(bitmap = bmp, sourceWidth = outW, sourceHeight = outH)
        } catch (oom: OutOfMemoryError) {
            Timber.e(oom, "OOM decoding panorama for island %s (%dx%d)", islandId, outW, outH)
            null
        }
    }

    /**
     * 原子写入 `<piRoot>/cache/islands/<island_id>/user_overrides.json`。
     * 自动将 `revision` 单调递增为 `max(diskRevision, overrides.revision) + 1`，
     * 先写入同目录 `user_overrides.json.tmp` 并 `fsync`，再原子替换目标文件。
     */
    @Throws(IOException::class)
    fun saveOverrides(islandId: String, overrides: UserMapOverrides): UserMapOverrides {
        require(isSafeIslandId(islandId)) { "Unsafe island_id rejected: $islandId" }
        val root = islandsRootOrNull()
            ?: throw IOException("PI root directory is not initialized")
        synchronized(saveLock) {
            val dir = resolveSafeIslandDir(root, islandId)
            if (!dir.exists() && !dir.mkdirs()) {
                throw IOException("Failed to create island cache directory: ${dir.name}")
            }
            val target = File(dir, FILE_USER_OVERRIDES)
            val diskRevision = if (target.isFile) {
                readOverridesFile(target, fallbackId = islandId).revision
            } else {
                0L
            }
            val nextRevision = max(diskRevision, overrides.revision.coerceAtLeast(0L)) + 1L
            val sanitized = overrides.copy(
                schemaVersion = MapFilterConstants.SCHEMA_VERSION,
                revision = nextRevision,
                islandId = islandId,
                zoneMode = overrides.zoneMode.ifBlank { MapFilterConstants.ZONE_MODE_INCLUDE_ONLY_IF_NONEMPTY },
                includeZones = overrides.includeZones.map { it.normalized() },
                excludeZones = overrides.excludeZones.map { it.normalized() },
                excludedIds = overrides.excludedIds.distinct(),
                forceIncludedIds = overrides.forceIncludedIds.distinct(),
                customNodes = overrides.customNodes.distinctBy { it.id },
                typeOverrides = overrides.typeOverrides.filterValues { it in MapSpecies.ALL },
                cellOverrides = overrides.cellOverrides
                    .filter { it.kind in CellOverrideKind.ALL }
                    .associateBy { it.gx to it.gy }
                    .values
                    .toList(),
                runtimeFalsePositives = overrides.runtimeFalsePositives.distinct(),
            )
            val payload = (json.encodeToString(UserMapOverrides.serializer(), sanitized) + "\n")
                .toByteArray(Charsets.UTF_8)
            atomicWriteBytes(target, payload)
            return sanitized
        }
    }

    /** 离线导出单个岛屿缓存为 `.zip`（仅打包 [ALLOWED_ISLAND_FILES] 白名单文件）。 */
    @Throws(IOException::class)
    fun exportIslandZip(islandId: String, output: OutputStream): Int {
        require(isSafeIslandId(islandId)) { "Unsafe island_id rejected: $islandId" }
        val dir = islandDirOrNull(islandId)
            ?: throw IOException("PI root directory is not initialized")
        if (!dir.isDirectory) return 0
        val buffer = ByteArray(IO_BUFFER_SIZE)
        var count = 0
        ZipOutputStream(output).use { zip ->
            for (name in ALLOWED_ISLAND_FILES.sorted()) {
                val file = File(dir, name)
                if (!file.isFile) continue
                val canonDir = dir.canonicalFile
                val canonFile = file.canonicalFile
                val prefix = canonDir.path.trimEnd(File.separatorChar) + File.separator
                if (!canonFile.path.startsWith(prefix)) {
                    throw UnsafeZipEntryException("Source file escapes island directory: $name")
                }
                zip.putNextEntry(ZipEntry("$islandId/$name"))
                canonFile.inputStream().use { input ->
                    while (true) {
                        val read = input.read(buffer)
                        if (read <= 0) break
                        zip.write(buffer, 0, read)
                    }
                }
                zip.closeEntry()
                count++
            }
        }
        return count
    }

    /**
     * 离线导入岛屿缓存 `.zip`：
     * - 逐条目校验路径穿越（拒绝 `..`、绝对路径、盘符、NUL 及 canonical 逃逸）
     * - 严格限制解压总量 `<= 64 MiB` 与条目数 `<= 64`
     * - 仅落地 [ALLOWED_ISLAND_FILES] 内的 7 个白名单文件
     * - 兼容扁平 zip 与单层 `<island_id>/...` 包裹布局
     */
    @Throws(IOException::class)
    fun importIslandZip(
        input: InputStream,
        targetIslandIdOverride: String? = null,
    ): ImportedIslandResult {
        if (targetIslandIdOverride != null && !isSafeIslandId(targetIslandIdOverride)) {
            throw IllegalArgumentException("Unsafe target island_id rejected: $targetIslandIdOverride")
        }
        val root = islandsRootOrNull()
            ?: throw IOException("PI root directory is not initialized")
        root.mkdirs()
        val staging = File(root, ".import_${UUID.randomUUID()}")
        staging.mkdirs()
        val canonStaging = staging.canonicalFile
        val stagingPrefix = canonStaging.path.trimEnd(File.separatorChar) + File.separator
        val buffer = ByteArray(IO_BUFFER_SIZE)
        val extractedRelPaths = mutableListOf<String>()
        var entryCount = 0
        var totalBytes = 0L

        try {
            ZipInputStream(input).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    entryCount++
                    if (entryCount > MAX_ZIP_ENTRIES) {
                        throw UnsafeZipEntryException("Zip entry count exceeds limit ($MAX_ZIP_ENTRIES)")
                    }
                    val rawName = entry.name
                    if (entry.isDirectory) {
                        if (rawName.trim('/', '\\').isNotEmpty()) {
                            verifyCanonicalInside(canonStaging, stagingPrefix, rawName)
                        }
                        zip.closeEntry()
                        continue
                    }
                    val clean = ZipSafety.sanitizeEntryName(rawName)
                    val stagedDest = verifyCanonicalInside(canonStaging, stagingPrefix, clean)
                    val segments = clean.split('/')
                    if (segments.firstOrNull() == "__MACOSX") {
                        zip.closeEntry()
                        continue
                    }
                    // 仅允许 0 层（扁平）或 1 层（<island_id>/<file>）结构中的白名单文件
                    val fileName = segments.last()
                    if (segments.size > 2 || fileName !in ALLOWED_ISLAND_FILES) {
                        zip.closeEntry()
                        continue
                    }
                    if (segments.size == 2 && !isSafeIslandId(segments[0])) {
                        throw UnsafeZipEntryException("Unsafe island folder in zip: ${segments[0]}")
                    }
                    stagedDest.parentFile?.mkdirs()
                    FileOutputStream(stagedDest).use { out ->
                        while (true) {
                            val read = zip.read(buffer)
                            if (read <= 0) break
                            totalBytes += read
                            if (totalBytes > MAX_ZIP_BYTES) {
                                throw UnsafeZipEntryException("Zip size exceeds 64 MiB limit")
                            }
                            out.write(buffer, 0, read)
                        }
                    }
                    extractedRelPaths += clean
                    zip.closeEntry()
                }
            }

            if (extractedRelPaths.isEmpty()) {
                throw IOException("No valid island cache files found in archive")
            }

            val topFolders = extractedRelPaths
                .mapNotNull { path -> path.split('/').takeIf { it.size == 2 }?.first() }
                .distinct()
            val hasRootFiles = extractedRelPaths.any { '/' !in it }
            if (topFolders.size > 1 || (topFolders.isNotEmpty() && hasRootFiles)) {
                throw UnsafeZipEntryException("Archive must contain a single island cache")
            }

            val sourceDir = if (topFolders.size == 1) File(canonStaging, topFolders[0]) else canonStaging
            val metaCandidate = File(sourceDir, FILE_PANO_META)
            val metaId = if (metaCandidate.isFile) {
                readMetaFile(metaCandidate, fallbackId = "").islandId.trim()
            } else {
                ""
            }
            val resolvedId = when {
                targetIslandIdOverride != null -> targetIslandIdOverride
                metaId.isNotEmpty() -> metaId
                topFolders.size == 1 -> topFolders[0]
                else -> throw IOException("Unable to determine island_id from archive")
            }
            if (!isSafeIslandId(resolvedId)) {
                throw UnsafeZipEntryException("Unsafe island_id in archive metadata: $resolvedId")
            }

            val targetDir = resolveSafeIslandDir(root, resolvedId)
            val canonTargetDir = targetDir.canonicalFile
            val targetPrefix = canonTargetDir.path.trimEnd(File.separatorChar) + File.separator
            if (!targetDir.exists() && !targetDir.mkdirs()) {
                throw IOException("Failed to create destination island directory")
            }

            val imported = mutableListOf<String>()
            synchronized(saveLock) {
                for (name in ALLOWED_ISLAND_FILES.sorted()) {
                    val src = File(sourceDir, name)
                    if (!src.isFile) continue
                    val dest = File(canonTargetDir, name).canonicalFile
                    if (!dest.path.startsWith(targetPrefix)) {
                        throw UnsafeZipEntryException("Resolved import target escapes island directory: $name")
                    }
                    atomicWriteBytes(dest, src.readBytes())
                    imported += name
                }
            }
            return ImportedIslandResult(islandId = resolvedId, importedFiles = imported)
        } finally {
            staging.deleteRecursively()
        }
    }

    private fun readMetaFile(file: File, fallbackId: String): IslandMeta {
        if (!file.isFile) return IslandMeta(islandId = fallbackId, displayName = fallbackId)
        return runCatching {
            val raw = file.readText(Charsets.UTF_8)
            val element = json.parseToJsonElement(raw)
            if (element is JsonObject) {
                val updated = (element["updated_at"] as? JsonPrimitive)?.content.orEmpty()
                val islandId = (element["island_id"] as? JsonPrimitive)?.content?.takeIf { it.isNotBlank() }
                    ?: fallbackId
                val displayName = (element["display_name"] as? JsonPrimitive)?.content?.takeIf { it.isNotBlank() }
                    ?: islandId
                IslandMeta(
                    islandId = islandId,
                    displayName = displayName,
                    tileSizePx = (element["tile_size_px"] as? JsonPrimitive)?.floatOrNull ?: 32f,
                    gridW = (element["grid_w"] as? JsonPrimitive)?.intOrNull?.coerceAtLeast(1) ?: 64,
                    gridH = (element["grid_h"] as? JsonPrimitive)?.intOrNull?.coerceAtLeast(1) ?: 64,
                    originPxX = (element["origin_px_x"] as? JsonPrimitive)?.floatOrNull ?: 0f,
                    originPxY = (element["origin_px_y"] as? JsonPrimitive)?.floatOrNull ?: 0f,
                    panoW = (element["pano_w"] as? JsonPrimitive)?.intOrNull?.coerceAtLeast(0) ?: 0,
                    panoH = (element["pano_h"] as? JsonPrimitive)?.intOrNull?.coerceAtLeast(0) ?: 0,
                    useSphericalUnwarp = (element["use_spherical_unwarp"] as? JsonPrimitive)?.booleanOrNull ?: false,
                    updatedAt = updated,
                )
            } else {
                IslandMeta(islandId = fallbackId, displayName = fallbackId)
            }
        }.onFailure {
            Timber.w(it, "Failed to parse %s for island %s", FILE_PANO_META, fallbackId)
        }.getOrDefault(IslandMeta(islandId = fallbackId, displayName = fallbackId))
    }

    private fun readObjectsFile(file: File): List<MapObject> {
        if (!file.isFile) return emptyList()
        return runCatching {
            val element = json.parseToJsonElement(file.readText(Charsets.UTF_8))
            val arr = when (element) {
                is JsonArray -> element
                is JsonObject -> element["objects"] as? JsonArray
                else -> null
            } ?: return emptyList()
            json.decodeFromJsonElement(ListSerializer(MapObject.serializer()), arr)
        }.onFailure {
            Timber.w(it, "Failed to parse %s", file.name)
        }.getOrDefault(emptyList())
    }

    private fun readOverridesFile(file: File, fallbackId: String): UserMapOverrides {
        if (!file.isFile) return UserMapOverrides(islandId = fallbackId)
        return runCatching {
            val decoded = json.decodeFromString(UserMapOverrides.serializer(), file.readText(Charsets.UTF_8))
            if (decoded.islandId.isBlank()) decoded.copy(islandId = fallbackId) else decoded
        }.onFailure {
            Timber.w(it, "Failed to parse %s for island %s", FILE_USER_OVERRIDES, fallbackId)
        }.getOrDefault(UserMapOverrides(islandId = fallbackId))
    }

    companion object {
        const val MAX_ISLAND_ID_LENGTH = 96
        const val MAX_ZIP_BYTES = 64L * 1024L * 1024L
        const val MAX_ZIP_ENTRIES = 64
        const val MAX_PANO_SIDE_PX = 2048
        private const val IO_BUFFER_SIZE = 64 * 1024
        private const val GRID_HEADER_BYTES = 24
        private const val GRID_MAX_CELLS = 2048 * 2048

        const val FILE_PANO_RECT = "pano_rect.png"
        const val FILE_PANO_META = "pano_meta.json"
        const val FILE_GRID_BIN = "grid.bin"
        const val FILE_OBJECTS = "objects.json"
        const val FILE_USER_OVERRIDES = "user_overrides.json"
        const val FILE_CALIBRATION = "calibration.json"
        const val FILE_DAILY_PROGRESS = "daily_progress.json"
        const val FILE_MINIMAP_STATE = "minimap_state.json"

        val ALLOWED_ISLAND_FILES: Set<String> = setOf(
            FILE_PANO_RECT,
            FILE_PANO_META,
            FILE_GRID_BIN,
            FILE_OBJECTS,
            FILE_USER_OVERRIDES,
            FILE_CALIBRATION,
            FILE_DAILY_PROGRESS,
        )

        @OptIn(ExperimentalSerializationApi::class)
        val json: Json = Json {
            prettyPrint = true
            encodeDefaults = true
            ignoreUnknownKeys = true
            allowComments = true
            allowTrailingComma = true
        }

        fun islandsRoot(piRoot: File): File = File(File(piRoot, "cache"), "islands")

        /**
         * 校验 `island_id` 安全性（与 C++20 `island_cache.cpp::is_safe_island_id` 对齐）：
         * 拒绝空串、超 96 字符、`.` / `..`、包含 `..` / `/` / `\` / `:` / `\0`、控制字符及首尾空白。
         */
        fun isSafeIslandId(id: String): Boolean {
            if (id.isEmpty() || id.length > MAX_ISLAND_ID_LENGTH) return false
            if (id != id.trim()) return false
            if (id == "." || id == "..") return false
            if (".." in id) return false
            for (ch in id) {
                if (ch == '/' || ch == '\\' || ch == ':' || ch == '\u0000') return false
                if (ch.code < 0x20 || ch.code == 0x7F) return false
            }
            return true
        }

        internal fun computeInSampleSize(outWidth: Int, outHeight: Int, maxSidePx: Int): Int {
            var sample = 1
            val longest = max(outWidth, outHeight)
            while (longest / sample > maxSidePx) {
                sample *= 2
            }
            return sample.coerceAtLeast(1)
        }

        private fun resolveSafeIslandDir(root: File, islandId: String): File {
            require(isSafeIslandId(islandId)) { "Unsafe island_id rejected: $islandId" }
            val canonRoot = root.canonicalFile
            val candidate = File(canonRoot, islandId).canonicalFile
            val prefix = canonRoot.path.trimEnd(File.separatorChar) + File.separator
            if (!candidate.path.startsWith(prefix)) {
                throw SecurityException("island_id escapes cache/islands directory: $islandId")
            }
            return candidate
        }

        private fun verifyCanonicalInside(
            canonBase: File,
            basePrefix: String,
            rawEntryName: String,
        ): File {
            val clean = ZipSafety.sanitizeEntryName(rawEntryName)
            val target = File(canonBase, clean).canonicalFile
            if (!target.path.startsWith(basePrefix)) {
                throw UnsafeZipEntryException("Zip entry escapes target directory: $rawEntryName")
            }
            return target
        }

        @Throws(IOException::class)
        private fun atomicWriteBytes(target: File, data: ByteArray) {
            val parent = target.parentFile ?: throw IOException("Missing parent directory for ${target.name}")
            if (!parent.exists() && !parent.mkdirs()) {
                throw IOException("Failed to create parent directory for ${target.name}")
            }
            val tmp = File(parent, "${target.name}.tmp")
            var moved = false
            try {
                FileOutputStream(tmp).use { out ->
                    out.write(data)
                    out.flush()
                    runCatching { out.fd.sync() }
                }
                try {
                    Files.move(
                        tmp.toPath(),
                        target.toPath(),
                        StandardCopyOption.REPLACE_EXISTING,
                        StandardCopyOption.ATOMIC_MOVE,
                    )
                } catch (_: AtomicMoveNotSupportedException) {
                    // Android FUSE / SDCardFS 部分挂载点不支持 ATOMIC_MOVE，回退普通 REPLACE_EXISTING
                    Files.move(
                        tmp.toPath(),
                        target.toPath(),
                        StandardCopyOption.REPLACE_EXISTING,
                    )
                }
                moved = true
            } finally {
                if (!moved && tmp.exists()) {
                    tmp.delete()
                }
            }
        }

        /**
         * 解析 `grid.bin`（与 C++20 `island_cache.cpp::encode_grid_bin` 24 字节头严格对齐）：
         * little-endian: `"PMGD"` + u16 version + u16 flags + u32 w + u32 h + f32 tile_size_px + u32 payload_size + payload。
         */
        internal fun parseGridBin(raw: ByteArray): IslandGridData? {
            if (raw.size < GRID_HEADER_BYTES) return null
            if (raw[0] != 'P'.code.toByte() ||
                raw[1] != 'M'.code.toByte() ||
                raw[2] != 'G'.code.toByte() ||
                raw[3] != 'D'.code.toByte()
            ) {
                return null
            }
            val buf = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
            buf.position(4)
            val version = buf.short.toInt() and 0xFFFF
            if (version != 1) return null
            val flags = buf.short.toInt() and 0xFFFF
            val width = buf.int
            val height = buf.int
            val tileSizePx = buf.float
            val payloadSize = buf.int.toLong() and 0xFFFF_FFFFL
            if (width <= 0 || height <= 0 || tileSizePx <= 0f || !tileSizePx.isFinite()) return null
            val expectedLong = width.toLong() * height.toLong()
            if (expectedLong > GRID_MAX_CELLS) return null
            if (GRID_HEADER_BYTES.toLong() + payloadSize != raw.size.toLong()) return null
            val expected = expectedLong.toInt()
            val payloadLen = payloadSize.toInt()
            val compressed = (flags and 0x01) != 0
            val cells = if (!compressed) {
                if (payloadLen != expected) return null
                raw.copyOfRange(GRID_HEADER_BYTES, GRID_HEADER_BYTES + payloadLen)
            } else {
                inflateBounded(raw, GRID_HEADER_BYTES, payloadLen, expected) ?: return null
            }
            return IslandGridData(width = width, height = height, tileSizePx = tileSizePx, cells = cells)
        }

        private fun inflateBounded(
            input: ByteArray,
            offset: Int,
            length: Int,
            expectedBytes: Int,
        ): ByteArray? {
            val inflater = Inflater()
            try {
                inflater.setInput(input, offset, length)
                val out = ByteArrayOutputStream(expectedBytes)
                val chunk = ByteArray(4096)
                while (!inflater.finished() && out.size() <= expectedBytes) {
                    val count = inflater.inflate(chunk)
                    if (count <= 0) {
                        if (inflater.needsInput() || inflater.needsDictionary()) break
                    } else {
                        out.write(chunk, 0, count)
                    }
                }
                val bytes = out.toByteArray()
                return if (bytes.size == expectedBytes) bytes else null
            } catch (_: Exception) {
                return null
            } finally {
                inflater.end()
            }
        }

        const val FILE_OVERRIDES_BACKUP = "user_overrides.backup.json"
        private const val GAME_DAY_OFFSET_SECONDS = 7200L // UTC+8 minus 06:00 daily reset
        private val GAME_DAY_FORMATTER: DateTimeFormatter =
            DateTimeFormatter.ofPattern("yyyy-MM-dd").withZone(ZoneOffset.UTC)

        /** Matches C++ `compute_game_day_key_utc8`: rolls over daily at 06:00 UTC+8. */
        fun computeGameDayKeyUtc8(epochSec: Long = Instant.now().epochSecond): String =
            GAME_DAY_FORMATTER.format(Instant.ofEpochSecond(epochSec + GAME_DAY_OFFSET_SECONDS))

        /**
         * 将 `pano_meta.json` 的 `updated_at`（支持 Unix epoch 秒与 ISO-8601 UTC/带偏移字符串）
         * 统一转换为 Unix epoch 秒，便于与 C++20 `minimap_state.json::pano_updated_at` 精确对齐。
         */
        fun parseMetaUpdatedAtEpochSec(raw: String): Long {
            val trimmed = raw.trim()
            if (trimmed.isEmpty()) return 0L
            trimmed.toLongOrNull()?.let { return it }
            return runCatching { Instant.parse(trimmed).epochSecond }
                .recoverCatching { OffsetDateTime.parse(trimmed).toEpochSecond() }
                .getOrDefault(0L)
        }
    }
}
