package com.aliothmoon.maafw.ai

import android.graphics.Bitmap
import io.mockk.mockk
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.time.LocalDate
import java.util.concurrent.atomic.AtomicInteger

class AiVlmFallbackAdvisorTest {

    private fun createEnv(
        vlmEnabled: Boolean = true,
        policy: VlmActionPolicy = VlmActionPolicy.ADVISE_ONLY,
        visionModel: String = "gpt-4o-mini",
        dailyLimit: Int = 50,
    ): Pair<AiSettingsStore, DailyQuotaTracker> {
        val prefs = InMemorySharedPreferences()
        val store = AiSettingsStore(prefs, JvmAesGcmSecretCipher()).apply {
            acceptConsentAndEnable()
            setVlmFallbackEnabled(vlmEnabled)
            setVlmPolicy(policy)
            setVisionModel(visionModel)
            setDailyCallLimit(dailyLimit)
            saveApiKey("sk-test-fake-vlm-secret-112233")
        }
        val quota = DailyQuotaTracker(prefs) { LocalDate.of(2026, 12, 7) }
        return store to quota
    }

    private fun vlmJson(json: String): AiClientResult<AiChatResponse> = AiClientResult.Success(
        AiChatResponse(
            content = json,
            toolCalls = emptyList(),
            finishReason = "stop",
            model = "gpt-4o-mini",
            usage = null,
            latencyMs = 120L,
        ),
    )

    @Test
    fun `disabled by default when vlmFallbackEnabled is false`() = runTest {
        val (store, quota) = createEnv(vlmEnabled = false)
        val transport = FakeAiChatTransport()
        val maskCalls = AtomicInteger(0)
        val tapCalls = AtomicInteger(0)
        val advisor = AiVlmFallbackAdvisor(
            settingsStore = store,
            quotaTracker = quota,
            client = transport,
            uidMasker = { bmp -> maskCalls.incrementAndGet(); bmp },
            jpegEncoder = { _, _ -> byteArrayOf(1, 2, 3) },
        )

        val decision = advisor.advise(
            bitmap = mockk(relaxed = true),
            tapExecutor = { _, _ -> tapCalls.incrementAndGet(); Result.success(Unit) },
        )
        assertEquals(VlmDecision.Disabled(VlmSkipReason.SUBSWITCH_OFF), decision)
        assertEquals(0, maskCalls.get())
        assertEquals(0, tapCalls.get())
        assertTrue(transport.recordedRequests.isEmpty())
    }

    @Test
    fun `enforces minimum 15s cooldown and masks UID before encoding`() = runTest {
        val (store, quota) = createEnv(policy = VlmActionPolicy.ADVISE_ONLY)
        val transport = FakeAiChatTransport(
            vlmJson("""{"summary":"Notice modal","action":"advise_only","is_captcha":false,"is_safe_dismiss":false}"""),
            vlmJson("""{"summary":"Notice modal 2","action":"advise_only","is_captcha":false,"is_safe_dismiss":false}"""),
        )
        var nowMs = 100_000L
        val originalBmp = mockk<Bitmap>(relaxed = true)
        val maskedBmp = mockk<Bitmap>(relaxed = true)
        val encodedBmps = mutableListOf<Bitmap>()

        // 刻意传入小于 15s 的 cooldownMs=1000，验证硬钳制为 >= 15_000ms
        val advisor = AiVlmFallbackAdvisor(
            settingsStore = store,
            quotaTracker = quota,
            client = transport,
            cooldownMs = 1_000L,
            clockMs = { nowMs },
            uidMasker = { bmp ->
                assertEquals(originalBmp, bmp)
                maskedBmp
            },
            jpegEncoder = { bmp, _ ->
                encodedBmps.add(bmp)
                byteArrayOf(0xFF.toByte(), 0xD8.toByte(), 0x01)
            },
        )

        val first = advisor.advise(originalBmp)
        assertTrue(first is VlmDecision.AdviseOnly)
        assertEquals(listOf(maskedBmp), encodedBmps)

        // 14.999s 内被冷却拦截
        nowMs += 14_999L
        val throttled = advisor.advise(originalBmp)
        assertEquals(VlmDecision.CooldownActive(1L), throttled)
        assertEquals(1, transport.recordedRequests.size)

        // 达到 15.000s 后放行
        nowMs += 1L
        val second = advisor.advise(originalBmp)
        assertTrue(second is VlmDecision.AdviseOnly)
        assertEquals(2, transport.recordedRequests.size)
    }

    @Test
    fun `ADVISE_ONLY never calls tapExecutor even for benign safe_close response`() = runTest {
        val (store, quota) = createEnv(policy = VlmActionPolicy.ADVISE_ONLY)
        val transport = FakeAiChatTransport(
            vlmJson(
                """{"summary":"Daily announcement","screen_label":"notice","target_label":"close X","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"is_payment":false,"is_logout":false,"is_consumption":false,"x":1205,"y":58}""",
            ),
        )
        val tapCalls = AtomicInteger(0)
        val advisor = AiVlmFallbackAdvisor(
            settingsStore = store,
            quotaTracker = quota,
            client = transport,
            uidMasker = { it },
            jpegEncoder = { _, _ -> byteArrayOf(1, 2, 3) },
        )

        val decision = advisor.advise(
            bitmap = mockk(relaxed = true),
            tapExecutor = { _, _ -> tapCalls.incrementAndGet(); Result.success(Unit) },
        )
        assertTrue(decision is VlmDecision.AdviseOnly)
        assertEquals(0, tapCalls.get())
    }

    @Test
    fun `blocks CAPTCHA by flag or English or Chinese keywords in both policies`() = runTest {
        val payloads = listOf(
            """{"summary":"Popup","action":"safe_close","is_captcha":true,"is_safe_dismiss":true,"x":600,"y":400}""",
            """{"summary":"Please complete reCAPTCHA challenge","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"x":600,"y":400}""",
            """{"summary":"hCaptcha widget visible","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"x":600,"y":400}""",
            """{"summary":"Cloudflare Turnstile check","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"x":600,"y":400}""",
            """{"summary":"Verify you are human","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"x":600,"y":400}""",
            """{"summary":"\u8bf7\u5b8c\u6210\u9a8c\u8bc1\u7801","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"x":600,"y":400}""",
            """{"summary":"\u4eba\u673a\u6821\u9a8c\u5f39\u7a97","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"x":600,"y":400}""",
            """{"summary":"\u62d6\u52a8\u6ed1\u5757\u7ee7\u7eed","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"x":600,"y":400}""",
            "Plain text response mentioning \u6ed1\u5757 verification.",
        )

        for (policy in VlmActionPolicy.entries) {
            val (store, quota) = createEnv(policy = policy)
            val tapCalls = AtomicInteger(0)
            for (payload in payloads) {
                val advisor = AiVlmFallbackAdvisor(
                    settingsStore = store,
                    quotaTracker = quota,
                    client = FakeAiChatTransport(vlmJson(payload)),
                    uidMasker = { it },
                    jpegEncoder = { _, _ -> byteArrayOf(1) },
                )
                val decision = advisor.advise(
                    bitmap = mockk(relaxed = true),
                    tapExecutor = { _, _ -> tapCalls.incrementAndGet(); Result.success(Unit) },
                )
                assertTrue(
                    "Expected BlockedCaptcha for policy=$policy payload=$payload, got $decision",
                    decision is VlmDecision.BlockedCaptcha,
                )
            }
            assertEquals(0, tapCalls.get())
        }
    }

    @Test
    fun `SAFE_DISMISS blocks payment logout consumption out-of-bounds and approves benign close`() = runTest {
        val (store, quota) = createEnv(policy = VlmActionPolicy.SAFE_DISMISS)
        val tapCoords = mutableListOf<Pair<Int, Int>>()

        val blockedCases = listOf(
            UnsafeActionCategory.PAYMENT to
                """{"summary":"Store purchase prompt","action":"safe_close","is_safe_dismiss":true,"x":640,"y":360}""",
            UnsafeActionCategory.PAYMENT to
                """{"summary":"\u6708\u5361\u4ed8\u8d39\u5f39\u7a97","action":"safe_close","is_safe_dismiss":true,"x":640,"y":360}""",
            UnsafeActionCategory.PAYMENT to
                """{"summary":"Modal","action":"safe_close","is_safe_dismiss":true,"is_payment":true,"x":640,"y":360}""",
            UnsafeActionCategory.LOGOUT to
                """{"summary":"\u786e\u8ba4\u767b\u51fa\u8d26\u53f7","action":"safe_close","is_safe_dismiss":true,"x":640,"y":360}""",
            UnsafeActionCategory.LOGOUT to
                """{"summary":"Confirm sign out","action":"safe_close","is_safe_dismiss":true,"x":640,"y":360}""",
            UnsafeActionCategory.CONSUMPTION to
                """{"summary":"\u6d88\u8017 160 \u94bb\u77f3","action":"safe_close","is_safe_dismiss":true,"x":640,"y":360}""",
            UnsafeActionCategory.UNSAFE_FLAG to
                """{"summary":"Daily notice","action":"safe_close","is_safe_dismiss":false,"x":1200,"y":60}""",
            UnsafeActionCategory.OUT_OF_BOUNDS to
                """{"summary":"Daily notice","action":"safe_close","is_safe_dismiss":true,"x":1280,"y":60}""",
            UnsafeActionCategory.OUT_OF_BOUNDS to
                """{"summary":"Daily notice","action":"safe_close","is_safe_dismiss":true,"x":100,"y":-1}""",
            UnsafeActionCategory.UNKNOWN_ACTION to
                """{"summary":"Daily notice","action":"advise_only","is_safe_dismiss":true,"x":1200,"y":60}""",
        )

        for ((expectedCategory, payload) in blockedCases) {
            val advisor = AiVlmFallbackAdvisor(
                settingsStore = store,
                quotaTracker = quota,
                client = FakeAiChatTransport(vlmJson(payload)),
                uidMasker = { it },
                jpegEncoder = { _, _ -> byteArrayOf(1) },
            )
            val decision = advisor.advise(
                bitmap = mockk(relaxed = true),
                tapExecutor = { x, y -> tapCoords.add(x to y); Result.success(Unit) },
            )
            assertTrue("Expected BlockedUnsafeAction for $payload, got $decision", decision is VlmDecision.BlockedUnsafeAction)
            assertEquals(expectedCategory, (decision as VlmDecision.BlockedUnsafeAction).category)
        }
        assertTrue("No blocked case may trigger tapExecutor", tapCoords.isEmpty())

        // 合法安全关闭弹窗（同时验证 `"captcha": false` 键名不触发误杀）
        val safeAdvisor = AiVlmFallbackAdvisor(
            settingsStore = store,
            quotaTracker = quota,
            client = FakeAiChatTransport(
                vlmJson(
                    """{"captcha":false,"is_captcha":false,"summary":"Daily announcement modal","target_label":"top-right X","action":"safe_close","is_safe_dismiss":true,"is_payment":false,"is_logout":false,"is_consumption":false,"x":1212,"y":64}""",
                ),
            ),
            uidMasker = { it },
            jpegEncoder = { _, _ -> byteArrayOf(1) },
        )
        val approved = safeAdvisor.advise(
            bitmap = mockk(relaxed = true),
            tapExecutor = { x, y -> tapCoords.add(x to y); Result.success(Unit) },
        )
        assertTrue(approved is VlmDecision.SafeDismissApproved)
        val ok = approved as VlmDecision.SafeDismissApproved
        assertEquals(1212, ok.x)
        assertEquals(64, ok.y)
        assertTrue(ok.executed)
        assertEquals(listOf(1212 to 64), tapCoords)
    }

    @Test
    fun `blocks when daily quota already exhausted`() = runTest {
        val (store, quota) = createEnv(dailyLimit = 1)
        assertTrue(quota.tryAcquire(1) is QuotaAcquireResult.Allowed)

        val transport = FakeAiChatTransport()
        val advisor = AiVlmFallbackAdvisor(
            settingsStore = store,
            quotaTracker = quota,
            client = transport,
            uidMasker = { it },
            jpegEncoder = { _, _ -> byteArrayOf(1) },
        )
        val decision = advisor.advise(mockk(relaxed = true))
        assertEquals(VlmDecision.QuotaExceeded(1, 1), decision)
        assertFalse(transport.recordedRequests.isNotEmpty())
    }

    @Test
    fun `SAFE_DISMISS rethrows CancellationException from tapExecutor`() = runTest {
        val (store, quota) = createEnv(policy = VlmActionPolicy.SAFE_DISMISS)
        val advisor = AiVlmFallbackAdvisor(
            settingsStore = store,
            quotaTracker = quota,
            client = FakeAiChatTransport(
                vlmJson(
                    """{"summary":"Daily notice","action":"safe_close","is_captcha":false,"is_safe_dismiss":true,"x":1200,"y":60}""",
                ),
            ),
            uidMasker = { it },
            jpegEncoder = { _, _ -> byteArrayOf(1) },
        )
        var cancelled = false
        try {
            advisor.advise(
                bitmap = mockk(relaxed = true),
                tapExecutor = { _, _ -> throw CancellationException("tap cancelled") },
            )
        } catch (_: CancellationException) {
            cancelled = true
        }
        assertTrue("Expected CancellationException to propagate", cancelled)
    }
}
