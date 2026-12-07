package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.calibration.Anchor
import com.aliothmoon.maafw.calibration.CalibrationCatalog
import com.aliothmoon.maafw.calibration.CalibrationProfile
import com.aliothmoon.maafw.calibration.CalibrationStorage
import com.aliothmoon.maafw.calibration.CoordMath
import com.aliothmoon.maafw.calibration.PointSpec
import com.aliothmoon.maafw.calibration.RoiSpec
import com.aliothmoon.maafw.calibration.SlotModule
import com.aliothmoon.maafw.project.ZipSafety
import com.aliothmoon.maafw.runner.PetitAgentEnv
import kotlinx.serialization.ExperimentalSerializationApi
import kotlinx.serialization.Serializable
import kotlinx.serialization.builtins.MapSerializer
import kotlinx.serialization.builtins.serializer
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import java.io.File
import java.io.IOException
import java.security.SecureRandom
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter
import java.util.Locale

@OptIn(ExperimentalSerializationApi::class)
internal val capabilityStoreJson = Json {
    prettyPrint = true
    encodeDefaults = true
    ignoreUnknownKeys = true
    allowComments = true
    allowTrailingComma = true
}

internal fun writeTextAtomically(target: File, content: String) {
    val parent = target.parentFile
    if (parent != null && !parent.isDirectory && !parent.mkdirs()) {
        throw IOException("Failed to create parent directory: ${parent.name}")
    }
    val tmp = File(parent, "${target.name}.${System.nanoTime()}.tmp")
    try {
        tmp.writeText(content, Charsets.UTF_8)
        if (!tmp.renameTo(target)) {
            target.writeText(content, Charsets.UTF_8)
            tmp.delete()
        }
    } catch (t: Throwable) {
        tmp.delete()
        throw t
    }
}

/**
 * 配置自动备份与轮转管理（默认最多保留 20 份）。
 * 备份名严格匹配 `^petitmeow-config-\d{8}-\d{6}-[0-9a-f]{6}\.json$` 并经 [ZipSafety.resolveSafeTarget] 防穿越。
 */
class ConfigBackupManager(
    private val backupDir: File,
    private val maxBackups: Int = 20,
) {
    val backupNameRegex: Regex = Regex("""^petitmeow-config-\d{8}-\d{6}-[0-9a-f]{6}\.json$""")

    private val lock = Any()
    private val random = SecureRandom()
    private val stampFormatter: DateTimeFormatter =
        DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss", Locale.ROOT)

    fun listBackups(limit: Int = 20): List<BackupEntry> = synchronized(lock) {
        val safeLimit = limit.coerceIn(1, 50)
        if (!backupDir.isDirectory) return emptyList()
        backupDir.listFiles()
            ?.asSequence()
            ?.filter { it.isFile && backupNameRegex.matches(it.name) }
            ?.sortedWith(compareByDescending<File> { it.lastModified() }.thenByDescending { it.name })
            ?.take(safeLimit)
            ?.map { BackupEntry(name = it.name, sizeBytes = it.length(), modifiedAt = it.lastModified()) }
            ?.toList()
            .orEmpty()
    }

    fun backup(configJson: String): Result<String> = synchronized(lock) {
        runCatching {
            if (!backupDir.isDirectory && !backupDir.mkdirs()) {
                throw IOException("Failed to create backup directory")
            }
            val stamp = Instant.now().atZone(ZoneId.systemDefault()).format(stampFormatter)
            var name: String
            var target: File
            var attempts = 0
            do {
                val suffix = randomHex6()
                name = "petitmeow-config-$stamp-$suffix.json"
                target = ZipSafety.resolveSafeTarget(backupDir, name)
                attempts++
            } while (target.exists() && attempts < 16)
            if (target.exists()) {
                throw IOException("Failed to allocate unique backup name")
            }
            writeTextAtomically(target, configJson)
            pruneLocked()
            name
        }
    }

    fun readBackup(backupName: String): Result<String> = synchronized(lock) {
        runCatching {
            val trimmed = backupName.trim()
            if (!backupNameRegex.matches(trimmed)) {
                throw IllegalArgumentException(
                    "Invalid backup_name format; expected petitmeow-config-YYYYMMDD-HHMMSS-xxxxxx.json",
                )
            }
            val target = ZipSafety.resolveSafeTarget(backupDir, trimmed)
            if (!target.isFile) {
                throw IOException("Backup file not found: $trimmed")
            }
            target.readText(Charsets.UTF_8)
        }
    }

    private fun pruneLocked() {
        val limit = maxBackups.coerceAtLeast(1)
        val files = backupDir.listFiles()
            ?.filter { it.isFile && backupNameRegex.matches(it.name) }
            ?.sortedWith(compareBy<File> { it.lastModified() }.thenBy { it.name })
            ?: return
        val excess = files.size - limit
        if (excess > 0) {
            files.take(excess).forEach { it.delete() }
        }
    }

    private fun randomHex6(): String {
        val bytes = ByteArray(3)
        random.nextBytes(bytes)
        return buildString(6) {
            for (b in bytes) {
                val v = b.toInt() and 0xFF
                append(HEX_CHARS[v ushr 4])
                append(HEX_CHARS[v and 0x0F])
            }
        }
    }

    private companion object {
        const val HEX_CHARS = "0123456789abcdef"
    }
}

/**
 * 18 点位 + 33 识别框锚点覆盖读写（`<piRoot>/overrides/profiles/<w>x<h>.json`）。
 * 写入与重置前均自动校验 `Anchor` 枚举与 720p 边界，并先备份现有 profile。
 */
class AnchorOverrideStore(
    private val piRootProvider: () -> File,
) {
    private val lock = Any()
    private val validAnchors: Set<String> = Anchor.entries.map { it.wire }.toSet()
    private val pointSlotMap = CalibrationCatalog.pointSlots.associateBy { it.key }
    private val roiSlotMap = CalibrationCatalog.roiSlots.associateBy { it.key }

    fun getAll(frameWidth: Int = 1280, frameHeight: Int = 720): JsonObject =
        getFiltered(module = null, frameWidth = frameWidth, frameHeight = frameHeight)

    fun getFiltered(
        module: String? = null,
        frameWidth: Int = 1280,
        frameHeight: Int = 720,
    ): JsonObject = synchronized(lock) {
        val w = frameWidth.coerceIn(320, 4096)
        val h = frameHeight.coerceIn(240, 4096)
        val piRoot = piRootProvider()
        val defaults = loadDefaultProfile(piRoot)
        val overrideProfile = loadOverrideProfile(piRoot, w, h)
        val filterModule = module?.trim()?.takeIf { it.isNotEmpty() }?.uppercase(Locale.ROOT)

        val pointsObj = buildJsonObject {
            for (slot in CalibrationCatalog.pointSlots) {
                if (filterModule != null && slot.module.name != filterModule) continue
                val defSpec = defaults.points[slot.key]
                val ovrSpec = overrideProfile.points[slot.key]
                val effSpec = ovrSpec ?: defSpec
                val effPx = effSpec?.let { CoordMath.pointToPixel(it, w, h) }
                put(
                    slot.key,
                    buildJsonObject {
                        put("module", slot.module.name.lowercase(Locale.ROOT))
                        put("default_anchor", slot.defaultAnchor.wire)
                        put("default_720", defSpec?.toJson() ?: JsonNull)
                        put("override", ovrSpec?.toJson() ?: JsonNull)
                        put(
                            "effective_px",
                            if (effPx != null) buildJsonArray { add(JsonPrimitive(effPx.x)); add(JsonPrimitive(effPx.y)) } else JsonNull,
                        )
                    },
                )
            }
        }

        val roisObj = buildJsonObject {
            for (slot in CalibrationCatalog.roiSlots) {
                if (filterModule != null && slot.module.name != filterModule) continue
                val defSpec = defaults.rois[slot.key]
                val ovrSpec = overrideProfile.rois[slot.key]
                val effSpec = ovrSpec ?: defSpec
                val effPx = effSpec?.let { CoordMath.roiToPixel(it, w, h) }
                put(
                    slot.key,
                    buildJsonObject {
                        put("module", slot.module.name.lowercase(Locale.ROOT))
                        put("default_anchor", slot.defaultAnchor.wire)
                        if (slot.defaultTemplateRelPath.isNotEmpty()) {
                            put("default_template", slot.defaultTemplateRelPath)
                        }
                        put("default_720", defSpec?.toJson() ?: JsonNull)
                        put("override", ovrSpec?.toJson() ?: JsonNull)
                        put(
                            "effective_px",
                            if (effPx != null) {
                                buildJsonArray {
                                    add(JsonPrimitive(effPx.x))
                                    add(JsonPrimitive(effPx.y))
                                    add(JsonPrimitive(effPx.w))
                                    add(JsonPrimitive(effPx.h))
                                }
                            } else {
                                JsonNull
                            },
                        )
                    },
                )
            }
        }

        buildJsonObject {
            put("frame_width", w)
            put("frame_height", h)
            if (filterModule != null) put("module", filterModule.lowercase(Locale.ROOT))
            put("point_count", pointsObj.size)
            put("roi_count", roisObj.size)
            put("override_point_count", overrideProfile.points.size)
            put("override_roi_count", overrideProfile.rois.size)
            put("points", pointsObj)
            put("rois", roisObj)
        }
    }

    fun setOverrides(
        points: Map<String, PointSpec>,
        rois: Map<String, RoiSpec>,
        frameWidth: Int = 1280,
        frameHeight: Int = 720,
    ): Result<JsonObject> = synchronized(lock) {
        runCatching {
            require(frameWidth in 320..4096 && frameHeight in 240..4096) {
                "frame size out of bounds: ${frameWidth}x${frameHeight}"
            }
            require(points.isNotEmpty() || rois.isNotEmpty()) {
                "At least one point or roi override must be supplied"
            }
            for ((key, spec) in points) {
                validatePointSpec(key, spec)
            }
            for ((key, spec) in rois) {
                validateRoiSpec(key, spec)
            }
            val piRoot = piRootProvider()
            val backupName = backupExistingProfile(piRoot, frameWidth, frameHeight)
            val current = loadOverrideProfile(piRoot, frameWidth, frameHeight)
            val updated = current.copy(
                points = current.points + points,
                rois = current.rois + rois,
            )
            CalibrationStorage.saveProfile(piRoot, frameWidth, frameHeight, updated)
            buildJsonObject {
                put("saved", true)
                put("frame_width", frameWidth)
                put("frame_height", frameHeight)
                if (backupName != null) put("backup_name", backupName)
                put("updated_points", buildJsonArray { points.keys.forEach { add(JsonPrimitive(it)) } })
                put("updated_rois", buildJsonArray { rois.keys.forEach { add(JsonPrimitive(it)) } })
                put("total_override_points", updated.points.size)
                put("total_override_rois", updated.rois.size)
            }
        }
    }

    fun resetOverrides(
        keys: List<String>?,
        module: String?,
        resetAll: Boolean,
        frameWidth: Int = 1280,
        frameHeight: Int = 720,
    ): Result<JsonObject> = synchronized(lock) {
        runCatching {
            require(frameWidth in 320..4096 && frameHeight in 240..4096) {
                "frame size out of bounds: ${frameWidth}x${frameHeight}"
            }
            val cleanKeys = keys?.map { it.trim() }?.filter { it.isNotEmpty() }.orEmpty()
            val cleanModule = module?.trim()?.takeIf { it.isNotEmpty() }
            require(resetAll || cleanKeys.isNotEmpty() || cleanModule != null) {
                "Specify keys, module, or all=true to reset anchor overrides"
            }
            val targetModule = cleanModule?.let { mod ->
                SlotModule.entries.firstOrNull { it.name.equals(mod, ignoreCase = true) }
                    ?: throw IllegalArgumentException("Unknown calibration module: $mod")
            }
            for (k in cleanKeys) {
                require(k in pointSlotMap || k in roiSlotMap) { "Unknown anchor key: $k" }
            }

            val piRoot = piRootProvider()
            val backupName = backupExistingProfile(piRoot, frameWidth, frameHeight)
            val current = loadOverrideProfile(piRoot, frameWidth, frameHeight)

            val keysToRemove = mutableSetOf<String>()
            if (resetAll) {
                keysToRemove += current.points.keys
                keysToRemove += current.rois.keys
            } else {
                keysToRemove += cleanKeys
                if (targetModule != null) {
                    CalibrationCatalog.allSlots
                        .filter { it.module == targetModule }
                        .forEach { keysToRemove += it.key }
                }
            }

            val removedPoints = current.points.keys.filter { it in keysToRemove }
            val removedRois = current.rois.keys.filter { it in keysToRemove }
            val updated = current.copy(
                points = current.points - keysToRemove,
                rois = current.rois - keysToRemove,
            )
            CalibrationStorage.saveProfile(piRoot, frameWidth, frameHeight, updated)
            buildJsonObject {
                put("reset", true)
                put("frame_width", frameWidth)
                put("frame_height", frameHeight)
                if (backupName != null) put("backup_name", backupName)
                put("removed_points", buildJsonArray { removedPoints.forEach { add(JsonPrimitive(it)) } })
                put("removed_rois", buildJsonArray { removedRois.forEach { add(JsonPrimitive(it)) } })
                put("remaining_override_points", updated.points.size)
                put("remaining_override_rois", updated.rois.size)
            }
        }
    }

    private fun validatePointSpec(key: String, spec: PointSpec) {
        require(key in pointSlotMap) { "Unknown point anchor key: $key" }
        require(spec.anchor in validAnchors) {
            "Invalid anchor '${spec.anchor}' for point '$key'; valid: ${validAnchors.sorted()}"
        }
        require(spec.dx.isFinite() && spec.dy.isFinite()) {
            "Point '$key' coordinates must be finite"
        }
        val anchor = Anchor.fromWire(spec.anchor)
        val (ax, ay) = CoordMath.anchorOrigin(anchor, REF_W, REF_H)
        val px = ax + spec.dx
        val py = ay + spec.dy
        require(px in 0.0..REF_W.toDouble() && py in 0.0..REF_H.toDouble()) {
            "Point '$key' resolves to ($px, $py) outside 720p bounds [0..$REF_W, 0..$REF_H]"
        }
    }

    private fun validateRoiSpec(key: String, spec: RoiSpec) {
        require(key in roiSlotMap) { "Unknown roi anchor key: $key" }
        require(spec.anchor in validAnchors) {
            "Invalid anchor '${spec.anchor}' for roi '$key'; valid: ${validAnchors.sorted()}"
        }
        require(spec.x.isFinite() && spec.y.isFinite() && spec.w.isFinite() && spec.h.isFinite()) {
            "ROI '$key' coordinates must be finite"
        }
        require(spec.w > 0.0 && spec.h > 0.0) {
            "ROI '$key' width and height must be positive"
        }
        val anchor = Anchor.fromWire(spec.anchor)
        val (ax, ay) = CoordMath.anchorOrigin(anchor, REF_W, REF_H)
        val x1 = ax + spec.x
        val y1 = ay + spec.y
        val x2 = x1 + spec.w
        val y2 = y1 + spec.h
        require(
            x1 in 0.0..REF_W.toDouble() &&
                y1 in 0.0..REF_H.toDouble() &&
                x2 in x1..REF_W.toDouble() &&
                y2 in y1..REF_H.toDouble(),
        ) {
            "ROI '$key' resolves to [$x1, $y1, ${spec.w}, ${spec.h}] outside 720p bounds [0..$REF_W, 0..$REF_H]"
        }
    }

    private fun loadDefaultProfile(piRoot: File): CalibrationProfile {
        val preset = File(piRoot, "resource/presets/default_anchors.json")
        if (!preset.isFile) return CalibrationProfile(name = "default_1280x720")
        return runCatching {
            capabilityStoreJson.decodeFromString<CalibrationProfile>(preset.readText(Charsets.UTF_8))
        }.getOrDefault(CalibrationProfile(name = "default_1280x720"))
    }

    private fun loadOverrideProfile(piRoot: File, width: Int, height: Int): CalibrationProfile {
        val file = CalibrationStorage.profileFile(piRoot, width, height)
        if (!file.isFile) return CalibrationProfile(name = "${width}x${height}")
        return runCatching {
            capabilityStoreJson.decodeFromString<CalibrationProfile>(file.readText(Charsets.UTF_8))
        }.getOrDefault(CalibrationProfile(name = "${width}x${height}"))
    }

    private fun backupExistingProfile(piRoot: File, width: Int, height: Int): String? {
        val file = CalibrationStorage.profileFile(piRoot, width, height)
        if (!file.isFile) return null
        val backupDir = File(PetitAgentEnv.overridesDir(piRoot), "backups")
        return ConfigBackupManager(backupDir, maxBackups = 20)
            .backup(file.readText(Charsets.UTF_8))
            .getOrNull()
    }

    private fun PointSpec.toJson(): JsonObject = buildJsonObject {
        put("anchor", anchor)
        put("dx", dx)
        put("dy", dy)
    }

    private fun RoiSpec.toJson(): JsonObject = buildJsonObject {
        put("anchor", anchor)
        put("x", x)
        put("y", y)
        put("w", w)
        put("h", h)
    }

    private companion object {
        const val REF_W = 1280
        const val REF_H = 720
    }
}

/**
 * 自定义礼包码存储：与 `<piRoot>/resource/data/redeem_codes.json` 内置码大小写不敏感去重，
 * 所有对外 JSON 摘要统一脱敏为 `prefix+****`，仅 [rawCustomCsv] 供 `PetitRedeemCodes` 执行消费。
 */
class RedeemCodeStore(
    private val storeFile: File,
    private val piRootProvider: () -> File,
) {
    @Serializable
    private data class StoredCodes(val codes: List<String> = emptyList())

    private val lock = Any()

    fun list(includeBuiltin: Boolean = true): JsonObject = synchronized(lock) {
        val builtin = loadBuiltinCodes()
        val custom = loadCustomCodes()
        buildSummary(custom = custom, builtin = builtin, includeBuiltin = includeBuiltin)
    }

    fun addCodes(codes: List<String>): JsonObject = synchronized(lock) {
        val builtin = loadBuiltinCodes()
        val builtinKeys = builtin.mapTo(HashSet()) { it.uppercase(Locale.ROOT) }
        val custom = loadCustomCodes().toMutableList()
        val existingKeys = custom.mapTo(HashSet()) { it.uppercase(Locale.ROOT) }
        var added = 0
        var skippedDuplicates = 0
        var skippedInvalid = 0

        for (raw in codes) {
            val cleaned = raw.trim()
            if (cleaned.isEmpty() || !CODE_PATTERN.matches(cleaned)) {
                skippedInvalid++
                continue
            }
            val key = cleaned.uppercase(Locale.ROOT)
            if (key in builtinKeys || !existingKeys.add(key)) {
                skippedDuplicates++
                continue
            }
            custom += cleaned
            added++
        }
        if (added > 0) {
            saveCustomCodes(custom)
        }
        buildSummary(
            custom = custom,
            builtin = builtin,
            includeBuiltin = true,
            extra = mapOf(
                "added_count" to JsonPrimitive(added),
                "skipped_duplicates" to JsonPrimitive(skippedDuplicates),
                "skipped_invalid" to JsonPrimitive(skippedInvalid),
            ),
        )
    }

    fun removeCodes(codes: List<String>): JsonObject = synchronized(lock) {
        val builtin = loadBuiltinCodes()
        val targets = codes.map { it.trim().uppercase(Locale.ROOT) }.filter { it.isNotEmpty() }.toSet()
        val custom = loadCustomCodes()
        val kept = custom.filterNot { it.uppercase(Locale.ROOT) in targets }
        val removed = custom.size - kept.size
        if (removed > 0) {
            saveCustomCodes(kept)
        }
        buildSummary(
            custom = kept,
            builtin = builtin,
            includeBuiltin = true,
            extra = mapOf("removed_count" to JsonPrimitive(removed)),
        )
    }

    fun clearCustom(): JsonObject = synchronized(lock) {
        val builtin = loadBuiltinCodes()
        val previous = loadCustomCodes().size
        if (previous > 0 || storeFile.exists()) {
            saveCustomCodes(emptyList())
        }
        buildSummary(
            custom = emptyList(),
            builtin = builtin,
            includeBuiltin = true,
            extra = mapOf("cleared_count" to JsonPrimitive(previous)),
        )
    }

    fun rawCustomCsv(): String = synchronized(lock) {
        loadCustomCodes().joinToString(",")
    }

    /** 只读返回内置礼包码大写去重集合，供公告提码预览阶段标注 `alreadyExists` */
    fun builtinCodesUpper(): Set<String> = synchronized(lock) {
        loadBuiltinCodes().mapTo(LinkedHashSet()) { it.uppercase(Locale.ROOT) }
    }

    private fun buildSummary(
        custom: List<String>,
        builtin: List<String>,
        includeBuiltin: Boolean,
        extra: Map<String, JsonPrimitive> = emptyMap(),
    ): JsonObject = buildJsonObject {
        put("total_custom", custom.size)
        put("total_builtin", builtin.size)
        val combinedMasked = buildList {
            if (includeBuiltin) {
                builtin.forEach { add(maskCode(it)) }
            }
            custom.forEach { add(maskCode(it)) }
        }
        put("masked_codes", buildJsonArray { combinedMasked.forEach { add(JsonPrimitive(it)) } })
        put("custom_masked", buildJsonArray { custom.forEach { add(JsonPrimitive(maskCode(it))) } })
        if (includeBuiltin) {
            put("builtin_masked", buildJsonArray { builtin.forEach { add(JsonPrimitive(maskCode(it))) } })
        }
        for ((k, v) in extra) {
            put(k, v)
        }
    }

    private fun loadCustomCodes(): List<String> {
        if (!storeFile.isFile) return emptyList()
        return runCatching {
            capabilityStoreJson.decodeFromString<StoredCodes>(storeFile.readText(Charsets.UTF_8)).codes
                .map { it.trim() }
                .filter { it.isNotEmpty() }
        }.getOrDefault(emptyList())
    }

    private fun saveCustomCodes(codes: List<String>) {
        val encoded = capabilityStoreJson.encodeToString(StoredCodes.serializer(), StoredCodes(codes))
        writeTextAtomically(storeFile, encoded + "\n")
    }

    private fun loadBuiltinCodes(): List<String> {
        val piRoot = runCatching { piRootProvider() }.getOrNull() ?: return emptyList()
        val candidates = listOf(
            File(PetitAgentEnv.overridesDir(piRoot), "data/redeem_codes.json"),
            File(piRoot, "resource/data/redeem_codes.json"),
        )
        val file = candidates.firstOrNull { it.isFile } ?: return emptyList()
        return runCatching {
            val root = capabilityStoreJson.parseToJsonElement(file.readText(Charsets.UTF_8))
            val arr: JsonArray = when (root) {
                is JsonArray -> root
                is JsonObject -> root["codes"]?.jsonArray ?: JsonArray(emptyList())
                else -> JsonArray(emptyList())
            }
            val seen = HashSet<String>()
            buildList {
                for (el in arr) {
                    val code = when (el) {
                        is JsonPrimitive -> el.content.trim()
                        is JsonObject -> el["code"]?.jsonPrimitive?.content?.trim().orEmpty()
                        else -> ""
                    }
                    if (code.isNotEmpty() && seen.add(code.uppercase(Locale.ROOT))) {
                        add(code)
                    }
                }
            }
        }.getOrDefault(emptyList())
    }

    companion object {
        private val CODE_PATTERN = Regex("""^[A-Za-z0-9_-]{3,48}$""")

        /** 将礼包码脱敏为 `prefix+****`（绝不输出完整明文） */
        fun maskCode(code: String): String {
            val trimmed = code.trim()
            if (trimmed.isEmpty()) return "****"
            val prefixLen = when {
                trimmed.length >= 8 -> 4
                trimmed.length >= 5 -> 3
                trimmed.length >= 3 -> 2
                else -> 1
            }
            return trimmed.substring(0, prefixLen) + "****"
        }
    }
}

/**
 * 配置页队列循环参数独立存储（避免修改 `UserConfiguration.kt` 领域结构）。
 */
class PageLoopStore(
    private val storeFile: File,
) {
    private val lock = Any()
    private val mapSerializer = MapSerializer(String.serializer(), PageLoopSettings.serializer())

    fun get(configId: String): PageLoopSettings = synchronized(lock) {
        readAll()[configId] ?: PageLoopSettings()
    }

    fun set(configId: String, settings: PageLoopSettings) = synchronized(lock) {
        require(configId.isNotBlank()) { "configId must not be blank" }
        val normalized = PageLoopSettings(
            enabled = settings.enabled,
            count = settings.count.coerceIn(0, 999),
            intervalSecs = settings.intervalSecs.coerceIn(0, 86_400),
            stopOnError = settings.stopOnError,
        )
        val all = readAll().toMutableMap()
        all[configId] = normalized
        writeTextAtomically(storeFile, capabilityStoreJson.encodeToString(mapSerializer, all) + "\n")
    }

    private fun readAll(): Map<String, PageLoopSettings> {
        if (!storeFile.isFile) return emptyMap()
        return runCatching {
            capabilityStoreJson.decodeFromString(mapSerializer, storeFile.readText(Charsets.UTF_8))
        }.getOrDefault(emptyMap())
    }
}

/**
 * 内存态临时 `pipeline_override` 热覆盖存储（上限 64 条，进程重启自动清空）。
 */
class SessionOverrideStore {
    companion object {
        const val MAX_ENTRIES = 64
    }

    private val lock = Any()
    private val entries = LinkedHashMap<String, JsonObject>()

    fun getAll(): Map<String, JsonObject> = synchronized(lock) {
        LinkedHashMap(entries)
    }

    fun set(target: String, override: JsonObject): Result<Unit> = synchronized(lock) {
        val key = target.trim()
        if (key.isEmpty()) {
            return Result.failure(IllegalArgumentException("target must not be blank"))
        }
        if (key !in entries && entries.size >= MAX_ENTRIES) {
            return Result.failure(
                IllegalStateException("Session override limit reached (max $MAX_ENTRIES entries)"),
            )
        }
        entries[key] = override
        Result.success(Unit)
    }

    fun delete(target: String): Boolean = synchronized(lock) {
        entries.remove(target.trim()) != null
    }

    fun clear() = synchronized(lock) {
        entries.clear()
    }
}
