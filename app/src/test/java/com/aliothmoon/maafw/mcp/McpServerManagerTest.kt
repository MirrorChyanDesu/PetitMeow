package com.aliothmoon.maafw.mcp

import android.content.SharedPreferences
import com.aliothmoon.maafw.capability.CapabilityContext
import com.aliothmoon.maafw.capability.CapabilityRegistry
import io.mockk.mockk
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.net.InetAddress
import java.net.ServerSocket

/** [McpServerManager] 生命周期、FGS 拒绝降级与急停 JVM 单测。 */
class McpServerManagerTest {

    @Test
    fun degradesGracefullyWhenForegroundServiceDeniedAndStopsOnEmergencyStop() = runBlocking {
        val freePort = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1")).use { it.localPort }
        val prefs = SimplePrefs()
        val store = McpSettingsStore(prefs)
        store.setPort(freePort)

        var startFgsCalls = 0
        var stopFgsCalls = 0
        val deniedBridge = object : McpForegroundBridge {
            override fun startForeground(): Boolean {
                startFgsCalls++
                return false
            }

            override fun stopForeground() {
                stopFgsCalls++
            }
        }

        val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        val manager = McpServerManager(
            settingsStore = store,
            registry = CapabilityRegistry(emptyList(), emptyList()),
            capabilityContext = mockk<CapabilityContext>(relaxed = true),
            appScope = scope,
            appVersion = "1.0.0-test",
            foregroundBridge = deniedBridge,
            lanAddressProvider = { listOf("192.168.10.8") },
            logInfo = {},
            logWarn = { _, _ -> },
        )
        try {
            store.setEnabled(true)
            manager.syncNow()

            val runningState = manager.runtimeState.value
            assertTrue(runningState.running)
            assertEquals(freePort, runningState.port)
            assertTrue(runningState.fgsDegraded)
            assertFalse(runningState.fgsActive)
            assertEquals(1, startFgsCalls)
            assertEquals(listOf("192.168.10.8"), runningState.lanAddresses)

            // 急停必须同步关闭持久化 enabled 并停止监听端口与 FGS
            manager.emergencyStop()
            assertFalse(store.current().enabled)
            assertFalse(manager.runtimeState.value.running)
            assertFalse(manager.runtimeState.value.fgsDegraded)
            assertTrue(stopFgsCalls >= 1)
        } finally {
            manager.shutdown()
            scope.cancel()
        }
    }

    private class SimplePrefs : SharedPreferences {
        private val map = linkedMapOf<String, Any?>()
        override fun getAll(): MutableMap<String, *> = map.toMutableMap()
        override fun getString(key: String?, defValue: String?): String? = (map[key] as? String) ?: defValue
        @Suppress("UNCHECKED_CAST")
        override fun getStringSet(key: String?, defValues: MutableSet<String>?): MutableSet<String>? =
            (map[key] as? Set<String>)?.toMutableSet() ?: defValues
        override fun getInt(key: String?, defValue: Int): Int = (map[key] as? Int) ?: defValue
        override fun getLong(key: String?, defValue: Long): Long = (map[key] as? Long) ?: defValue
        override fun getFloat(key: String?, defValue: Float): Float = (map[key] as? Float) ?: defValue
        override fun getBoolean(key: String?, defValue: Boolean): Boolean = (map[key] as? Boolean) ?: defValue
        override fun contains(key: String?): Boolean = map.containsKey(key)
        override fun edit(): SharedPreferences.Editor = object : SharedPreferences.Editor {
            private val pending = linkedMapOf<String, Any?>()
            override fun putString(key: String?, value: String?) = apply { if (key != null) pending[key] = value }
            override fun putStringSet(key: String?, values: MutableSet<String>?) = apply { if (key != null) pending[key] = values?.toSet() }
            override fun putInt(key: String?, value: Int) = apply { if (key != null) pending[key] = value }
            override fun putLong(key: String?, value: Long) = apply { if (key != null) pending[key] = value }
            override fun putFloat(key: String?, value: Float) = apply { if (key != null) pending[key] = value }
            override fun putBoolean(key: String?, value: Boolean) = apply { if (key != null) pending[key] = value }
            override fun remove(key: String?) = apply { if (key != null) pending.remove(key) }
            override fun clear() = apply { pending.clear() }
            override fun commit(): Boolean { apply(); return true }
            override fun apply() { map.putAll(pending) }
        }
        override fun registerOnSharedPreferenceChangeListener(listener: SharedPreferences.OnSharedPreferenceChangeListener?) = Unit
        override fun unregisterOnSharedPreferenceChangeListener(listener: SharedPreferences.OnSharedPreferenceChangeListener?) = Unit
    }
}
