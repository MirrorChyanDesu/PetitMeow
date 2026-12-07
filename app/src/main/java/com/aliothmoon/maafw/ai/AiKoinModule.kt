package com.aliothmoon.maafw.ai

import com.aliothmoon.maafw.capability.RedeemCodeStore
import org.koin.android.ext.koin.androidContext
import org.koin.dsl.module

/**
 * 独立 BYOK AI 助手 Koin DI 模块（与 `mcp/` 零耦合）。
 *
 * 外部依赖由 `coreModule` / `runnerModule` / `capabilityModule` 提供：
 * - `OkHttpClient`、`LocalizedTextRenderer`、`RunLogRecorder`、可选 `RunSessionLogStore`；
 * - `CapabilityRegistry`、`CapabilityContext`、`RedeemCodeStore`。
 */
val aiModule = module {
    single<SecretCipher> { AndroidKeystoreSecretCipher() }
    single { AiSettingsStore(context = androidContext(), cipher = get()) }
    single { DailyQuotaTracker(context = androidContext()) }
    single {
        OpenAiCompatibleClient(
            baseHttpClient = get(),
            settingsStore = get(),
            quotaTracker = get(),
        )
    }
    single<AiChatTransport> { get<OpenAiCompatibleClient>() }
    single {
        AiChatOrchestrator(
            settingsStore = get(),
            client = get(),
            registry = get(),
            capabilityContext = get(),
        )
    }
    single {
        AiLogDiagnostics(
            settingsStore = get(),
            client = get(),
            runLogRecorder = get(),
            textRenderer = get(),
            sessionLogStore = getOrNull(),
        )
    }
    single {
        val redeemStore = get<RedeemCodeStore>()
        AiRedeemCodeExtractor(
            settingsStore = get(),
            client = get(),
            redeemCodeStore = redeemStore,
            builtinCodesProvider = redeemStore::builtinCodesUpper,
        )
    }
    single {
        AiVlmFallbackAdvisor(
            settingsStore = get(),
            quotaTracker = get(),
            client = get(),
        )
    }
}
