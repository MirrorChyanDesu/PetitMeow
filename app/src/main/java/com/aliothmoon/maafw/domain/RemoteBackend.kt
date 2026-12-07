package com.aliothmoon.maafw.domain

import androidx.annotation.StringRes
import com.aliothmoon.maafw.R

enum class RemoteBackend(val display: String) {
    SHIZUKU(display = "Shizuku"),
    ROOT(display = "Root"),
    ACCESSIBILITY(display = "Accessibility"),
}

val RemoteBackend.isPrivileged: Boolean
    get() = this != RemoteBackend.ACCESSIBILITY

@get:StringRes
val RemoteBackend.labelRes: Int
    get() = when (this) {
        RemoteBackend.SHIZUKU -> R.string.backend_shizuku
        RemoteBackend.ROOT -> R.string.backend_root
        RemoteBackend.ACCESSIBILITY -> R.string.backend_accessibility
    }
