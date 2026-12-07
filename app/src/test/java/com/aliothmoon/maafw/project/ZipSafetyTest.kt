package com.aliothmoon.maafw.project

import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class ZipSafetyTest {

    @get:Rule
    val temp = TemporaryFolder()

    private fun buildZip(entries: Map<String, ByteArray>): ByteArray {
        val bos = ByteArrayOutputStream()
        ZipOutputStream(bos).use { zos ->
            entries.forEach { (name, bytes) ->
                zos.putNextEntry(ZipEntry(name))
                zos.write(bytes)
                zos.closeEntry()
            }
        }
        return bos.toByteArray()
    }

    @Test
    fun `拒绝所有典型zip-slip与非法路径条目`() {
        val badNames = listOf(
            "../evil.txt",
            "a/../../evil.txt",
            "..\\evil.txt",
            "/etc/passwd",
            "\\Windows\\win.ini",
            "C:/evil.txt",
            "D:\\evil.txt",
            "foo\u0000bar.txt",
            "",
            "/",
        )
        for (bad in badNames) {
            assertThrows("Expected rejection for: $bad", UnsafeZipEntryException::class.java) {
                ZipSafety.sanitizeEntryName(bad)
            }
        }
    }

    @Test
    fun `extractSafely拒绝带路径穿越的压缩包且不写到目标目录外`() {
        val parent = temp.newFolder("sandbox")
        val dest = File(parent, "dest")
        val malicious = buildZip(mapOf("../escaped.txt" to "boom".toByteArray()))

        assertThrows(UnsafeZipEntryException::class.java) {
            ZipSafety.extractSafely(ByteArrayInputStream(malicious), dest)
        }
        assertTrue(!File(parent, "escaped.txt").exists())
    }

    @Test
    fun `extractSafely强制执行条目数与总解压字节上限`() {
        val dest = temp.newFolder("limits")
        val many = buildZip(mapOf("a.txt" to "1".toByteArray(), "b.txt" to "2".toByteArray(), "c.txt" to "3".toByteArray()))
        assertThrows(UnsafeZipEntryException::class.java) {
            ZipSafety.extractSafely(ByteArrayInputStream(many), dest, maxEntries = 2)
        }

        val large = buildZip(mapOf("big.bin" to ByteArray(2048)))
        assertThrows(UnsafeZipEntryException::class.java) {
            ZipSafety.extractSafely(ByteArrayInputStream(large), dest, maxTotalBytes = 1024L)
        }
    }

    @Test
    fun `zipDirectory与extractSafely正常往返保留相对结构`() {
        val src = temp.newFolder("src")
        File(src, "profiles").mkdirs()
        File(src, "profiles/1280x720.json").writeText("""{"schema_version":1}""")
        File(src, "images/fishing").mkdirs()
        File(src, "images/fishing/bite.png").writeBytes(byteArrayOf(1, 2, 3, 4))

        val bos = ByteArrayOutputStream()
        val packed = ZipSafety.zipDirectory(src, bos)
        assertEquals(2, packed)

        val out = temp.newFolder("out")
        val extracted = ZipSafety.extractSafely(ByteArrayInputStream(bos.toByteArray()), out)
        assertEquals(setOf("profiles/1280x720.json", "images/fishing/bite.png"), extracted.toSet())
        assertEquals("""{"schema_version":1}""", File(out, "profiles/1280x720.json").readText())
    }
}
