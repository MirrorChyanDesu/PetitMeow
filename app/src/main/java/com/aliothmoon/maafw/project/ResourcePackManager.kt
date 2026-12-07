package com.aliothmoon.maafw.project

import android.content.Context
import android.net.Uri
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.constant.AppPaths
import kotlinx.serialization.ExperimentalSerializationApi
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import java.io.File
import java.io.IOException
import java.io.InputStream

/**
 * 本地 `petitmeow-resource.zip` 热导入与恢复内置包管理器。
 *
 * 事务语义：
 * 1. 先经 [ZipSafety.extractSafely] 解压至独立暂存目录，杜绝 zip-slip 路径穿越与中途损坏。
 * 2. 校验 `interface.json` 存在且可解析为 JSON 对象（兼容压缩包外层包了一层单一目录的情况）。
 * 3. 仅替换 `<piRoot>` 下的非 `overrides/` 条目，失败时从备份目录回滚，**绝不触碰 `overrides/`**。
 * 4. 成功后写入 `pi.source=custom`、`pi.roots`、`pi.version`，防止下次启动被内置包静默覆盖。
 */
object ResourcePackManager {

    data class ImportResult(
        val fileCount: Int,
        val rootEntries: Set<String>,
    )

    @OptIn(ExperimentalSerializationApi::class)
    private val lenientJson = Json {
        ignoreUnknownKeys = true
        allowComments = true
        allowTrailingComma = true
    }

    fun isCustomPackInstalled(baseDir: File = AppPaths.ROOT): Boolean {
        val sourceFile = File(baseDir, PiInstaller.PI_SOURCE_NAME)
        return sourceFile.isFile && sourceFile.readText().trim() == PiInstaller.SOURCE_CUSTOM
    }

    @Throws(IOException::class)
    fun importFromUri(
        context: Context,
        uri: Uri,
        versionCode: Int,
        baseDir: File = AppPaths.ROOT,
    ): ImportResult {
        val input = context.contentResolver.openInputStream(uri)
            ?: throw IOException("Cannot open selected resource pack URI: $uri")
        return input.use { importFromStream(it, versionCode, baseDir) }
    }

    @Synchronized
    @Throws(IOException::class)
    fun importFromStream(
        input: InputStream,
        versionCode: Int,
        baseDir: File = AppPaths.ROOT,
    ): ImportResult {
        baseDir.mkdirs()
        val stamp = System.currentTimeMillis()
        val staging = File(baseDir, "pi.staging.$stamp")
        val backup = File(baseDir, "pi.backup.$stamp")
        val target = File(baseDir, AppFiles.PI_DIR)

        try {
            val extracted = ZipSafety.extractSafely(input, staging)
            if (extracted.isEmpty()) {
                throw PiUnpackException("Resource archive is empty")
            }

            val payloadRoot = resolvePayloadRoot(staging)
            validateInterfaceJson(File(payloadRoot, INTERFACE_JSON))

            // 收集待替换的非受保护根条目（忽略压缩包内可能误带的 overrides/）
            val incomingChildren = payloadRoot.listFiles()
                ?.filter { it.name !in PiInstaller.PROTECTED_ROOT_ENTRIES }
                .orEmpty()
            if (incomingChildren.isEmpty()) {
                throw PiUnpackException("Resource archive contains no installable entries")
            }

            target.mkdirs()
            backup.mkdirs()
            val movedOld = mutableListOf<String>()
            val installedNew = mutableListOf<String>()
            try {
                // Step 1: 将现有非受保护条目移入备份目录
                target.listFiles()?.forEach { existing ->
                    if (existing.name !in PiInstaller.PROTECTED_ROOT_ENTRIES) {
                        val destBackup = File(backup, existing.name)
                        moveEntry(existing, destBackup)
                        movedOld += existing.name
                    }
                }
                // Step 2: 将暂存校验通过的新条目移入目标目录
                incomingChildren.forEach { child ->
                    val dest = File(target, child.name)
                    moveEntry(child, dest)
                    installedNew += child.name
                }
            } catch (t: Throwable) {
                // 回滚：清掉已落入的新条目并恢复旧条目，全程不碰 overrides/
                installedNew.forEach { File(target, it).deleteRecursively() }
                movedOld.forEach { name ->
                    val srcBackup = File(backup, name)
                    if (srcBackup.exists()) {
                        runCatching { moveEntry(srcBackup, File(target, name)) }
                    }
                }
                throw IOException("Failed to swap resource pack: ${t.message}", t)
            }

            val noMedia = File(baseDir, ".nomedia")
            if (!noMedia.exists()) runCatching { noMedia.createNewFile() }
            val newRoots = installedNew.toCollection(linkedSetOf())
            File(baseDir, PiInstaller.PI_ROOTS_NAME).writeText(newRoots.joinToString("\n"))
            File(baseDir, PiInstaller.PI_SOURCE_NAME).writeText(PiInstaller.SOURCE_CUSTOM)
            File(baseDir, PiInstaller.PI_MARKER_NAME).writeText(versionCode.toString())

            val fileCount = target.listFiles()
                ?.filter { it.name in newRoots }
                ?.sumOf { entry ->
                    if (entry.isFile) 1 else entry.walkTopDown().count { it.isFile }
                } ?: 0
            return ImportResult(fileCount = fileCount, rootEntries = newRoots)
        } finally {
            staging.deleteRecursively()
            backup.deleteRecursively()
        }
    }

    /** 若根下直接有 interface.json 则用根；否则若仅有一个子目录且含 interface.json 则剥离外层目录 */
    private fun resolvePayloadRoot(staging: File): File {
        if (File(staging, INTERFACE_JSON).isFile) return staging
        val top = staging.listFiles().orEmpty().filterNot { it.name == "__MACOSX" }
        if (top.size == 1 && top[0].isDirectory && File(top[0], INTERFACE_JSON).isFile) {
            return top[0]
        }
        throw PiUnpackException("Resource archive is missing $INTERFACE_JSON")
    }

    private fun validateInterfaceJson(file: File) {
        if (!file.isFile) {
            throw PiUnpackException("Resource archive is missing $INTERFACE_JSON")
        }
        try {
            lenientJson.parseToJsonElement(file.readText()).jsonObject
        } catch (e: Exception) {
            throw PiUnpackException("Invalid $INTERFACE_JSON: ${e.message}")
        }
    }

    private fun moveEntry(src: File, dst: File) {
        dst.deleteRecursively()
        if (src.renameTo(dst)) return
        // 同盘偶发 renameTo 失败（如部分 Android FUSE 外部存储）时退回复制再删
        if (!src.copyRecursively(dst, overwrite = true)) {
            throw IOException("Failed to move ${src.name} to ${dst.absolutePath}")
        }
        src.deleteRecursively()
    }

    private const val INTERFACE_JSON = "interface.json"
}
