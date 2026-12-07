package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.di.AppCoroutineScope
import org.koin.android.ext.koin.androidContext
import org.koin.core.qualifier.named
import org.koin.dsl.module

/**
 * 协议无关公共能力内核独立 Koin DI 模块（零 `mcp/` / `ai/` 依赖）。
 *
 * 供 `@builder-wiring` 在 `MaaFwApp.kt` 注册，向 `mcpModule` 与 `aiModule` 暴露
 * `CapabilityRegistry`、`CapabilityContext`、`RedeemCodeStore` 及各公共 Store。
 *
 * 注意：默认 [CapabilityContext] 仅放行 [PermissionTier.READ_ONLY]；`mcp/` 与 `ai/`
 * 各自通过 Kotlin 接口委托覆写 `isPermissionAllowed(tier)` 隔离权限策略。
 */
val capabilityModule = module {
    single {
        CapabilityFactory.create(
            context = androidContext(),
            projectRepository = get(),
            configurationStore = get(),
            runnerPort = get(),
            runLauncher = get(),
            runLogRecorder = get(),
            sessionLogStore = get(),
            servicePort = get(),
            remoteAccessPort = get(),
            appSettings = get(),
            piInstaller = get(),
            textRenderer = get(),
            appScope = get(named<AppCoroutineScope>()),
        )
    }
    single { get<CapabilityBundle>().registry }
    single<CapabilityContext> { get<CapabilityBundle>().createContext(setOf(PermissionTier.READ_ONLY)) }
    single { get<CapabilityBundle>().backupManager }
    single { get<CapabilityBundle>().anchorStore }
    single { get<CapabilityBundle>().redeemCodeStore }
    single { get<CapabilityBundle>().pageLoopStore }
    single { get<CapabilityBundle>().sessionOverrideStore }
    single { get<CapabilityBundle>().probeBridge }
    single { get<CapabilityBundle>().ocrEngine }
}
