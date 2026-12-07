package com.aliothmoon.maafw.project

import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

/** Zip 条目路径穿越或超限异常 */
class UnsafeZipEntryException(message: String) : IOException(message)

/**
 * 纯 Kotlin 安全 Zip 读写工具：用于资源包热导入与校准包 `.zip` 导出/导入。
 *
 * 防护项：
 * - 拒绝绝对路径、Windows 盘符前缀（如 `C:`）、`..` 路径段与 NUL 字符
 * - 逐条目比对 `canonicalFile` 确认严格落在目标目录树内
 * - 限制最大条目数与解压总字节数，防 zip-bomb 撑爆存储
 */
object ZipSafety {

    const val DEFAULT_MAX_ENTRIES = 20_000
    const val DEFAULT_MAX_TOTAL_BYTES = 1024L * 1024L * 1024L // 1 GiB
    private const val BUFFER_SIZE = 64 * 1024

    private val DRIVE_PREFIX = Regex("""^[A-Za-z]:.*""")

    /** 校验并规范化 Zip 条目路径（统一 `/` 分隔符），非法则抛出 [UnsafeZipEntryException] */
    fun sanitizeEntryName(raw: String): String {
        if (raw.isEmpty() || '\u0000' in raw) {
            throw UnsafeZipEntryException("Empty or NUL zip entry name")
        }
        val unified = raw.replace('\\', '/')
        if (unified.startsWith("/") || DRIVE_PREFIX.matches(unified)) {
            throw UnsafeZipEntryException("Absolute path zip entry rejected: $raw")
        }
        val parts = unified.split('/')
        val clean = ArrayList<String>(parts.size)
        for (part in parts) {
            when {
                part.isEmpty() || part == "." -> continue
                part == ".." -> throw UnsafeZipEntryException("Path traversal zip entry rejected: $raw")
                else -> clean += part
            }
        }
        if (clean.isEmpty()) {
            throw UnsafeZipEntryException("Zip entry resolves to empty path: $raw")
        }
        return clean.joinToString("/")
    }

    /** 校验目标文件 canonical 路径严格位于 [destDir] 之内 */
    fun resolveSafeTarget(destDir: File, rawEntryName: String): File {
        val clean = sanitizeEntryName(rawEntryName)
        val destCanon = destDir.canonicalFile
        val target = File(destCanon, clean)
        val targetCanon = target.canonicalFile
        val prefix = destCanon.path.trimEnd(File.separatorChar) + File.separatorChar
        if (!targetCanon.path.startsWith(prefix)) {
            throw UnsafeZipEntryException("Zip entry escapes destination directory: $rawEntryName")
        }
        return targetCanon
    }

    /** 安全解压 [input] 到 [destDir]，返回所有写入文件的相对路径列表（`/` 分隔） */
    fun extractSafely(
        input: InputStream,
        destDir: File,
        maxEntries: Int = DEFAULT_MAX_ENTRIES,
        maxTotalBytes: Long = DEFAULT_MAX_TOTAL_BYTES,
        entryFilter: (cleanName: String) -> Boolean = { true },
    ): List<String> {
        destDir.mkdirs()
        val extracted = mutableListOf<String>()
        var entryCount = 0
        var totalBytes = 0L
        val buffer = ByteArray(BUFFER_SIZE)

        ZipInputStream(input).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                entryCount++
                if (entryCount > maxEntries) {
                    throw UnsafeZipEntryException("Zip entry count exceeds limit ($maxEntries)")
                }
                if (entry.isDirectory) {
                    // 目录条目同样校验路径合法性
                    if (entry.name.trim('/', '\\').isNotEmpty()) {
                        resolveSafeTarget(destDir, entry.name)
                    }
                    zip.closeEntry()
                    continue
                }
                val cleanName = sanitizeEntryName(entry.name)
                val outFile = resolveSafeTarget(destDir, cleanName)
                if (!entryFilter(cleanName)) {
                    zip.closeEntry()
                    continue
                }
                outFile.parentFile?.mkdirs()
                outFile.outputStream().use { out ->
                    while (true) {
                        val read = zip.read(buffer)
                        if (read <= 0) break
                        totalBytes += read
                        if (totalBytes > maxTotalBytes) {
                            throw UnsafeZipEntryException("Zip uncompressed size exceeds limit ($maxTotalBytes bytes)")
                        }
                        out.write(buffer, 0, read)
                    }
                }
                extracted += cleanName
                zip.closeEntry()
            }
        }
        return extracted
    }

    /** 将 [sourceDir] 下的普通文件按相对路径打包写入 [output]，返回打包文件数 */
    fun zipDirectory(
        sourceDir: File,
        output: OutputStream,
        fileFilter: (File) -> Boolean = { true },
    ): Int {
        if (!sourceDir.isDirectory) return 0
        val root = sourceDir.canonicalFile
        val buffer = ByteArray(BUFFER_SIZE)
        var count = 0
        ZipOutputStream(output).use { zip ->
            root.walkTopDown()
                .filter { it.isFile && fileFilter(it) }
                .sortedBy { it.relativeTo(root).invariantSeparatorsPath }
                .forEach { file ->
                    val rel = sanitizeEntryName(file.relativeTo(root).invariantSeparatorsPath)
                    zip.putNextEntry(ZipEntry(rel))
                    file.inputStream().use { input ->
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
}
