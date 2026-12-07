package com.aliothmoon.maafw.ai

import android.content.SharedPreferences
import java.nio.charset.StandardCharsets
import java.util.Base64
import java.util.concurrent.CopyOnWriteArraySet
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/** 纯 JVM 内存版 [SharedPreferences]，无需 Robolectric。 */
internal class InMemorySharedPreferences : SharedPreferences {
    private val lock = Any()
    private val data = LinkedHashMap<String, Any?>()
    private val listeners = CopyOnWriteArraySet<SharedPreferences.OnSharedPreferenceChangeListener>()

    fun rawValue(key: String): Any? = synchronized(lock) { data[key] }

    override fun getAll(): MutableMap<String, *> = synchronized(lock) { LinkedHashMap(data) }

    override fun getString(key: String?, defValue: String?): String? = synchronized(lock) {
        if (key == null || !data.containsKey(key)) defValue else data[key] as? String
    }

    @Suppress("UNCHECKED_CAST")
    override fun getStringSet(key: String?, defValues: MutableSet<String>?): MutableSet<String>? =
        synchronized(lock) {
            val stored = if (key == null) null else data[key] as? Set<String>
            stored?.toMutableSet() ?: defValues
        }

    override fun getInt(key: String?, defValue: Int): Int = synchronized(lock) {
        (if (key == null) null else data[key] as? Int) ?: defValue
    }

    override fun getLong(key: String?, defValue: Long): Long = synchronized(lock) {
        (if (key == null) null else data[key] as? Long) ?: defValue
    }

    override fun getFloat(key: String?, defValue: Float): Float = synchronized(lock) {
        (if (key == null) null else data[key] as? Float) ?: defValue
    }

    override fun getBoolean(key: String?, defValue: Boolean): Boolean = synchronized(lock) {
        (if (key == null) null else data[key] as? Boolean) ?: defValue
    }

    override fun contains(key: String?): Boolean = synchronized(lock) {
        key != null && data.containsKey(key)
    }

    override fun edit(): SharedPreferences.Editor = InMemoryEditor()

    override fun registerOnSharedPreferenceChangeListener(
        listener: SharedPreferences.OnSharedPreferenceChangeListener?,
    ) {
        if (listener != null) listeners.add(listener)
    }

    override fun unregisterOnSharedPreferenceChangeListener(
        listener: SharedPreferences.OnSharedPreferenceChangeListener?,
    ) {
        if (listener != null) listeners.remove(listener)
    }

    private inner class InMemoryEditor : SharedPreferences.Editor {
        private var clearRequested = false
        private val pending = LinkedHashMap<String, Any?>()
        private val removals = LinkedHashSet<String>()

        override fun putString(key: String?, value: String?): SharedPreferences.Editor = apply {
            if (key == null) return@apply
            if (value == null) {
                removals.add(key)
                pending.remove(key)
            } else {
                removals.remove(key)
                pending[key] = value
            }
        }

        override fun putStringSet(key: String?, values: MutableSet<String>?): SharedPreferences.Editor = apply {
            if (key == null) return@apply
            if (values == null) {
                removals.add(key)
                pending.remove(key)
            } else {
                removals.remove(key)
                pending[key] = values.toSet()
            }
        }

        override fun putInt(key: String?, value: Int): SharedPreferences.Editor = putPrimitive(key, value)
        override fun putLong(key: String?, value: Long): SharedPreferences.Editor = putPrimitive(key, value)
        override fun putFloat(key: String?, value: Float): SharedPreferences.Editor = putPrimitive(key, value)
        override fun putBoolean(key: String?, value: Boolean): SharedPreferences.Editor = putPrimitive(key, value)

        override fun remove(key: String?): SharedPreferences.Editor = apply {
            if (key != null) {
                removals.add(key)
                pending.remove(key)
            }
        }

        override fun clear(): SharedPreferences.Editor = apply {
            clearRequested = true
        }

        override fun commit(): Boolean {
            apply()
            return true
        }

        override fun apply() {
            val changed = ArrayList<String>()
            synchronized(lock) {
                if (clearRequested) {
                    changed.addAll(data.keys)
                    data.clear()
                }
                removals.forEach { k ->
                    if (data.containsKey(k)) {
                        data.remove(k)
                        changed.add(k)
                    }
                }
                pending.forEach { (k, v) ->
                    data[k] = v
                    changed.add(k)
                }
            }
            changed.forEach { k ->
                listeners.forEach { it.onSharedPreferenceChanged(this@InMemorySharedPreferences, k) }
            }
        }

        private fun putPrimitive(key: String?, value: Any): SharedPreferences.Editor = apply {
            if (key != null) {
                removals.remove(key)
                pending[key] = value
            }
        }
    }
}

/**
 * 纯 JVM AES-256-GCM 假加密器，使用与 [AndroidKeystoreSecretCipher] 相同的 `v1:<iv>:<ct>` 封装格式。
 */
internal class JvmAesGcmSecretCipher : SecretCipher {
    var failEncrypt: Boolean = false
    var failDecrypt: Boolean = false

    private val secretKey: SecretKey = KeyGenerator.getInstance("AES").apply {
        init(256)
    }.generateKey()

    override fun encrypt(plaintext: String): String {
        if (failEncrypt) throw SecretCipherException("Simulated encrypt failure.")
        if (plaintext.isEmpty()) return ""
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, secretKey)
        val iv = cipher.iv
        val ct = cipher.doFinal(plaintext.toByteArray(StandardCharsets.UTF_8))
        val enc = Base64.getEncoder().withoutPadding()
        return "${AndroidKeystoreSecretCipher.FORMAT_PREFIX}:${enc.encodeToString(iv)}:${enc.encodeToString(ct)}"
    }

    override fun decrypt(sealed: String): String {
        if (failDecrypt) throw SecretCipherException("Simulated decrypt failure.")
        if (sealed.isEmpty()) return ""
        val parts = sealed.split(':')
        if (parts.size != 3 || parts[0] != AndroidKeystoreSecretCipher.FORMAT_PREFIX) {
            throw SecretCipherException("Invalid format.")
        }
        return try {
            val dec = Base64.getDecoder()
            val iv = dec.decode(parts[1])
            val ct = dec.decode(parts[2])
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.DECRYPT_MODE, secretKey, GCMParameterSpec(128, iv))
            String(cipher.doFinal(ct), StandardCharsets.UTF_8)
        } catch (e: Exception) {
            throw SecretCipherException("Decrypt failed.", e)
        }
    }
}

/** 可按队列预设响应并记录所有请求的假传输层。 */
internal class FakeAiChatTransport(
    vararg responses: AiClientResult<AiChatResponse>,
) : AiChatTransport {
    private val queue = ArrayDeque(responses.toList())
    val recordedRequests = mutableListOf<AiChatRequest>()
    var nextTestResult: ConnectionTestResult = ConnectionTestResult(ok = true, latencyMs = 12L, model = "fake-model")

    fun enqueue(result: AiClientResult<AiChatResponse>) {
        queue.addLast(result)
    }

    override suspend fun chatCompletion(request: AiChatRequest): AiClientResult<AiChatResponse> {
        recordedRequests.add(request)
        return if (queue.isNotEmpty()) {
            queue.removeFirst()
        } else {
            AiClientResult.Failure(AiClientError.NetworkError("No fake response enqueued."))
        }
    }

    override suspend fun testConnection(): ConnectionTestResult = nextTestResult
}
