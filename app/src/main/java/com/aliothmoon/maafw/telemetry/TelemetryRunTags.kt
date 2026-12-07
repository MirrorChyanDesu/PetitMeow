package com.aliothmoon.maafw.telemetry

import android.content.Context
import android.content.pm.PackageManager
import com.aliothmoon.maafw.domain.RunMode
import com.aliothmoon.maafw.runner.ResolutionPreset

/** 每轮开跑时刷新的运行环境标签（不含个人隐私或本地路径） */
internal object TelemetryRunTags {

    fun collect(
        context: Context,
        runMode: RunMode,
        preset: ResolutionPreset,
        targetPackage: String?,
    ): Map<String, String> = buildMap {
        put("run_mode", runMode.name.lowercase())
        if (runMode == RunMode.BACKGROUND) put("resolution", preset.id)
        targetPackage?.let { put("target.version", targetVersion(context, it)) }
    }

    private fun targetVersion(context: Context, packageName: String): String = try {
        context.packageManager.getPackageInfo(packageName, 0).versionName ?: UNKNOWN
    } catch (_: PackageManager.NameNotFoundException) {
        "not_installed"
    }

    private const val UNKNOWN = "unknown"
}
