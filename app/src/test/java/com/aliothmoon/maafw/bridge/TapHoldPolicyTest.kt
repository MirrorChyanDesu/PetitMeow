package com.aliothmoon.maafw.bridge

import org.junit.Assert.assertEquals
import org.junit.Test

class TapHoldPolicyTest {

    @Test
    fun `unknown fps does not pad`() {
        assertEquals(0L, TapHoldPolicy.minHoldMs(-1f))
        assertEquals(0L, TapHoldPolicy.minHoldMs(0f))
        assertEquals(0L, TapHoldPolicy.minHoldMs(Float.NaN))
    }

    @Test
    fun `30 fps and above does not pad`() {
        assertEquals(0L, TapHoldPolicy.minHoldMs(30f))
        assertEquals(0L, TapHoldPolicy.minHoldMs(60f))
        assertEquals(0L, TapHoldPolicy.padMs(56, 30f))
    }

    /** 回归：实机 11~14 FPS 下 ~50ms 的点击偶发被吞 */
    @Test
    fun `low fps spans two frames`() {
        assertEquals(182L, TapHoldPolicy.minHoldMs(11f))
        assertEquals(143L, TapHoldPolicy.minHoldMs(14f))
    }

    @Test
    fun `very low fps stays under the long press threshold`() {
        assertEquals(TapHoldPolicy.CAP_MS, TapHoldPolicy.minHoldMs(3f))
    }

    @Test
    fun `pad only covers what is still missing`() {
        assertEquals(182L - 56L, TapHoldPolicy.padMs(56, 11f))
        assertEquals(0L, TapHoldPolicy.padMs(400, 11f))
    }

    /** 锁 30 FPS 正常抖动到 28~29 FPS 及 >= 18 FPS 不应拉长 45ms 红线温和点按 */
    @Test
    fun `18 fps threshold and 30 fps jitter do not pad`() {
        assertEquals(18f, TapHoldPolicy.PAD_BELOW_FPS, 0f)
        assertEquals(0L, TapHoldPolicy.minHoldMs(18f))
        assertEquals(0L, TapHoldPolicy.minHoldMs(25f))
        assertEquals(0L, TapHoldPolicy.minHoldMs(28f))
        assertEquals(0L, TapHoldPolicy.minHoldMs(29f))
        assertEquals(0L, TapHoldPolicy.padMs(45, 28f))
        assertEquals(0L, TapHoldPolicy.padMs(45, 29f))
    }

    @Test
    fun `below 18 fps threshold pads across two frames`() {
        assertEquals(118L, TapHoldPolicy.minHoldMs(17f))
        assertEquals(118L - 45L, TapHoldPolicy.padMs(45, 17f))
    }
}
