package com.aliothmoon.maafw.map

import kotlin.math.abs

/** 触发全景底图与地图资产重载的具体原因。 */
enum class PanoReloadReason {
    ISLAND_SWITCHED,
    PANO_UPDATED_AT_CHANGED,
    PHASE_READY_BUMPED,
    DIMENSION_MISMATCH,
    DISK_STAMP_CHANGED,
}

/** 缓存失效检查结论：非空表示必须淘汰旧 Bitmap 并重载目标岛屿的全景与网格数据。 */
data class PanoReloadDecision(
    val targetIslandId: String,
    val reason: PanoReloadReason,
    val dimReloadKey: String? = null,
)

/**
 * 全景底图与网格缓存失效追踪器（供 `IslandMapViewModel` 与 `FloatingMinimapController` 共享）。
 *
 * 设计要点：
 * - 同时监测 `minimap_state.json`（活动岛屿切换、`pano_updated_at`、`phase == "ready"` 时间戳推进、
 *   `pano_w x pano_h` 尺寸变化）与磁盘 `PanoCacheStamp`（`pano_meta.json` 与 `pano_rect.png`）；
 * - 对瞬态维度不一致使用 `lastDimReloadKey` 去重，避免磁盘图片尚未写完时陷入无限重载循环；
 * - 优先使用原始未下采样尺寸比对 `pano_w x pano_h`，避免 `inSampleSize > 1` 触发误报重载。
 */
internal class PanoCacheTracker(
    private val maxSidePx: Int = IslandMapRepository.MAX_PANO_SIDE_PX,
) {
    private var loadedIslandId: String? = null
    private var loadedStamp: PanoCacheStamp? = null
    private var loadedPanoUpdatedAt: Long = 0L
    private var loadedReadyUpdatedAtMs: Long = 0L
    private var loadedSourceW: Int = 0
    private var loadedSourceH: Int = 0
    private var loadedBitmapW: Int = 0
    private var loadedBitmapH: Int = 0
    private var lastDimReloadKey: String? = null

    fun reset() {
        loadedIslandId = null
        loadedStamp = null
        loadedPanoUpdatedAt = 0L
        loadedReadyUpdatedAtMs = 0L
        loadedSourceW = 0
        loadedSourceH = 0
        loadedBitmapW = 0
        loadedBitmapH = 0
        lastDimReloadKey = null
    }

    /** 记录一次完整磁盘加载后的全景缓存基线。 */
    fun recordLoaded(
        islandId: String,
        stamp: PanoCacheStamp?,
        minimapState: MinimapStateSnapshot?,
        bitmapWidth: Int,
        bitmapHeight: Int,
        sourceWidth: Int = stamp?.panoW ?: 0,
        sourceHeight: Int = stamp?.panoH ?: 0,
        triggerMinimapState: MinimapStateSnapshot? = null,
        triggeredDimReloadKey: String? = null,
    ) {
        val switchedIsland = loadedIslandId != islandId
        loadedIslandId = islandId
        loadedStamp = stamp

        val effectivePanoUpdatedAt = when {
            minimapState != null && minimapState.panoUpdatedAt > 0L -> minimapState.panoUpdatedAt
            triggerMinimapState != null && triggerMinimapState.panoUpdatedAt > 0L -> triggerMinimapState.panoUpdatedAt
            stamp != null && stamp.metaUpdatedAt > 0L -> stamp.metaUpdatedAt
            else -> 0L
        }
        loadedPanoUpdatedAt = effectivePanoUpdatedAt

        val bundleReadyMs = if (minimapState?.phase == PHASE_READY && minimapState.updatedAtMs > 0L) {
            minimapState.updatedAtMs
        } else {
            0L
        }
        val triggerReadyMs = if (triggerMinimapState?.phase == PHASE_READY && triggerMinimapState.updatedAtMs > 0L) {
            triggerMinimapState.updatedAtMs
        } else {
            0L
        }
        val nextReadyMs = maxOf(bundleReadyMs, triggerReadyMs)
        loadedReadyUpdatedAtMs = if (switchedIsland) {
            nextReadyMs
        } else {
            maxOf(loadedReadyUpdatedAtMs, nextReadyMs)
        }

        loadedSourceW = when {
            sourceWidth > 0 -> sourceWidth
            stamp != null && stamp.panoW > 0 -> stamp.panoW
            else -> 0
        }
        loadedSourceH = when {
            sourceHeight > 0 -> sourceHeight
            stamp != null && stamp.panoH > 0 -> stamp.panoH
            else -> 0
        }
        loadedBitmapW = bitmapWidth.coerceAtLeast(0)
        loadedBitmapH = bitmapHeight.coerceAtLeast(0)

        val liveForDimCheck = minimapState ?: triggerMinimapState
        val stillMismatched = liveForDimCheck != null &&
            liveForDimCheck.panoW > 0 &&
            liveForDimCheck.panoH > 0 &&
            isDimensionMismatch(liveForDimCheck.panoW, liveForDimCheck.panoH)

        // 瞬态不匹配时保留本次 dimReloadKey，直到磁盘文件变更或维度恢复一致再清除
        lastDimReloadKey = when {
            switchedIsland -> null
            triggeredDimReloadKey != null && stillMismatched -> triggeredDimReloadKey
            !stillMismatched -> null
            else -> lastDimReloadKey
        }
    }

    /**
     * 评估当前轮询快照是否需要淘汰旧 Bitmap 并重新加载全景与网格数据。
     * 返回 `null` 表示现有全景缓存仍有效。
     */
    fun evaluate(
        currentIslandId: String,
        minimapState: MinimapStateSnapshot?,
        diskStamp: PanoCacheStamp?,
        autoFollowActiveIsland: Boolean = true,
        detectPhaseReadyBump: Boolean = true,
    ): PanoReloadDecision? {
        // 1. 活动岛屿切换（仅在自动跟随且新 island_id 通过安全校验时触发）
        if (autoFollowActiveIsland && minimapState != null) {
            val liveId = minimapState.islandId.trim()
            if (liveId.isNotEmpty() &&
                liveId != currentIslandId &&
                IslandMapRepository.isSafeIslandId(liveId)
            ) {
                return PanoReloadDecision(
                    targetIslandId = liveId,
                    reason = PanoReloadReason.ISLAND_SWITCHED,
                )
            }
        }

        // 2. C++20 Agent 推进 pano_updated_at 时间戳
        if (minimapState != null &&
            minimapState.panoUpdatedAt > 0L &&
            minimapState.panoUpdatedAt != loadedPanoUpdatedAt
        ) {
            return PanoReloadDecision(
                targetIslandId = currentIslandId,
                reason = PanoReloadReason.PANO_UPDATED_AT_CHANGED,
            )
        }

        // 3. phase == "ready" 时间戳推进（初始化/增量更新建图完成）
        if (detectPhaseReadyBump &&
            minimapState != null &&
            minimapState.phase == PHASE_READY &&
            minimapState.updatedAtMs > 0L &&
            minimapState.updatedAtMs != loadedReadyUpdatedAtMs
        ) {
            return PanoReloadDecision(
                targetIslandId = currentIslandId,
                reason = PanoReloadReason.PHASE_READY_BUMPED,
            )
        }

        // 4. 磁盘 pano_meta.json updated_at 或 pano_rect.png (lastModified, length) / 尺寸变化
        if (diskStamp != null && diskStamp.hasChangedSince(loadedStamp)) {
            return PanoReloadDecision(
                targetIslandId = currentIslandId,
                reason = PanoReloadReason.DISK_STAMP_CHANGED,
            )
        }

        // 5. minimap_state 上报 pano_w x pano_h 与缓存图尺寸不一致（按 lastDimReloadKey 去重）
        if (minimapState != null &&
            minimapState.panoW > 0 &&
            minimapState.panoH > 0 &&
            isDimensionMismatch(minimapState.panoW, minimapState.panoH)
        ) {
            val dimKey = buildDimReloadKey(currentIslandId, minimapState)
            if (dimKey != lastDimReloadKey) {
                lastDimReloadKey = dimKey
                return PanoReloadDecision(
                    targetIslandId = currentIslandId,
                    reason = PanoReloadReason.DIMENSION_MISMATCH,
                    dimReloadKey = dimKey,
                )
            }
        }

        return null
    }

    internal fun isDimensionMismatch(reportedW: Int, reportedH: Int): Boolean {
        if (reportedW <= 0 || reportedH <= 0) return false
        if (loadedBitmapW <= 0 || loadedBitmapH <= 0) return true
        if (loadedSourceW > 0 && loadedSourceH > 0) {
            return loadedSourceW != reportedW || loadedSourceH != reportedH
        }
        val sample = IslandMapRepository.computeInSampleSize(reportedW, reportedH, maxSidePx)
        if (sample == 1) {
            return loadedBitmapW != reportedW || loadedBitmapH != reportedH
        }
        val expectedW = reportedW / sample
        val expectedH = reportedH / sample
        return abs(loadedBitmapW - expectedW) > 1 || abs(loadedBitmapH - expectedH) > 1
    }

    companion object {
        const val PHASE_READY = "ready"

        private fun buildDimReloadKey(islandId: String, state: MinimapStateSnapshot): String =
            "$islandId:${state.panoW}x${state.panoH}:${state.panoUpdatedAt}"
    }
}
