package com.aliothmoon.maafw.di

import android.content.Intent
import com.aliothmoon.maafw.MainActivity
import com.aliothmoon.maafw.overlay.FloatingMinimapController
import com.aliothmoon.maafw.overlay.OverlayController
import com.aliothmoon.maafw.overlay.OverlayViewModelOwner
import com.aliothmoon.maafw.overlay.border.BorderOverlayManager
import com.aliothmoon.maafw.overlay.screensaver.ScreenSaverOverlayManager
import kotlinx.coroutines.channels.BufferOverflow
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.asSharedFlow
import org.koin.android.ext.koin.androidContext
import org.koin.dsl.module
import timber.log.Timber

/** 悬浮小地图「展开全屏编辑器」的跨窗口事件通道，供 DI 单例与 AppRoot 解耦通信 */
class FloatingMinimapNavigator {
    private val _expandRequests = MutableSharedFlow<String?>(
        extraBufferCapacity = 1,
        onBufferOverflow = BufferOverflow.DROP_OLDEST,
    )
    val expandRequests: SharedFlow<String?> = _expandRequests.asSharedFlow()

    fun requestExpand(islandId: String?) {
        _expandRequests.tryEmit(islandId)
    }
}

val overlayModule = module {
    single { BorderOverlayManager(androidContext()) }
    single { OverlayViewModelOwner() }
    single { FloatingMinimapNavigator() }
    single {
        OverlayController(
            context = androidContext() as android.app.Application,
            runnerPort = get(),
            appSettings = get(),
            borderOverlayManager = get(),
            viewModelOwner = get(),
            sessionViewModel = get(),
            servicePort = get(),
        )
    }

    single {
        val app = androidContext() as android.app.Application
        val navigator = get<FloatingMinimapNavigator>()
        FloatingMinimapController(
            context = app,
            repository = get(),
            appSettings = get(),
            onExpandFullScreen = { islandId ->
                val intent = Intent(app, MainActivity::class.java).apply {
                    flags = Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT
                }
                runCatching { app.startActivity(intent) }
                    .onFailure { Timber.w(it, "Failed to bring MainActivity to front for map editor") }
                navigator.requestExpand(islandId)
            },
        )
    }

    single {
        ScreenSaverOverlayManager(
            context = androidContext(),
            focusDispatcher = get(),
            appSettings = get(),
        )
    }
}
