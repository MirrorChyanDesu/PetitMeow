package com.aliothmoon.maafw.service

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.double
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.long
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class ThermalGuardTest {

    @get:Rule
    val temp = TemporaryFolder()

    @Test
    fun `默认阈值与降温回滞状态机按预期迁移`() {
        var now = 1_733_480_000_000L
        val machine = ThermalStateMachine(clockMs = { now })

        // 正常温度
        val s1 = machine.evaluate(36.5f)
        assertEquals(ThermalLevel.NORMAL, s1.level)
        assertEquals(1.0, s1.fpsScale, 0.001)

        // 刚低于降频阈值保持 normal
        assertEquals(ThermalLevel.NORMAL, machine.evaluate(43.9f).level)

        // 达到 44.0°C 进入 throttle
        now += 1000
        val s2 = machine.evaluate(44.0f)
        assertEquals(ThermalLevel.THROTTLE, s2.level)
        assertEquals(0.5, s2.fpsScale, 0.001)

        // 回滞区间 (41.5, 44.0) 保持 throttle，不震荡
        assertEquals(ThermalLevel.THROTTLE, machine.evaluate(43.5f).level)
        assertEquals(ThermalLevel.THROTTLE, machine.evaluate(41.6f).level)

        // 降至 <= 41.5°C 恢复 normal
        val s3 = machine.evaluate(41.5f)
        assertEquals(ThermalLevel.NORMAL, s3.level)
        assertEquals(1.0, s3.fpsScale, 0.001)

        // 升温到 >= 47.0°C 直接进入 pause
        val s4 = machine.evaluate(47.0f)
        assertEquals(ThermalLevel.PAUSE, s4.level)
        assertEquals(0.0, s4.fpsScale, 0.001)

        // pause 回滞：46.0 / 43.0 / 41.6 仍保持 pause，防止反复重启
        assertEquals(ThermalLevel.PAUSE, machine.evaluate(46.0f).level)
        assertEquals(ThermalLevel.PAUSE, machine.evaluate(43.0f).level)
        assertEquals(ThermalLevel.PAUSE, machine.evaluate(41.6f).level)

        // 降温至 <= 41.5°C 恢复 normal
        assertEquals(ThermalLevel.NORMAL, machine.evaluate(41.4f).level)
    }

    @Test
    fun `从throttle升温至pause后再降温恢复`() {
        val machine = ThermalStateMachine()
        assertEquals(ThermalLevel.THROTTLE, machine.evaluate(45.2f).level)
        assertEquals(ThermalLevel.PAUSE, machine.evaluate(48.1f).level)
        assertEquals(ThermalLevel.PAUSE, machine.evaluate(44.0f).level)
        assertEquals(ThermalLevel.NORMAL, machine.evaluate(41.5f).level)
    }

    @Test
    fun `快照JSON格式与原子落盘符合共享契约`() {
        val machine = ThermalStateMachine(clockMs = { 1_733_480_000_000L })
        val snap = machine.evaluate(44.3f)
        val out = File(temp.newFolder("runtime"), "thermal_state.json")
        machine.writeSnapshotAtomically(out, snap)

        assertTrue(out.isFile)
        val obj = Json.parseToJsonElement(out.readText()).jsonObject
        assertEquals("throttle", obj["level"]!!.jsonPrimitive.content)
        assertEquals(44.3, obj["temp_c"]!!.jsonPrimitive.double, 0.05)
        assertEquals(0.5, obj["fps_scale"]!!.jsonPrimitive.double, 0.001)
        assertEquals(1_733_480_000_000L, obj["updated_ms"]!!.jsonPrimitive.long)
    }

    @Test
    fun `非法倒挂阈值自动规范化保证recover小于throttle小于pause`() {
        val normalized = ThermalThresholds(throttleTempC = 50f, pauseTempC = 45f, recoverTempC = 48f).normalized()
        assertTrue(normalized.recoverTempC < normalized.throttleTempC)
        assertTrue(normalized.throttleTempC < normalized.pauseTempC)
    }
}
