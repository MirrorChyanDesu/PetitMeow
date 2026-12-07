package com.aliothmoon.maafw.map

import kotlinx.serialization.KSerializer
import kotlinx.serialization.SerialName
import kotlinx.serialization.Serializable
import kotlinx.serialization.descriptors.SerialDescriptor
import kotlinx.serialization.descriptors.buildClassSerialDescriptor
import kotlinx.serialization.encoding.Decoder
import kotlinx.serialization.encoding.Encoder
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonDecoder
import kotlinx.serialization.json.JsonEncoder
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.floatOrNull
import kotlin.math.abs

/** 地图对象种类常量，与 C++20 `agent/include/petit/nav/nav_types.hpp` 1:1 对齐。 */
object MapSpecies {
    const val FRUIT = "fruit"
    const val PLAIN = "plain"
    const val BUILDING = "building"
    const val LANDMARK = "landmark"

    val ALL: Set<String> = setOf(FRUIT, PLAIN, BUILDING, LANDMARK)
    val TREE_SPECIES: Set<String> = setOf(FRUIT, PLAIN)
}

/** 网格覆写类型常量。 */
object CellOverrideKind {
    const val BLOCKED = "blocked"
    const val WALKABLE = "walkable"

    val ALL: Set<String> = setOf(BLOCKED, WALKABLE)
}

/** 任务作用域与区域过滤模式常量（与 C++20 `NavSession` / `route_planner.cpp` 1:1 对齐）。 */
object MapFilterConstants {
    const val TASK_WOODCUTTING = "woodcutting"
    const val TASK_COASTAL_FISHING = "coastal_fishing"
    const val TASK_RIVER_FISHING = "river_fishing"
    const val TASK_BAZAAR_FISHING = "bazaar_fishing"
    const val TASK_COASTAL_PICKUP = "coastal_pickup"
    const val TASK_BUG_CATCH = "bug_catch"
    const val TASK_TONGS = "tongs"
    const val TASK_NPC_CHAT = "npc_chat"
    const val TASK_AUTO_NAVIGATE = "auto_navigate"
    const val TASK_ALL = "*"
    const val ZONE_MODE_INCLUDE_ONLY_IF_NONEMPTY = "include_only_if_nonempty"
    const val SCHEMA_VERSION = 1

    /** 全量接入统一导航架构的标准任务标签（不含通配符 `*`）。 */
    val ALL_NAVIGATION_TASK_TAGS: List<String> = listOf(
        TASK_WOODCUTTING,
        TASK_COASTAL_FISHING,
        TASK_RIVER_FISHING,
        TASK_BAZAAR_FISHING,
        TASK_COASTAL_PICKUP,
        TASK_BUG_CATCH,
        TASK_TONGS,
        TASK_NPC_CHAT,
        TASK_AUTO_NAVIGATE,
    )

    /** 所有已知区域任务作用域标签（含通配符 `*`）。 */
    val KNOWN_ZONE_TASK_TAGS: Set<String> = (ALL_NAVIGATION_TASK_TAGS + TASK_ALL).toSet()
}

/**
 * 兼容 `[x, y]`、`{"x": x, "y": y}`、`{"first": x, "second": y}` 三种线格式的二维浮点对序列化器。
 * 编码统一输出紧凑 JSON 数组 `[x, y]`，与 C++20 `minimap_state.json` 保持一致。
 */
object FloatPairAsArraySerializer : KSerializer<Pair<Float, Float>> {
    override val descriptor: SerialDescriptor = buildClassSerialDescriptor("FloatPair")

    override fun serialize(encoder: Encoder, value: Pair<Float, Float>) {
        val jsonEncoder = encoder as? JsonEncoder
            ?: error("FloatPairAsArraySerializer requires JsonEncoder")
        jsonEncoder.encodeJsonElement(
            JsonArray(
                listOf(
                    JsonPrimitive(value.first),
                    JsonPrimitive(value.second),
                ),
            ),
        )
    }

    override fun deserialize(decoder: Decoder): Pair<Float, Float> {
        val jsonDecoder = decoder as? JsonDecoder
            ?: error("FloatPairAsArraySerializer requires JsonDecoder")
        return when (val element = jsonDecoder.decodeJsonElement()) {
            is JsonArray -> {
                val x = (element.getOrNull(0) as? JsonPrimitive)?.floatOrNull ?: 0f
                val y = (element.getOrNull(1) as? JsonPrimitive)?.floatOrNull ?: 0f
                x to y
            }

            is JsonObject -> {
                val x = ((element["x"] ?: element["first"]) as? JsonPrimitive)?.floatOrNull ?: 0f
                val y = ((element["y"] ?: element["second"]) as? JsonPrimitive)?.floatOrNull ?: 0f
                x to y
            }

            else -> 0f to 0f
        }
    }
}

/** 岛屿全景元数据（`pano_meta.json`）。 */
@Serializable
data class IslandMeta(
    @SerialName("island_id")
    val islandId: String = "",
    @SerialName("display_name")
    val displayName: String = "",
    @SerialName("tile_size_px")
    val tileSizePx: Float = 32f,
    @SerialName("grid_w")
    val gridW: Int = 64,
    @SerialName("grid_h")
    val gridH: Int = 64,
    @SerialName("origin_px_x")
    val originPxX: Float = 0f,
    @SerialName("origin_px_y")
    val originPxY: Float = 0f,
    @SerialName("pano_w")
    val panoW: Int = 0,
    @SerialName("pano_h")
    val panoH: Int = 0,
    @SerialName("use_spherical_unwarp")
    val useSphericalUnwarp: Boolean = false,
    @SerialName("updated_at")
    val updatedAt: String = "",
)

/** 缓存地图对象（`objects.json`）。坐标单位为 tile。 */
@Serializable
data class MapObject(
    val id: String,
    val species: String = MapSpecies.PLAIN,
    @SerialName("has_fruit_now")
    val hasFruitNow: Boolean = false,
    val x: Float = 0f,
    val y: Float = 0f,
    @SerialName("trunk_x")
    val trunkX: Float = x,
    @SerialName("trunk_y")
    val trunkY: Float = y,
    @SerialName("approach_x")
    val approachX: Float = x,
    @SerialName("approach_y")
    val approachY: Float = y,
    val confidence: Float = 1f,
    val removed: Boolean = false,
) {
    val isTree: Boolean
        get() = species in MapSpecies.TREE_SPECIES
}

/** 框选区域（白名单 `include_zones` / 黑名单 `exclude_zones`），坐标单位为 tile。 */
@Serializable
data class MapZone(
    val id: String,
    val label: String = "",
    val x: Float,
    val y: Float,
    val w: Float,
    val h: Float,
    val tasks: List<String> = listOf(MapFilterConstants.TASK_WOODCUTTING),
) {
    /** 将反向拖拽产生的负宽高规范化为 `w >= 0, h >= 0`。 */
    fun normalized(): MapZone {
        val nx = if (w < 0f) x + w else x
        val ny = if (h < 0f) y + h else y
        return copy(x = nx, y = ny, w = abs(w), h = abs(h))
    }

    fun matchesTask(taskTag: String): Boolean {
        if (tasks.isEmpty()) return false
        return tasks.any { tag ->
            tag == MapFilterConstants.TASK_ALL || tag.equals(taskTag, ignoreCase = true)
        }
    }

    fun containsPoint(px: Float, py: Float): Boolean {
        val norm = normalized()
        if (norm.w <= 0f || norm.h <= 0f) return false
        return px >= norm.x && px <= norm.x + norm.w && py >= norm.y && py <= norm.y + norm.h
    }
}

/** 用户手动添加的树/地标节点。 */
@Serializable
data class CustomMapNode(
    val id: String,
    val species: String = MapSpecies.FRUIT,
    val x: Float,
    val y: Float,
    val note: String = "",
)

/** 用户笔刷覆写的网格通行性。 */
@Serializable
data class CellOverride(
    val gx: Int,
    val gy: Int,
    val kind: String = CellOverrideKind.BLOCKED,
)

/**
 * 用户覆写配置（`user_overrides.json`），与 C++20 `island_cache.cpp` 严格 1:1 字段对齐。
 * 每次原子保存单调递增 [revision]，供运行中的 C++20 Agent 零重启热重载。
 */
@Serializable
data class UserMapOverrides(
    @SerialName("schema_version")
    val schemaVersion: Int = MapFilterConstants.SCHEMA_VERSION,
    val revision: Long = 0L,
    @SerialName("island_id")
    val islandId: String = "",
    @SerialName("zone_mode")
    val zoneMode: String = MapFilterConstants.ZONE_MODE_INCLUDE_ONLY_IF_NONEMPTY,
    @SerialName("include_zones")
    val includeZones: List<MapZone> = emptyList(),
    @SerialName("exclude_zones")
    val excludeZones: List<MapZone> = emptyList(),
    @SerialName("excluded_ids")
    val excludedIds: List<String> = emptyList(),
    @SerialName("force_included_ids")
    val forceIncludedIds: List<String> = emptyList(),
    @SerialName("custom_nodes")
    val customNodes: List<CustomMapNode> = emptyList(),
    @SerialName("type_overrides")
    val typeOverrides: Map<String, String> = emptyMap(),
    @SerialName("cell_overrides")
    val cellOverrides: List<CellOverride> = emptyList(),
    @SerialName("runtime_false_positives")
    val runtimeFalsePositives: List<String> = emptyList(),
)

/** 实时小地图状态快照（`minimap_state.json`，由 C++20 Agent <=12Hz 原子写出，与 `nav_types.hpp` 1:1 对齐）。 */
@Serializable
data class MinimapStateSnapshot(
    @SerialName("island_id")
    val islandId: String = "",
    val revision: Long = 0L,
    @SerialName("pano_w")
    val panoW: Int = 0,
    @SerialName("pano_h")
    val panoH: Int = 0,
    @SerialName("pano_updated_at")
    val panoUpdatedAt: Long = 0L,
    @SerialName("phase")
    val phase: String = "idle",
    @SerialName("player_x")
    val playerX: Float = 0f,
    @SerialName("player_y")
    val playerY: Float = 0f,
    @SerialName("player_yaw_deg")
    val playerYawDeg: Float = 0f,
    @SerialName("sigma_xy")
    val sigmaXy: Float = 0f,
    @SerialName("w_vo")
    val wVo: Float = 0f,
    @SerialName("target_id")
    val targetId: String = "",
    @SerialName("active_path")
    val activePath: List<@Serializable(with = FloatPairAsArraySerializer::class) Pair<Float, Float>> = emptyList(),
    @SerialName("tsp_order")
    val tspOrder: List<String> = emptyList(),
    @SerialName("targets_total")
    val targetsTotal: Int = 0,
    @SerialName("targets_done")
    val targetsDone: Int = 0,
    @SerialName("status")
    val status: String = "idle",
    @SerialName("updated_at_ms")
    val updatedAtMs: Long = 0L,
)

/** 每日砍树进度（`daily_progress.json`，UTC+8 06:00 重置）。 */
@Serializable
data class DailyProgress(
    @SerialName("game_day")
    val gameDay: String = "",
    @SerialName("completed_ids")
    val completedIds: Set<String> = emptySet(),
    @SerialName("shaken_ids")
    val shakenIds: List<String> = emptyList(),
)

/** 岛屿运动学与箭头偏移校准参数（`calibration.json`）。 */
@Serializable
data class IslandNavCalibration(
    @SerialName("v_walk")
    val vWalk: Double = 0.0,
    @SerialName("v_sprint")
    val vSprint: Double = 0.0,
    @SerialName("deg_per_camera_px")
    val degPerCameraPx: Double = 0.0,
    @SerialName("arrow_foot_offset_px")
    val arrowFootOffsetPx: Double = 0.0,
    @SerialName("self_player_name")
    val selfPlayerName: String = "",
)

/** `grid.bin` 通行网格轻量载体（magic = `"PMGD"`）。 */
data class IslandGridData(
    val width: Int,
    val height: Int,
    val tileSizePx: Float,
    val cells: ByteArray,
) {
    fun cellAt(gx: Int, gy: Int): Int {
        if (gx < 0 || gy < 0 || gx >= width || gy >= height) return 0
        val idx = gy * width + gx
        return if (idx in cells.indices) cells[idx].toInt() and 0xFF else 0
    }

    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is IslandGridData) return false
        return width == other.width &&
            height == other.height &&
            tileSizePx == other.tileSizePx &&
            cells.contentEquals(other.cells)
    }

    override fun hashCode(): Int {
        var result = width
        result = 31 * result + height
        result = 31 * result + tileSizePx.hashCode()
        result = 31 * result + cells.contentHashCode()
        return result
    }
}

/** 岛屿列表摘要项。 */
data class IslandSummary(
    val islandId: String,
    val displayName: String,
    val objectCount: Int,
    val treeCount: Int,
    val overrideRevision: Long,
    val includeZoneCount: Int,
    val excludeZoneCount: Int,
    val updatedAt: String,
    val hasPanorama: Boolean,
)

/** 单岛屿完整缓存数据包（不含大图 Bitmap，避免主线程/纯 JVM 负载过重）。 */
data class IslandMapBundle(
    val islandId: String,
    val meta: IslandMeta,
    val objects: List<MapObject>,
    val overrides: UserMapOverrides,
    val dailyProgress: DailyProgress,
    val calibration: IslandNavCalibration?,
    val minimapState: MinimapStateSnapshot?,
    val grid: IslandGridData?,
    val hasPanorama: Boolean,
)

/** 过滤评估结果：5 个集合两两互斥，基数之和恒等于 [totalTrees]。 */
data class EvaluatedTargets(
    val activeIds: Set<String> = emptySet(),
    val excludedByZoneIds: Set<String> = emptySet(),
    val excludedManualIds: Set<String> = emptySet(),
    val falsePositiveIds: Set<String> = emptySet(),
    val completedIds: Set<String> = emptySet(),
    val totalTrees: Int = 0,
)

/**
 * 与 C++20 `route_planner.cpp::filter_targets_with_overrides` 严格一致的目标过滤优先级：
 * 1. 合并 `custom_nodes` 与 `type_overrides`（仅对 `fruit`/`plain` 树木计数与过滤）
 * 2. 排除 `completedIds`
 * 3. 排除 `excluded_ids`
 * 4. 保留 `force_included_ids`（可穿透区域过滤与 `runtime_false_positives`）
 * 5. 若 `include_zones` 存在匹配 `taskTag`（或 `"*"`）的区域，仅保留落在至少一个匹配 `include_zone` 内的节点
 * 6. 排除落在任一匹配 `exclude_zone` 内的节点
 * 7. 排除 `runtime_false_positives`（未命中 `force_included_ids` 时）
 */
object IslandTargetFilter {

    /** 合并原始检测对象、用户自定义节点与种类覆写，供过滤器与画布共用。 */
    fun mergeObjects(
        objects: List<MapObject>,
        overrides: UserMapOverrides,
    ): List<MapObject> {
        val merged = LinkedHashMap<String, MapObject>(objects.size + overrides.customNodes.size)
        for (obj in objects) {
            if (!obj.removed && obj.id.isNotEmpty()) {
                merged[obj.id] = obj
            }
        }
        for (custom in overrides.customNodes) {
            if (custom.id.isEmpty()) continue
            val normalizedSpecies = custom.species.takeIf { it in MapSpecies.ALL } ?: MapSpecies.FRUIT
            merged[custom.id] = MapObject(
                id = custom.id,
                species = normalizedSpecies,
                hasFruitNow = normalizedSpecies == MapSpecies.FRUIT,
                x = custom.x,
                y = custom.y,
                trunkX = custom.x,
                trunkY = custom.y,
                approachX = custom.x,
                approachY = custom.y,
                confidence = 1f,
            )
        }
        if (overrides.typeOverrides.isEmpty()) {
            return merged.values.toList()
        }
        return merged.values.map { obj ->
            val overrideSpecies = overrides.typeOverrides[obj.id]
            if (overrideSpecies != null && overrideSpecies in MapSpecies.ALL && overrideSpecies != obj.species) {
                val wasFruit = obj.species == MapSpecies.FRUIT
                obj.copy(
                    species = overrideSpecies,
                    hasFruitNow = when {
                        overrideSpecies == MapSpecies.FRUIT && !wasFruit -> true
                        overrideSpecies != MapSpecies.FRUIT -> false
                        else -> obj.hasFruitNow
                    },
                )
            } else {
                obj
            }
        }
    }

    fun evaluate(
        objects: List<MapObject>,
        overrides: UserMapOverrides,
        taskTag: String = MapFilterConstants.TASK_WOODCUTTING,
        completedIds: Set<String> = emptySet(),
    ): EvaluatedTargets {
        val merged = mergeObjects(objects, overrides)
        val excludedSet = overrides.excludedIds.toSet()
        val forceIncludedSet = overrides.forceIncludedIds.toSet()
        val falsePositiveSet = overrides.runtimeFalsePositives.toSet()
        val matchingIncludes = overrides.includeZones
            .map { it.normalized() }
            .filter { it.matchesTask(taskTag) }
        val matchingExcludes = overrides.excludeZones
            .map { it.normalized() }
            .filter { it.matchesTask(taskTag) }
        val enforceIncludeWhitelist = matchingIncludes.isNotEmpty() &&
            (overrides.zoneMode.isBlank() || overrides.zoneMode == MapFilterConstants.ZONE_MODE_INCLUDE_ONLY_IF_NONEMPTY)

        val active = LinkedHashSet<String>()
        val excludedByZone = LinkedHashSet<String>()
        val excludedManual = LinkedHashSet<String>()
        val falsePositives = LinkedHashSet<String>()
        val completedTrees = LinkedHashSet<String>()
        var totalTrees = 0

        for (obj in merged) {
            if (!obj.isTree) continue
            totalTrees++
            val id = obj.id
            when {
                id in completedIds -> completedTrees += id
                id in excludedSet -> excludedManual += id
                id in forceIncludedSet -> active += id
                enforceIncludeWhitelist && matchingIncludes.none { it.containsPoint(obj.x, obj.y) } ->
                    excludedByZone += id
                matchingExcludes.any { it.containsPoint(obj.x, obj.y) } ->
                    excludedByZone += id
                id in falsePositiveSet -> falsePositives += id
                else -> active += id
            }
        }

        return EvaluatedTargets(
            activeIds = active,
            excludedByZoneIds = excludedByZone,
            excludedManualIds = excludedManual,
            falsePositiveIds = falsePositives,
            completedIds = completedTrees,
            totalTrees = totalTrees,
        )
    }

    /** 统计单个框选区域内包含的树木数量（基于合并后的对象列表）。 */
    fun countTreesInZone(
        mergedObjects: List<MapObject>,
        zone: MapZone,
    ): Int {
        val norm = zone.normalized()
        return mergedObjects.count { it.isTree && norm.containsPoint(it.x, it.y) }
    }
}
