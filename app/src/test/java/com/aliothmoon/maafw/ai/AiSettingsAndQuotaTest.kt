package com.aliothmoon.maafw.ai

import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.time.LocalDate

class AiSettingsAndQuotaTest {

    @Test
    fun `validateBaseUrl allows https and explicit loopback http with trailing slash normalization`() {
        val validCases = listOf(
            "https://api.openai.com/v1" to "https://api.openai.com/v1",
            "https://api.openai.com/v1///" to "https://api.openai.com/v1",
            "HTTPS://Proxy.Example.COM:8443/openai/v1/" to "https://proxy.example.com:8443/openai/v1",
            "http://127.0.0.1:11434/v1/" to "http://127.0.0.1:11434/v1",
            "http://localhost:8080/v1" to "http://localhost:8080/v1",
            "http://[::1]:8000/v1/" to "http://[::1]:8000/v1",
        )
        for ((input, expected) in validCases) {
            val res = validateBaseUrl(input)
            assertEquals("Expected valid for $input", BaseUrlValidationResult.Valid(expected), res)
        }
    }

    @Test
    fun `validateBaseUrl rejects remote plaintext http and userinfo and malformed urls`() {
        val remoteHttp = listOf(
            "http://api.openai.com/v1",
            "http://192.168.1.50:8080/v1",
            "http://10.0.0.2/v1",
            "http://127.0.0.2:8080/v1",
            "http://0.0.0.0:8080/v1",
            "http://localhost.evil.com/v1",
        )
        remoteHttp.forEach { url ->
            assertEquals(
                "Expected INSECURE_REMOTE_HTTP for $url",
                BaseUrlValidationResult.Invalid(BaseUrlInvalidReason.INSECURE_REMOTE_HTTP),
                validateBaseUrl(url),
            )
        }

        val withUserinfo = listOf(
            "https://user:pass@api.openai.com/v1",
            "https://token@api.openai.com/v1",
            "http://user@127.0.0.1:8080/v1",
            "https://api.openai.com@evil.example/v1",
        )
        withUserinfo.forEach { url ->
            assertEquals(
                "Expected USERINFO_FORBIDDEN for $url",
                BaseUrlValidationResult.Invalid(BaseUrlInvalidReason.USERINFO_FORBIDDEN),
                validateBaseUrl(url),
            )
        }

        assertEquals(
            BaseUrlValidationResult.Invalid(BaseUrlInvalidReason.BLANK),
            validateBaseUrl("   "),
        )
        assertEquals(
            BaseUrlValidationResult.Invalid(BaseUrlInvalidReason.UNSUPPORTED_SCHEME),
            validateBaseUrl("ftp://api.openai.com/v1"),
        )
        assertEquals(
            BaseUrlValidationResult.Invalid(BaseUrlInvalidReason.QUERY_OR_FRAGMENT_FORBIDDEN),
            validateBaseUrl("https://api.openai.com/v1?api_key=abc"),
        )
        assertEquals(
            BaseUrlValidationResult.Invalid(BaseUrlInvalidReason.QUERY_OR_FRAGMENT_FORBIDDEN),
            validateBaseUrl("https://api.openai.com/v1#frag"),
        )
        assertEquals(
            BaseUrlValidationResult.Invalid(BaseUrlInvalidReason.MALFORMED),
            validateBaseUrl("https://api.openai.com/v1\nX-Injected: 1"),
        )
    }

    @Test
    fun `settingsStore enforces consent gate defaults clamps and sealed api key`() {
        val prefs = InMemorySharedPreferences()
        val cipher = JvmAesGcmSecretCipher()
        val store = AiSettingsStore(prefs, cipher)

        val initial = store.current()
        assertFalse(initial.enabled)
        assertFalse(initial.consentAccepted)
        assertFalse(initial.isMasterActive)
        assertEquals("https://api.openai.com/v1", initial.baseUrl)
        assertFalse(initial.hasApiKey)
        assertEquals(60, initial.timeoutSeconds)
        assertEquals(100, initial.dailyCallLimit)
        assertTrue(initial.chatAssistantEnabled)
        assertTrue(initial.logDiagnosisEnabled)
        assertTrue(initial.redeemExtractorEnabled)
        assertFalse(initial.vlmFallbackEnabled)
        assertEquals(VlmActionPolicy.ADVISE_ONLY, initial.vlmPolicy)

        // 未同意前拒绝开启总开关
        assertFalse(store.setEnabled(true))
        assertFalse(store.current().isMasterActive)

        // 同意并开启
        store.acceptConsentAndEnable()
        assertTrue(store.current().consentAccepted)
        assertTrue(store.current().enabled)
        assertTrue(store.current().isMasterActive)

        // 加密保存 API Key：prefs 中绝不出现明文，AiSettings.toString 也不含明文
        val secretKey = "sk-test-fake-byok-key-9876543210"
        store.saveApiKey("  $secretKey  ")
        assertTrue(store.current().hasApiKey)
        val rawStored = prefs.rawValue("api_key_sealed") as String
        assertTrue(rawStored.startsWith("v1:"))
        assertNotEquals(secretKey, rawStored)
        assertFalse(rawStored.contains(secretKey))
        assertFalse(store.current().toString().contains(secretKey))
        assertEquals(secretKey, store.readApiKey())

        // 两次加密同一密钥因随机 IV 产生不同密文
        store.saveApiKey(secretKey)
        val rawStoredSecond = prefs.rawValue("api_key_sealed") as String
        assertNotEquals(rawStored, rawStoredSecond)

        // 解密异常时优雅返回 null 且不抛未捕获异常
        cipher.failDecrypt = true
        assertNull(store.readApiKey())
        cipher.failDecrypt = false

        // 清除密钥
        store.clearApiKey()
        assertFalse(store.current().hasApiKey)
        assertNull(store.readApiKey())

        // 超时与每日上限钳制
        store.setTimeoutSeconds(1)
        assertEquals(10, store.current().timeoutSeconds)
        store.setTimeoutSeconds(999)
        assertEquals(180, store.current().timeoutSeconds)

        store.setDailyCallLimit(0)
        assertEquals(1, store.current().dailyCallLimit)
        store.setDailyCallLimit(9999)
        assertEquals(1000, store.current().dailyCallLimit)

        // 非法 URL 不覆盖已有配置
        assertTrue(store.updateBaseUrl("https://my-proxy.example/v1") is BaseUrlValidationResult.Valid)
        assertTrue(store.updateBaseUrl("http://remote-plain.example/v1") is BaseUrlValidationResult.Invalid)
        assertEquals("https://my-proxy.example/v1", store.current().baseUrl)

        // 撤回同意同时关闭总开关
        store.revokeConsentAndDisable()
        assertFalse(store.current().consentAccepted)
        assertFalse(store.current().enabled)
    }

    @Test
    fun `secretScrubber redacts api key bearer uid email pin and paths`() {
        val fakeKey = "my-custom-provider-secret-424242"
        val raw = "Failed calling with $fakeKey, sk-fakeOpenAiToken1234567890, " +
            "Authorization: Bearer abcdefgh12345678, UID: 100234567, " +
            "email test@example.com, pin=123456, path /data/user/0/pkg/file.txt"
        val scrubbed = AiSecretScrubber.scrub(raw, fakeKey)
        assertFalse(scrubbed.contains(fakeKey))
        assertFalse(scrubbed.contains("sk-fakeOpenAiToken1234567890"))
        assertFalse(scrubbed.contains("abcdefgh12345678"))
        assertFalse(scrubbed.contains("100234567"))
        assertFalse(scrubbed.contains("test@example.com"))
        assertFalse(scrubbed.contains("123456"))
        assertFalse(scrubbed.contains("/data/user/0/pkg/file.txt"))
        assertTrue(scrubbed.contains(TelemetryScrubber.REDACTED_UID))
        assertTrue(scrubbed.contains(TelemetryScrubber.REDACTED_EMAIL))
        assertTrue(scrubbed.contains(TelemetryScrubber.REDACTED_PATH))
    }

    @Test
    fun `dailyQuotaTracker blocks at limit and resets on next UTC day`() {
        val prefs = InMemorySharedPreferences()
        var currentDay = LocalDate.of(2026, 12, 7)
        val tracker = DailyQuotaTracker(prefs) { currentDay }

        assertEquals(0, tracker.currentUsed())
        assertEquals(2, tracker.remaining(2))

        val r1 = tracker.tryAcquire(2)
        assertEquals(QuotaAcquireResult.Allowed(1, 2, "2026-12-07"), r1)
        val r2 = tracker.tryAcquire(2)
        assertEquals(QuotaAcquireResult.Allowed(2, 2, "2026-12-07"), r2)
        val r3 = tracker.tryAcquire(2)
        assertEquals(QuotaAcquireResult.Rejected(2, 2, "2026-12-07"), r3)
        assertEquals(0, tracker.remaining(2))
        assertEquals(2, tracker.currentUsed())

        // 跨日后自动归零
        currentDay = currentDay.plusDays(1)
        assertEquals(0, tracker.currentUsed())
        assertEquals(2, tracker.remaining(2))
        val r4 = tracker.tryAcquire(2)
        assertEquals(QuotaAcquireResult.Allowed(1, 2, "2026-12-08"), r4)
    }
}
