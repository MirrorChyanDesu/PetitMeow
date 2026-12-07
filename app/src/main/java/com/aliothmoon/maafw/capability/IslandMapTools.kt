package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.map.IslandMapRepository
import com.aliothmoon.maafw.map.IslandTargetFilter
import com.aliothmoon.maafw.map.MapFilterConstants
import com.aliothmoon.maafw.map.MapSpecies
import com.aliothmoon.maafw.map.MapZone
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.put
import java.util.Locale

private const val MAX_ZONES_PER_LIST = 64
private const val MAX_IDS_PER_LIST = 2_048

/**
 * 岛屿缓存地图 MCP / Capability 工具集（复用 [CapabilityTool] 契约，供 `CapabilityRuntime.createRegistry` 注册）：
 * - `list_cached_islands` (`READ_ONLY`)
 * - `get_island_map_summary` (`READ_ONLY`)
 * - `set_map_overrides` (`CONFIG_WRITE`)
 */
fun buildIslandMapTools(platform: CapabilityPlatform): List<CapabilityTool> = listOf(
    CapabilityTool(
        name = "list_cached_islands",
        description = "List cached island maps under <piRoot>/cache/islands/ with display name, object/tree counts, override revision, zone counts, and updated timestamp.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(),
        execute = { _, _ -> catchingArgs { executeListCachedIslands(platform) } },
    ),
    CapabilityTool(
        name = "get_island_map_summary",
        description = "Return detailed summary for a cached island_id: species counts, active vs excluded trees under current include/exclude zones, daily progress, calibration constants, and live pose.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(
            properties = mapOf(
                "island_id" to propString("Safe cached island identifier (see list_cached_islands)."),
                "task_tag" to propString("Optional task scope tag used to evaluate zone filters (default: woodcutting)."),
            ),
            required = listOf("island_id"),
        ),
        execute = { _, args -> catchingArgs { executeGetIslandMapSummary(platform, args) } },
    ),
    CapabilityTool(
        name = "set_map_overrides",
        description = "Atomically update user_overrides.json for a cached island (include_zones, exclude_zones, excluded_ids, force_included_ids, reset_false_positives, clear_zones) and increment revision for live agent hot-reload.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "island_id" to propString("Safe cached island identifier."),
                "zone_mode" to propString(
                    "Zone evaluation mode.",
                    enumValues = listOf(MapFilterConstants.ZONE_MODE_INCLUDE_ONLY_IF_NONEMPTY),
                ),
                "clear_zones" to propBool("Clear existing include_zones and exclude_zones before applying any newly provided zones."),
                "reset_false_positives" to propBool("Clear runtime_false_positives list."),
                "include_zones" to propArray(
                    "Replace whitelist include_zones (trees inside matching zones are kept when non-empty).",
                    zoneItemSchema(),
                    maxItems = MAX_ZONES_PER_LIST,
                ),
                "exclude_zones" to propArray(
                    "Replace blacklist exclude_zones.",
                    zoneItemSchema(),
                    maxItems = MAX_ZONES_PER_LIST,
                ),
                "excluded_ids" to propArray(
                    "Replace manually excluded object IDs.",
                    propString("Object ID."),
                    maxItems = MAX_IDS_PER_LIST,
                ),
                "force_included_ids" to propArray(
                    "Replace force-included object IDs (bypass zones and runtime_false_positives).",
                    propString("Object ID."),
                    maxItems = MAX_IDS_PER_LIST,
                ),
            ),
            required = listOf("island_id"),
        ),
        execute = { _, args ->
            withContext(Dispatchers.IO) {
                catchingArgs { executeSetMapOverrides(platform, args) }
            }
        },
    ),
)

private fun zoneItemSchema(): JsonObject = schemaObject(
    properties = mapOf(
        "id" to propString("Unique zone identifier."),
        "label" to propString("Human-readable zone label."),
        "x" to propNumber("Left coordinate in tile units."),
        "y" to propNumber("Top coordinate in tile units."),
        "w" to propNumber("Width in tile units (> 0).", min = 0.01),
        "h" to propNumber("Height in tile units (> 0).", min = 0.01),
        "tasks" to propArray("Task tags this zone applies to (e.g. [\"woodcutting\"] or [\"*\"]).", propString("Task tag.")),
    ),
    required = listOf("x", "y", "w", "h"),
)

private fun executeListCachedIslands(platform: CapabilityPlatform): CapabilityResult {
    val piRoot = platform.piRootOrNull()
        ?: return CapabilityResult.Failure(code = "not_ready", message = "PI root is not installed or ready.")
    val repo = IslandMapRepository(piRoot)
    val islands = repo.listIslands()
    return CapabilityResult.Success(
        buildJsonObject {
            put("count", islands.size)
            put(
                "islands",
                buildJsonArray {
                    for (item in islands) {
                        add(
                            buildJsonObject {
                                put("island_id", item.islandId)
                                put("display_name", item.displayName)
                                put("object_count", item.objectCount)
                                put("tree_count", item.treeCount)
                                put("override_revision", item.overrideRevision)
                                put("include_zone_count", item.includeZoneCount)
                                put("exclude_zone_count", item.excludeZoneCount)
                                put("updated_at", item.updatedAt)
                                put("has_panorama", item.hasPanorama)
                            },
                        )
                    }
                },
            )
        },
    )
}

private fun executeGetIslandMapSummary(
    platform: CapabilityPlatform,
    args: JsonObject,
): CapabilityResult {
    val islandId = args.reqString("island_id")
    require(IslandMapRepository.isSafeIslandId(islandId)) { "Unsafe island_id rejected: $islandId" }
    val taskTag = args.optString("task_tag") ?: MapFilterConstants.TASK_WOODCUTTING
    val piRoot = platform.piRootOrNull()
        ?: return CapabilityResult.Failure(code = "not_ready", message = "PI root is not installed or ready.")
    val repo = IslandMapRepository(piRoot)
    val bundle = repo.loadIslandBundle(islandId)
        ?: return CapabilityResult.Failure(code = "not_found", message = "Cached island not found: $islandId")

    val merged = IslandTargetFilter.mergeObjects(bundle.objects, bundle.overrides)
    val evaluated = IslandTargetFilter.evaluate(
        objects = bundle.objects,
        overrides = bundle.overrides,
        taskTag = taskTag,
        completedIds = bundle.dailyProgress.completedIds,
    )
    val fruitTotal = merged.count { it.species == MapSpecies.FRUIT }
    val fruitWithNow = merged.count { it.species == MapSpecies.FRUIT && it.hasFruitNow }
    val plainTotal = merged.count { it.species == MapSpecies.PLAIN }
    val buildingTotal = merged.count { it.species == MapSpecies.BUILDING }
    val landmarkTotal = merged.count { it.species == MapSpecies.LANDMARK }

    return CapabilityResult.Success(
        buildJsonObject {
            put("island_id", bundle.islandId)
            put("task_tag", taskTag)
            put("has_panorama", bundle.hasPanorama)
            put("has_grid", bundle.grid != null)
            put(
                "meta",
                buildJsonObject {
                    put("display_name", bundle.meta.displayName)
                    put("tile_size_px", bundle.meta.tileSizePx.toDouble())
                    put("grid_w", bundle.meta.gridW)
                    put("grid_h", bundle.meta.gridH)
                    put("origin_px_x", bundle.meta.originPxX.toDouble())
                    put("origin_px_y", bundle.meta.originPxY.toDouble())
                    put("updated_at", bundle.meta.updatedAt)
                },
            )
            put(
                "counts",
                buildJsonObject {
                    put("total_objects", merged.size)
                    put("total_trees", evaluated.totalTrees)
                    put("fruit", fruitTotal)
                    put("fruit_with_fruit_now", fruitWithNow)
                    put("plain", plainTotal)
                    put("building", buildingTotal)
                    put("landmark", landmarkTotal)
                    put("custom_nodes", bundle.overrides.customNodes.size)
                },
            )
            put(
                "targets",
                buildJsonObject {
                    put("active_count", evaluated.activeIds.size)
                    put("excluded_by_zone_count", evaluated.excludedByZoneIds.size)
                    put("excluded_manual_count", evaluated.excludedManualIds.size)
                    put("false_positive_count", evaluated.falsePositiveIds.size)
                    put("completed_count", evaluated.completedIds.size)
                    put("active_ids", stringArray(evaluated.activeIds))
                },
            )
            put(
                "overrides",
                buildJsonObject {
                    put("revision", bundle.overrides.revision)
                    put("zone_mode", bundle.overrides.zoneMode)
                    put("include_zones", zonesArray(bundle.overrides.includeZones))
                    put("exclude_zones", zonesArray(bundle.overrides.excludeZones))
                    put("excluded_ids", stringArray(bundle.overrides.excludedIds))
                    put("force_included_ids", stringArray(bundle.overrides.forceIncludedIds))
                    put("runtime_false_positives", stringArray(bundle.overrides.runtimeFalsePositives))
                    put("type_overrides_count", bundle.overrides.typeOverrides.size)
                    put("cell_overrides_count", bundle.overrides.cellOverrides.size)
                },
            )
            put(
                "daily_progress",
                buildJsonObject {
                    put("game_day", bundle.dailyProgress.gameDay)
                    put("completed_count", bundle.dailyProgress.completedIds.size)
                },
            )
            val cal = bundle.calibration
            if (cal != null) {
                put(
                    "calibration",
                    buildJsonObject {
                        put("v_walk", cal.vWalk)
                        put("v_sprint", cal.vSprint)
                        put("deg_per_camera_px", cal.degPerCameraPx)
                        put("arrow_foot_offset_px", cal.arrowFootOffsetPx)
                        // 仅返回是否配置了玩家名，避免向 MCP 外部回显昵称 PII
                        put("has_self_player_name", cal.selfPlayerName.isNotBlank())
                    },
                )
            }
            val live = bundle.minimapState
            if (live != null) {
                put(
                    "live_pose",
                    buildJsonObject {
                        put("revision", live.revision)
                        put("player_x", live.playerX.toDouble())
                        put("player_y", live.playerY.toDouble())
                        put("player_yaw_deg", live.playerYawDeg.toDouble())
                        put("sigma_xy", live.sigmaXy.toDouble())
                        put("w_vo", live.wVo.toDouble())
                        put("target_id", live.targetId)
                        put("active_path_len", live.activePath.size)
                        put("tsp_order_len", live.tspOrder.size)
                        put("updated_at_ms", live.updatedAtMs)
                    },
                )
            }
        },
    )
}

private fun executeSetMapOverrides(
    platform: CapabilityPlatform,
    args: JsonObject,
): CapabilityResult {
    val islandId = args.reqString("island_id")
    require(IslandMapRepository.isSafeIslandId(islandId)) { "Unsafe island_id rejected: $islandId" }
    val piRoot = platform.piRootOrNull()
        ?: return CapabilityResult.Failure(code = "not_ready", message = "PI root is not installed or ready.")
    val repo = IslandMapRepository(piRoot)
    val dir = repo.islandDirOrNull(islandId)
    if (dir == null || !dir.isDirectory) {
        return CapabilityResult.Failure(code = "not_found", message = "Cached island not found: $islandId")
    }

    val zoneMode = args.optString("zone_mode")
    if (zoneMode != null) {
        require(zoneMode == MapFilterConstants.ZONE_MODE_INCLUDE_ONLY_IF_NONEMPTY) {
            "Unsupported zone_mode: $zoneMode"
        }
    }
    val clearZones = args.optBool("clear_zones", false)
    val resetFalsePositives = args.optBool("reset_false_positives", false)
    val includeZones = parseZoneList(args, "include_zones", defaultPrefix = "inc")
    val excludeZones = parseZoneList(args, "exclude_zones", defaultPrefix = "exc")
    val excludedIds = parseIdList(args, "excluded_ids")
    val forceIncludedIds = parseIdList(args, "force_included_ids")

    val hasAnyMutation = zoneMode != null ||
        clearZones ||
        resetFalsePositives ||
        includeZones != null ||
        excludeZones != null ||
        excludedIds != null ||
        forceIncludedIds != null
    require(hasAnyMutation) { "At least one override field must be provided." }

    val current = repo.loadOverrides(islandId)
    var updated = current
    if (zoneMode != null) {
        updated = updated.copy(zoneMode = zoneMode)
    }
    if (clearZones) {
        updated = updated.copy(includeZones = emptyList(), excludeZones = emptyList())
    }
    if (includeZones != null) {
        updated = updated.copy(includeZones = includeZones)
    }
    if (excludeZones != null) {
        updated = updated.copy(excludeZones = excludeZones)
    }
    if (excludedIds != null) {
        updated = updated.copy(excludedIds = excludedIds)
    }
    if (forceIncludedIds != null) {
        updated = updated.copy(forceIncludedIds = forceIncludedIds)
    }
    if (resetFalsePositives) {
        updated = updated.copy(runtimeFalsePositives = emptyList())
    }

    val backupFile = repo.backupOverrides(islandId)
    val saved = repo.saveOverrides(islandId, updated)
    val objects = repo.loadObjects(islandId)
    val progress = repo.loadDailyProgress(islandId)
    val evaluated = IslandTargetFilter.evaluate(
        objects = objects,
        overrides = saved,
        completedIds = progress.completedIds,
    )

    return CapabilityResult.Success(
        buildJsonObject {
            put("island_id", islandId)
            put("previous_revision", current.revision)
            put("revision", saved.revision)
            if (backupFile != null) {
                put("backup_file", backupFile.name)
            }
            put("include_zone_count", saved.includeZones.size)
            put("exclude_zone_count", saved.excludeZones.size)
            put("excluded_id_count", saved.excludedIds.size)
            put("force_included_id_count", saved.forceIncludedIds.size)
            put("false_positive_count", saved.runtimeFalsePositives.size)
            put("active_count", evaluated.activeIds.size)
            put("excluded_by_zone_count", evaluated.excludedByZoneIds.size)
            put("excluded_manual_count", evaluated.excludedManualIds.size)
            put("total_trees", evaluated.totalTrees)
        },
    )
}

private fun parseZoneList(
    args: JsonObject,
    key: String,
    defaultPrefix: String,
): List<MapZone>? {
    val el = args[key] ?: return null
    if (el is JsonNull) return null
    val arr = el as? JsonArray ?: throw IllegalArgumentException("Argument '$key' must be an array of zone objects")
    require(arr.size <= MAX_ZONES_PER_LIST) { "Argument '$key' exceeds max $MAX_ZONES_PER_LIST zones" }
    val seenIds = HashSet<String>(arr.size)
    return arr.mapIndexed { idx, item ->
        val obj = item as? JsonObject
            ?: throw IllegalArgumentException("Argument '$key[$idx]' must be a JSON object")
        val rawId = obj.optString("id") ?: String.format(Locale.ROOT, "%s_%03d", defaultPrefix, idx + 1)
        require(rawId.length <= 64 && seenIds.add(rawId)) {
            "Argument '$key[$idx].id' is empty, too long, or duplicated: $rawId"
        }
        val label = (obj.optString("label") ?: rawId).take(64)
        val x = readFiniteFloat(obj, "x", "$key[$idx]")
        val y = readFiniteFloat(obj, "y", "$key[$idx]")
        val w = readFiniteFloat(obj, "w", "$key[$idx]")
        val h = readFiniteFloat(obj, "h", "$key[$idx]")
        require(w > 0f && h > 0f) { "Argument '$key[$idx]' requires w > 0 and h > 0" }
        val tasks = obj.optStringList("tasks")
            ?.map { it.trim() }
            ?.filter { it.isNotEmpty() }
            ?.distinct()
            ?.takeIf { it.isNotEmpty() }
            ?: listOf(MapFilterConstants.TASK_WOODCUTTING)
        MapZone(id = rawId, label = label, x = x, y = y, w = w, h = h, tasks = tasks).normalized()
    }
}

private fun parseIdList(args: JsonObject, key: String): List<String>? {
    val list = args.optStringList(key) ?: return null
    require(list.size <= MAX_IDS_PER_LIST) { "Argument '$key' exceeds max $MAX_IDS_PER_LIST entries" }
    return list.mapIndexed { idx, raw ->
        val trimmed = raw.trim()
        require(trimmed.isNotEmpty() && trimmed.length <= 96) {
            "Argument '$key[$idx]' must be a non-empty string (<= 96 chars)"
        }
        trimmed
    }.distinct()
}

private fun readFiniteFloat(obj: JsonObject, field: String, path: String): Float {
    val prim = obj[field] as? JsonPrimitive
    val value = prim?.takeIf { !it.isString }?.doubleOrNull
    require(value != null && value.isFinite()) { "Missing or invalid finite number '$path.$field'" }
    require(value in -100_000.0..100_000.0) { "Number '$path.$field' out of valid map bounds" }
    return value.toFloat()
}

private fun stringArray(items: Iterable<String>): JsonArray = buildJsonArray {
    for (item in items) add(JsonPrimitive(item))
}

private fun zonesArray(zones: List<MapZone>): JsonArray = buildJsonArray {
    for (z in zones) {
        add(
            buildJsonObject {
                put("id", z.id)
                put("label", z.label)
                put("x", z.x.toDouble())
                put("y", z.y.toDouble())
                put("w", z.w.toDouble())
                put("h", z.h.toDouble())
                put("tasks", stringArray(z.tasks))
            },
        )
    }
}
