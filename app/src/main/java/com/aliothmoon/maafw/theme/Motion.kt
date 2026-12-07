package com.aliothmoon.maafw.theme

import androidx.compose.animation.core.CubicBezierEasing
import androidx.compose.animation.core.Easing
import androidx.compose.animation.core.FiniteAnimationSpec
import androidx.compose.animation.core.SpringSpec
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween

/**
 * 统一动效规范：UI 入场与状态切换一律使用减速或阻尼弹簧（禁止 ease-in 入场），
 * 退出采用短促加速曲线，保持高响应、可打断的物理手感
 */
object MaaMotion {
    const val DURATION_PRESS = 110
    const val DURATION_SHORT = 150
    const val DURATION_DRAWER = 220
    const val DURATION_MEDIUM = 300

    val EmphasizedDecelerate: Easing = CubicBezierEasing(0.05f, 0.7f, 0.1f, 1f)
    val EmphasizedAccelerate: Easing = CubicBezierEasing(0.3f, 0f, 0.8f, 0.15f)
    val EaseOutStrong: Easing = CubicBezierEasing(0.23f, 1f, 0.32f, 1f)
    val EaseDrawer: Easing = CubicBezierEasing(0.32f, 0.72f, 0f, 1f)

    fun <T> enter(duration: Int = DURATION_MEDIUM): FiniteAnimationSpec<T> =
        tween(duration, easing = EmphasizedDecelerate)

    fun <T> exit(duration: Int = DURATION_SHORT): FiniteAnimationSpec<T> =
        tween(duration, easing = EmphasizedAccelerate)

    fun <T> press(duration: Int = DURATION_PRESS): FiniteAnimationSpec<T> =
        tween(duration, easing = EaseOutStrong)

    fun <T> drawerEnter(duration: Int = DURATION_DRAWER): FiniteAnimationSpec<T> =
        tween(duration, easing = EaseDrawer)

    fun <T> styleSpring(
        tokens: MaaStyleTokens,
        visibilityThreshold: T? = null,
    ): SpringSpec<T> = spring(
        dampingRatio = tokens.springDamping,
        stiffness = tokens.springStiffness,
        visibilityThreshold = visibilityThreshold,
    )
}
