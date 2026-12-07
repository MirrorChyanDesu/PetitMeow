package com.aliothmoon.maafw.runner

import android.content.Context
import android.os.Build
import android.view.WindowInsets
import android.view.WindowManager
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.RunMode
import java.io.File

/**
 * PetitMeow 共享接口契约（v0.1）：
 * - 启动 `libpetit_agent.so` 时注入的 5 个 `PETIT_*` 环境变量（Shizuku / Root / Accessibility 全生效）
 * - `overrides/` 三层资源包追加规则
 * - 前台模式物理像素 `DisplayCutout` + 手势条安全区读取
 */
object PetitAgentEnv {

    const val KEY_BACKEND_MODE = "PETIT_BACKEND_MODE"
    const val KEY_DISPLAY_MODE = "PETIT_DISPLAY_MODE"
    const val KEY_SAFE_INSETS = "PETIT_SAFE_INSETS"
    const val KEY_OVERRIDES_DIR = "PETIT_OVERRIDES_DIR"
    const val KEY_THERMAL_STATE_FILE = "PETIT_THERMAL_STATE_FILE"

    const val OVERRIDES_DIR_NAME = "overrides"
    const val RUNTIME_DIR_NAME = "runtime"
    const val THERMAL_STATE_FILE_NAME = "thermal_state.json"

    data class SafeInsets(
        val left: Int = 0,
        val top: Int = 0,
        val right: Int = 0,
        val bottom: Int = 0,
    ) {
        fun format(): String = "$left,$top,$right,$bottom"

        companion object {
            val ZERO = SafeInsets(0, 0, 0, 0)
        }
    }

    fun backendModeValue(backend: RemoteBackend): String = when (backend) {
        RemoteBackend.SHIZUKU -> "shizuku"
        RemoteBackend.ROOT -> "root"
        RemoteBackend.ACCESSIBILITY -> "accessibility"
    }

    fun displayModeValue(runMode: RunMode, backend: RemoteBackend): String =
        if (backend == RemoteBackend.ACCESSIBILITY || runMode == RunMode.FOREGROUND) {
            "foreground"
        } else {
            "virtual"
        }

    fun overridesDir(piRoot: File): File = File(piRoot, OVERRIDES_DIR_NAME)

    fun thermalStateFile(piRoot: File): File = File(File(piRoot, RUNTIME_DIR_NAME), THERMAL_STATE_FILE_NAME)

    /** 构造 5 个 PetitMeow 共享环境变量 */
    fun build(
        backend: RemoteBackend,
        runMode: RunMode,
        piRoot: File,
        foregroundSafeInsets: SafeInsets,
    ): Map<String, String> {
        val effectiveDisplay = displayModeValue(runMode, backend)
        val insets = if (effectiveDisplay == "virtual") SafeInsets.ZERO else foregroundSafeInsets
        return mapOf(
            KEY_BACKEND_MODE to backendModeValue(backend),
            KEY_DISPLAY_MODE to effectiveDisplay,
            KEY_SAFE_INSETS to insets.format(),
            KEY_OVERRIDES_DIR to overridesDir(piRoot).absolutePath,
            KEY_THERMAL_STATE_FILE to thermalStateFile(piRoot).absolutePath,
        )
    }

    /**
     * 读取前台主屏安全区物理像素（DisplayCutout + 导航/系统手势条取每边最大值）。
     * API 30+ 直接从 WindowManager.currentWindowMetrics 读取；API 28-29 回退 0,0,0,0。
     */
    fun readForegroundSafeInsets(context: Context): SafeInsets {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
            return SafeInsets.ZERO
        }
        return runCatching {
            val wm = context.getSystemService(Context.WINDOW_SERVICE) as WindowManager
            val windowInsets = wm.currentWindowMetrics.windowInsets
            val mask = WindowInsets.Type.displayCutout() or
                WindowInsets.Type.navigationBars() or
                WindowInsets.Type.systemGestures()
            val combined = windowInsets.getInsetsIgnoringVisibility(mask)
            val cutout = windowInsets.displayCutout
            val left = maxOf(combined.left, cutout?.safeInsetLeft ?: 0).coerceAtLeast(0)
            val top = maxOf(combined.top, cutout?.safeInsetTop ?: 0).coerceAtLeast(0)
            val right = maxOf(combined.right, cutout?.safeInsetRight ?: 0).coerceAtLeast(0)
            val bottom = maxOf(combined.bottom, cutout?.safeInsetBottom ?: 0).coerceAtLeast(0)
            SafeInsets(left, top, right, bottom)
        }.getOrDefault(SafeInsets.ZERO)
    }

    /**
     * 解析资源包加载列表：若 `<piRoot>/overrides/resource` 或 `<piRoot>/overrides` 包含有效子目录，
     * 追加为最后一层（MaaFramework 后加载层覆盖先加载层），并避免重复追加。
     */
    fun appendOverridesLayer(piRoot: File, existingPaths: List<String>): List<String> {
        val candidate = findEffectiveOverridesResourceDir(piRoot) ?: return existingPaths
        val abs = candidate.absolutePath
        val canon = runCatching { candidate.canonicalPath }.getOrDefault(abs)
        val alreadyPresent = existingPaths.any { path ->
            path == abs || runCatching { File(path).canonicalPath }.getOrDefault(path) == canon
        }
        return if (alreadyPresent) existingPaths else existingPaths + abs
    }

    fun findEffectiveOverridesResourceDir(piRoot: File): File? {
        val overrides = overridesDir(piRoot)
        if (!overrides.isDirectory) return null
        val nestedResource = File(overrides, "resource")
        if (hasMaaBundleContent(nestedResource)) {
            return nestedResource
        }
        if (hasMaaBundleContent(overrides)) {
            return overrides
        }
        return null
    }

    private fun hasMaaBundleContent(dir: File): Boolean {
        if (!dir.isDirectory) return false
        val knownSubdirs = listOf("pipeline", "image", "model")
        if (knownSubdirs.any { sub ->
                val subDir = File(dir, sub)
                subDir.isDirectory && subDir.walkTopDown().any { it.isFile }
            }
        ) {
            return true
        }
        return File(dir, "default_pipeline.json").isFile
    }
}
