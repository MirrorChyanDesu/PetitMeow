package com.aliothmoon.maafw.mcp

import com.aliothmoon.maafw.BuildConfig
import com.aliothmoon.maafw.di.AppCoroutineScope
import org.koin.android.ext.koin.androidContext
import org.koin.core.qualifier.named
import org.koin.dsl.module

/**
 * 外部 MCP 控制桥独立 Koin 模块（与内置 BYOK AI 助手严格零耦合）。
 *
 * 供 `@builder-wiring` 在 `MaaFwApp.kt` 注册，并在 `postCreate` 调用 `koin.get<McpServerManager>().setup()`。
 */
val mcpModule = module {
    single { McpSettingsStore(androidContext()) }
    single<McpForegroundBridge> { AndroidMcpForegroundBridge(androidContext()) }
    single {
        McpServerManager(
            settingsStore = get(),
            registry = get(),
            capabilityContext = get(),
            appScope = get(named<AppCoroutineScope>()),
            appVersion = BuildConfig.VERSION_NAME,
            foregroundBridge = get(),
        )
    }
}
