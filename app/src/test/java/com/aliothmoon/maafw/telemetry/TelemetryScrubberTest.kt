package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.domain.SECRET_MASK
import io.sentry.Attachment
import io.sentry.Breadcrumb
import io.sentry.Hint
import io.sentry.SentryEvent
import io.sentry.SentryLogEvent
import io.sentry.SentryLogEventAttributeValue
import io.sentry.SentryLogLevel
import io.sentry.protocol.Message
import io.sentry.protocol.Request
import io.sentry.protocol.SentryException
import io.sentry.protocol.SentryId
import io.sentry.protocol.SentryStackFrame
import io.sentry.protocol.SentryStackTrace
import io.sentry.protocol.User
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class TelemetryScrubberTest {

    @Test
    fun `scrubs UID variants without breaking uuid or guid`() {
        val raw = "UID: 10023456, UID：98765432, UID 11223344, UID55667788, uid=42, \"uid\": \"998877\", 用户ID：777888, uuid=123456"
        val out = TelemetryScrubber.scrubText(raw)

        listOf("10023456", "98765432", "11223344", "55667788", "42", "998877", "777888").forEach { leaked ->
            assertFalse("UID leaked: $leaked in $out", out.contains(leaked))
        }
        assertTrue(out.contains("uuid=123456"))
        assertTrue(out.contains(TelemetryScrubber.REDACTED_UID))
        // 幂等性
        assertEquals(out, TelemetryScrubber.scrubText(out))
    }

    @Test
    fun `scrubs character nicknames in zh and en formats`() {
        val raw = "nickname=StarryCat, 角色昵称：星布小喵, 角色名: MeowHero, \"player_name\": \"SecretNick\""
        val out = TelemetryScrubber.scrubText(raw)

        listOf("StarryCat", "星布小喵", "MeowHero", "SecretNick").forEach { leaked ->
            assertFalse("Nickname leaked: $leaked in $out", out.contains(leaked))
        }
        assertTrue(out.contains(TelemetryScrubber.REDACTED_NAME))
        assertEquals(out, TelemetryScrubber.scrubText(out))
    }

    @Test
    fun `scrubs redeem codes by prefix and label`() {
        val raw = "try XBGD2026GIFT and MWDX_FREE-99, 兑换码：ABC123XYZ, 礼包码: GIFT_007, redeem_code=CUSTOM88"
        val out = TelemetryScrubber.scrubText(raw)

        listOf("XBGD2026GIFT", "MWDX_FREE-99", "ABC123XYZ", "GIFT_007", "CUSTOM88").forEach { leaked ->
            assertFalse("Redeem code leaked: $leaked in $out", out.contains(leaked))
        }
        assertTrue(out.contains(TelemetryScrubber.REDACTED_CODE))
        assertEquals(out, TelemetryScrubber.scrubText(out))
    }

    @Test
    fun `scrubs cdk tokens passwords authorization smtp secrets emails and url creds`() {
        val raw = listOf(
            "cdk=MC-SECRET-CDK-999",
            "token=tok_live_abc123456",
            "password=\"MyP@ss!23\"",
            "Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.payload.sig",
            "smtp_password=mailSecret42",
            "smtp_user=player.one@example.com",
            "notify to alice_99@foxmail.com",
            "https://alice:hunter2@smtp.example.com/send",
            "https://f918cc826e6f0f7b75e2506cf5c30427@o4512555836047360.ingest.us.sentry.io/4512555853873152",
            "密码：superSecretZh",
        ).joinToString(" | ")

        val out = TelemetryScrubber.scrubText(raw)

        listOf(
            "MC-SECRET-CDK-999",
            "tok_live_abc123456",
            "MyP@ss!23",
            "eyJhbGciOiJIUzI1NiJ9",
            "mailSecret42",
            "player.one@example.com",
            "alice_99@foxmail.com",
            "hunter2",
            "f918cc826e6f0f7b75e2506cf5c30427",
            "superSecretZh",
        ).forEach { leaked ->
            assertFalse("Secret leaked: $leaked in $out", out.contains(leaked))
        }
        assertTrue(out.contains("Authorization: Bearer ${TelemetryScrubber.REDACTED_SECRET}"))
        assertTrue(out.contains(TelemetryScrubber.REDACTED_EMAIL))
        assertTrue(out.contains(TelemetryScrubber.REDACTED_CRED))
        assertEquals(out, TelemetryScrubber.scrubText(out))
    }

    @Test
    fun `scrubs unlock pins without corrupting unrelated words`() {
        val raw = "pin: 1234, pin：0099, pin=246810, unlock_pin=\"1357\", pin 987654, spin 123456"
        val out = TelemetryScrubber.scrubText(raw)

        listOf("1234,", "0099", "246810", "1357", "987654").forEach { leaked ->
            assertFalse("PIN leaked: $leaked in $out", out.contains(leaked))
        }
        assertTrue(out.contains("spin 123456"))
        assertTrue(out.contains(TelemetryScrubber.REDACTED_PIN))
        assertEquals(out, TelemetryScrubber.scrubText(out))
    }

    @Test
    fun `scrubs Android and Windows local absolute paths`() {
        val raw = listOf(
            "/data/user/0/io.github.huanxin886.petitmeow/files/pi/overrides/default.json",
            "/sdcard/Pictures/secret_shot.png",
            "/storage/emulated/0/Download/my_backup.zip",
            """C:\Users\alice\Documents\token.txt""",
            """D:\Work\PetitMeow\agent\src\tasks.cpp""",
        ).joinToString(" ; ")

        val out = TelemetryScrubber.scrubText(raw)

        listOf(
            "io.github.huanxin886.petitmeow",
            "secret_shot.png",
            "my_backup.zip",
            "alice",
            "tasks.cpp",
        ).forEach { leaked ->
            assertFalse("Path leaked: $leaked in $out", out.contains(leaked))
        }
        assertTrue(out.contains(TelemetryScrubber.REDACTED_PATH))
    }

    @Test
    fun `scrubs dynamic PI secrets via SecretRedaction`() {
        val raw = "override applied value=CustomPassPhrase987"
        val out = TelemetryScrubber.scrubText(raw, listOf("CustomPassPhrase987"))

        assertFalse(out.contains("CustomPassPhrase987"))
        assertTrue(out.contains(SECRET_MASK))
    }

    @Test
    fun `scrubEvent clears user PII, scrubs nested fields, and preserves hashed user id and safe ids`() {
        val event = SentryEvent().apply {
            serverName = "my-phone-hostname"
            message = Message().apply { formatted = "Failed for UID: 12345678 at /sdcard/DCIM/a.png code XBGD999" }
            user = User().apply {
                id = "hashed_anon_id_abc"
                email = "me@example.com"
                username = "realUser"
                ipAddress = "192.168.1.10"
                @Suppress("DEPRECATION")
                name = "Alice"
                data = mutableMapOf("raw" to "secret")
            }
            setTag("run.id", "run-2026-01")
            setTag("nickname", "MySecretRole")
            setExtra("log", "smtp_password=p@ss123 pin=4321")
            setExtra("task.id", 99L)
            contexts["custom"] = mapOf(
                "role_name" to "HiddenHero",
                "detail" to "file C:\\Users\\bob\\x.log for bob@example.com",
            )
            exceptions = listOf(
                SentryException().apply {
                    value = "IO error at /data/local/tmp/foo.bin with token=secret_tok_999"
                    stacktrace = SentryStackTrace(
                        listOf(
                            SentryStackFrame().apply {
                                absPath = "/data/app/pkg/base.apk"
                                filename = "Foo.kt"
                                vars = mapOf("password" to "topsecret", "count" to 3)
                            },
                        ),
                    )
                },
            )
            request = Request().apply {
                url = "https://user:pw@example.com/api"
                cookies = "sid=secretcookie"
                headers = mapOf("Authorization" to "Bearer secret_jwt_token_1234", "Accept" to "application/json")
            }
            addBreadcrumb(
                Breadcrumb().apply {
                    message = "entered 兑换码：MWDX888"
                    setData("uid", "88776655")
                    setData("run_id", "run-2026-01")
                },
            )
        }

        TelemetryScrubber.scrubEvent(event, listOf("ExtraDynSecret"))

        assertNull(event.serverName)
        assertEquals("hashed_anon_id_abc", event.user?.id)
        assertNull(event.user?.email)
        assertNull(event.user?.username)
        assertNull(event.user?.ipAddress)
        @Suppress("DEPRECATION")
        assertNull(event.user?.name)
        assertNull(event.user?.data)

        val msg = event.message?.formatted.orEmpty()
        assertFalse(msg.contains("12345678"))
        assertFalse(msg.contains("/sdcard/DCIM/a.png"))
        assertFalse(msg.contains("XBGD999"))

        assertEquals("run-2026-01", event.getTag("run.id"))
        assertEquals(TelemetryScrubber.REDACTED_NAME, event.getTag("nickname"))
        assertEquals(99L, event.getExtra("task.id"))
        val logExtra = event.getExtra("log") as String
        assertFalse(logExtra.contains("p@ss123"))
        assertFalse(logExtra.contains("4321"))

        @Suppress("UNCHECKED_CAST")
        val customCtx = event.contexts["custom"] as Map<String, Any>
        assertEquals(TelemetryScrubber.REDACTED_NAME, customCtx["role_name"])
        assertFalse((customCtx["detail"] as String).contains("bob"))

        val ex = event.exceptions!!.single()
        assertFalse(ex.value!!.contains("/data/local/tmp/foo.bin"))
        assertFalse(ex.value!!.contains("secret_tok_999"))
        val frame = ex.stacktrace!!.frames!!.single()
        assertEquals(TelemetryScrubber.REDACTED_PATH, frame.absPath)
        assertEquals(TelemetryScrubber.REDACTED_SECRET, frame.vars!!["password"])
        assertEquals(3, frame.vars!!["count"])

        assertNull(event.request?.cookies)
        assertFalse(event.request?.url.orEmpty().contains("pw"))
        assertEquals(TelemetryScrubber.REDACTED_SECRET, event.request?.headers?.get("Authorization"))
        assertEquals("application/json", event.request?.headers?.get("Accept"))

        val crumb = event.breadcrumbs!!.single()
        assertFalse(crumb.message!!.contains("MWDX888"))
        assertEquals(TelemetryScrubber.REDACTED_UID, crumb.data["uid"])
        assertEquals("run-2026-01", crumb.data["run_id"])
    }

    @Test
    fun `scrubLogEvent and stripAttachments protect log attributes and enforce zero attachments`() {
        val logEvent = SentryLogEvent(
            SentryId(),
            1_000.0,
            "UID: 55443322 failed with cdk=CDK_ABC123 at /storage/emulated/0/a.log",
            SentryLogLevel.ERROR,
        ).apply {
            setAttribute("nickname", SentryLogEventAttributeValue("string", "PlayerX"))
            setAttribute("diagnostic.source", SentryLogEventAttributeValue("string", "/data/log/maafw.log"))
            setAttribute("run.id", SentryLogEventAttributeValue("string", "run-1"))
        }

        TelemetryScrubber.scrubLogEvent(logEvent)

        assertFalse(logEvent.body.contains("55443322"))
        assertFalse(logEvent.body.contains("CDK_ABC123"))
        assertFalse(logEvent.body.contains("/storage/emulated/0/a.log"))
        assertEquals(TelemetryScrubber.REDACTED_NAME, logEvent.attributes?.get("nickname")?.value)
        assertEquals(TelemetryScrubber.REDACTED_PATH, logEvent.attributes?.get("diagnostic.source")?.value)
        assertEquals("run-1", logEvent.attributes?.get("run.id")?.value)

        val hint = Hint().apply {
            screenshot = Attachment(byteArrayOf(1, 2, 3), "shot.png", "image/png")
            viewHierarchy = Attachment(byteArrayOf(4, 5), "vh.json", "application/json")
            addAttachment(Attachment(byteArrayOf(6, 7), "extra.zip", "application/zip"))
        }
        TelemetryScrubber.stripAttachments(hint)
        assertNull(hint.screenshot)
        assertNull(hint.viewHierarchy)
        assertTrue(hint.attachments.isEmpty())
    }
}
