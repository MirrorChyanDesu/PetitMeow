package com.aliothmoon.maafw.settings

import com.aliothmoon.maafw.update.UpdateSource
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Test

class AppSettingsDefaultsTest {

    @Test
    fun `app settings defaults to github update source with auto updates disabled`() {
        val defaults = AppSettings()
        assertEquals("GITHUB", defaults.updateSource)
        assertEquals("false", defaults.autoCheckUpdate)
        assertEquals("false", defaults.autoDownloadUpdate)
        assertEquals("false", defaults.telemetryEnabled)
    }

    @Test
    fun `update panel defaults to github with mirrorchyan disabled and auto updates off`() {
        val panel = UpdatePanelState()
        assertEquals(UpdateSource.GITHUB, panel.updateSource)
        assertFalse(panel.mirrorchyanAvailable)
        assertFalse(panel.autoCheckUpdate)
        assertFalse(panel.autoDownloadUpdate)
    }

    @Test
    fun `parseUpdateSource keeps known values and falls back unknown values to github`() {
        assertEquals(UpdateSource.GITHUB, AppSettingsManager.parseUpdateSource("GITHUB"))
        assertEquals(UpdateSource.MIRRORCHYAN, AppSettingsManager.parseUpdateSource("MIRRORCHYAN"))
        assertEquals(UpdateSource.GITHUB, AppSettingsManager.parseUpdateSource(""))
        assertEquals(UpdateSource.GITHUB, AppSettingsManager.parseUpdateSource("LEGACY_UNKNOWN"))
    }
}
