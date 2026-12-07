package com.aliothmoon.maafw.ai

import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import com.aliothmoon.maafw.log.SecretRedaction
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import java.nio.charset.StandardCharsets
import java.security.KeyStore
import java.util.Base64
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/**
 * BYOK API Key 加解密抽象。
 *
 * 生产环境使用 [AndroidKeystoreSecretCipher] 绑定设备 Keystore；
 * 纯 JVM 单测可注入内存 fake 实现，避免依赖 Robolectric。
 */
interface SecretCipher {
    fun encrypt(plaintext: String): String
    fun decrypt(sealed: String): String
}

/** 密钥加解密失败异常（消息严禁包含明文或密文片段）。 */
class SecretCipherException(
    message: String,
    cause: Throwable? = null,
) : RuntimeException(message, cause)

/**
 * 基于 `AndroidKeyStore` 的 `AES/GCM/NoPadding` 密钥封装器。
 *
 * - 密钥别名固定为 `maafw.ai-byok-key`（256-bit，开启随机化加密）；
 * - 每次加密由 Keystore 自动生成 12-byte 随机 IV（不可手工传 IV，否则 API 23+ Keystore 抛异常）；
 * - 持久化格式：`v1:<base64(iv)>:<base64(ciphertext_with_128bit_tag)>`；
 * - 使用 `java.util.Base64`（minSdk=28 原生支持），避免 `android.util.Base64` 在纯 JVM 单测下返回 null。
 */
class AndroidKeystoreSecretCipher(
    private val keyAlias: String = DEFAULT_KEY_ALIAS,
) : SecretCipher {

    private val lock = Any()

    override fun encrypt(plaintext: String): String {
        if (plaintext.isEmpty()) return ""
        return synchronized(lock) {
            try {
                val key = getOrCreateKey()
                val cipher = Cipher.getInstance(TRANSFORMATION)
                // setRandomizedEncryptionRequired(true) 下必须由 Keystore 生成 IV
                cipher.init(Cipher.ENCRYPT_MODE, key)
                val iv = cipher.iv
                    ?: throw SecretCipherException("Keystore did not produce a GCM IV.")
                if (iv.size != GCM_IV_BYTES) {
                    throw SecretCipherException("Unexpected GCM IV length: ${iv.size}.")
                }
                val ciphertext = cipher.doFinal(plaintext.toByteArray(StandardCharsets.UTF_8))
                val encoder = Base64.getEncoder().withoutPadding()
                "$FORMAT_PREFIX:${encoder.encodeToString(iv)}:${encoder.encodeToString(ciphertext)}"
            } catch (e: SecretCipherException) {
                throw e
            } catch (e: Exception) {
                throw SecretCipherException("Failed to encrypt secret via AndroidKeyStore.", e)
            }
        }
    }

    override fun decrypt(sealed: String): String {
        if (sealed.isEmpty()) return ""
        val parts = sealed.split(':')
        if (parts.size != 3 || parts[0] != FORMAT_PREFIX) {
            throw SecretCipherException("Unsupported sealed secret format.")
        }
        return synchronized(lock) {
            try {
                val decoder = Base64.getDecoder()
                val iv = decoder.decode(parts[1])
                if (iv.size != GCM_IV_BYTES) {
                    throw SecretCipherException("Invalid sealed GCM IV length: ${iv.size}.")
                }
                val ciphertext = decoder.decode(parts[2])
                if (ciphertext.size < GCM_TAG_BITS / 8) {
                    throw SecretCipherException("Truncated sealed ciphertext.")
                }
                val key = loadExistingKey()
                    ?: throw SecretCipherException("Keystore key alias is missing.")
                val cipher = Cipher.getInstance(TRANSFORMATION)
                cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(GCM_TAG_BITS, iv))
                val plainBytes = cipher.doFinal(ciphertext)
                try {
                    String(plainBytes, StandardCharsets.UTF_8)
                } finally {
                    plainBytes.fill(0)
                }
            } catch (e: SecretCipherException) {
                throw e
            } catch (e: Exception) {
                throw SecretCipherException("Failed to decrypt secret via AndroidKeyStore.", e)
            }
        }
    }

    private fun loadExistingKey(): SecretKey? {
        val keyStore = KeyStore.getInstance(KEYSTORE_PROVIDER).apply { load(null) }
        return keyStore.getKey(keyAlias, null) as? SecretKey
    }

    private fun getOrCreateKey(): SecretKey {
        loadExistingKey()?.let { return it }
        val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, KEYSTORE_PROVIDER)
        val spec = KeyGenParameterSpec.Builder(
            keyAlias,
            KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT,
        )
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(KEY_SIZE_BITS)
            .setRandomizedEncryptionRequired(true)
            .build()
        generator.init(spec)
        return generator.generateKey()
    }

    companion object {
        const val DEFAULT_KEY_ALIAS = "maafw.ai-byok-key"
        const val FORMAT_PREFIX = "v1"
        const val GCM_IV_BYTES = 12
        const val GCM_TAG_BITS = 128
        private const val KEY_SIZE_BITS = 256
        private const val KEYSTORE_PROVIDER = "AndroidKeyStore"
        private const val TRANSFORMATION = "AES/GCM/NoPadding"
    }
}

/**
 * AI 模块统一脱敏出口。
 *
 * 组合复用 [TelemetryScrubber.scrubText] 与 [SecretRedaction.redact]，
 * 确保 API Key、Bearer Token、UID、昵称、路径、兑换码等绝不出现在日志、异常或 UI 错误条中。
 */
object AiSecretScrubber {

    // 兜底匹配裸露的 OpenAI/Anthropic 风格 sk-* 密钥（即使未紧跟 Authorization/api_key=）
    private val BARE_SK_KEY_RE = Regex("""(?<![A-Za-z0-9_-])sk-[A-Za-z0-9._-]{12,}""")

    /** 全量脱敏（用于日志诊断、错误消息、工具输出与审批摘要）。 */
    fun scrub(input: String, vararg dynamicSecrets: String?): String {
        if (input.isEmpty()) return input
        val secrets = dynamicSecrets
            .asSequence()
            .filterNotNull()
            .map { it.trim() }
            .filter { it.isNotEmpty() }
            .distinct()
            .toList()
        val scrubbed = TelemetryScrubber.scrubText(input, secrets)
        val redactable = if (secrets.isEmpty()) emptyList() else SecretRedaction.redactable(secrets)
        val afterDynamic = if (redactable.isEmpty()) scrubbed else SecretRedaction.redact(scrubbed, redactable)
        return BARE_SK_KEY_RE.replace(afterDynamic, TelemetryScrubber.REDACTED_SECRET)
    }

    /** 截断并脱敏异常文本，防止第三方服务端返回大段 HTML 或回显密钥。 */
    fun scrubError(
        rawMessage: String?,
        fallback: String,
        apiKey: String? = null,
        maxLength: Int = DEFAULT_ERROR_MAX_LEN,
    ): String {
        val base = rawMessage?.trim().takeUnless { it.isNullOrEmpty() } ?: fallback
        val clean = scrub(base, apiKey).replace(Regex("""\s+"""), " ").trim()
        if (clean.isEmpty()) return fallback
        return if (clean.length <= maxLength) clean else clean.take(maxLength) + "..."
    }

    private const val DEFAULT_ERROR_MAX_LEN = 360
}
