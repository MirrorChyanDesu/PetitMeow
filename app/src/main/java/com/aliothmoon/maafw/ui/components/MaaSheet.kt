package com.aliothmoon.maafw.ui.components

import androidx.compose.animation.core.Animatable
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.ArrowBack
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaMotion
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.theme.OpaqueTheme
import com.aliothmoon.maafw.theme.isPureBlackSurface

private const val SheetScrimAlpha = 0.42f
private val SheetHandleWidth = 36.dp
private val SheetHandleHeight = 4.dp

/**
 * 统一的 modal sheet 脚手架：固定 3/4 高度、跳过半展开、禁手势拖拽，
 * 关闭走遮罩点击 / 返回键 / 标题栏按钮；旗舰风格下顶部呈现居中装饰指示胶囊
 *
 * 不用 M3 ModalBottomSheet：它另开窗口 + 不可调的 leisurely 入场弹簧，观感偏慢。
 * 这里自己挂 Dialog（Compose 已把窗口背景设透明，不双遮罩），入场用 [MaaMotion.drawerEnter]（220ms EaseDrawer），
 * 进度只驱动 drawBehind / graphicsLayer（延迟读），整段动画不触发重组；
 * 关闭整棵被调用方的 if() 摘掉，瞬时消失
 *
 * content 收到的 Modifier 已带高度/水平边距/顶部间距/导航栏与输入法 inset
 */
@Composable
fun MaaModalSheet(
    onDismiss: () -> Unit,
    content: @Composable (Modifier) -> Unit,
) {
    val screenHeightPx = LocalWindowInfo.current.containerSize.height.toFloat()
    val sheetHeightPx = screenHeightPx * MaaDesignTokens.Sheet.heightFraction
    val context = LocalContext.current
    val reduceMotion = remember(context) { isReduceMotionEnabled(context) }

    val progress = remember { Animatable(if (reduceMotion) 1f else 0f) }
    LaunchedEffect(reduceMotion) {
        if (reduceMotion) {
            progress.snapTo(1f)
        } else {
            progress.animateTo(1f, MaaMotion.drawerEnter())
        }
    }

    OpaqueTheme {
        val style = MaaTheme.style
        val scheme = MaterialTheme.colorScheme
        val isPureBlack = scheme.isPureBlackSurface()
        val sheetBorder = when {
            isPureBlack -> BorderStroke(MaaDesignTokens.Separator.thickness, scheme.outline.copy(alpha = 0.7f))
            !style.useTonalElevationOnly && style.showSheetHandle -> BorderStroke(
                width = style.cardBorderWidth.coerceAtLeast(MaaDesignTokens.Separator.thickness),
                color = scheme.outline.copy(alpha = style.cardBorderAlpha.coerceAtMost(0.6f)),
            )
            else -> null
        }
        Dialog(
            onDismissRequest = onDismiss,
            properties = DialogProperties(usePlatformDefaultWidth = false, decorFitsSystemWindows = false),
        ) {
            Box(Modifier.fillMaxSize()) {
                // 遮罩：alpha 读在 drawBehind，只重绘不重组；点空白处关
                Box(
                    Modifier
                        .fillMaxSize()
                        .drawBehind { drawRect(Color.Black, alpha = SheetScrimAlpha * progress.value) }
                        .pointerInput(Unit) { detectTapGestures(onTap = { onDismiss() }) },
                )
                // 抽屉：translationY 读在 graphicsLayer，只重铺层不重组
                // 顶角走风格 large（DEFAULT/Semi 12 / Linear 14 / Apple 24 / Material 28）
                val topRadius = style.radii.large
                Surface(
                    modifier = Modifier
                        .align(Alignment.BottomCenter)
                        .fillMaxWidth()
                        .fillMaxHeight(MaaDesignTokens.Sheet.heightFraction)
                        .graphicsLayer { translationY = (1f - progress.value) * sheetHeightPx },
                    shape = RoundedCornerShape(topStart = topRadius, topEnd = topRadius),
                    color = if (isPureBlack) scheme.surfaceContainer else scheme.surfaceContainerLow,
                    border = sheetBorder,
                ) {
                    val baseContentModifier = Modifier
                        // 另开的窗口，主窗口根部那层空白失焦的命中树够不到这里
                        .clearFocusOnBlankTap()
                        .padding(horizontal = MaaDesignTokens.Spacing.lg)
                        .navigationBarsPadding()
                        .imePadding()
                    if (style.showSheetHandle) {
                        Column(
                            modifier = Modifier.fillMaxSize(),
                            horizontalAlignment = Alignment.CenterHorizontally,
                        ) {
                            Box(
                                modifier = Modifier
                                    .padding(top = 10.dp, bottom = MaaDesignTokens.Spacing.xs)
                                    .width(SheetHandleWidth)
                                    .height(SheetHandleHeight)
                                    .clip(CircleShape)
                                    .background(scheme.onSurfaceVariant.copy(alpha = 0.28f)),
                            )
                            content(
                                Modifier
                                    .weight(1f)
                                    .fillMaxWidth()
                                    .then(baseContentModifier),
                            )
                        }
                    } else {
                        content(
                            Modifier
                                .fillMaxSize()
                                .then(baseContentModifier)
                                .padding(top = MaaDesignTokens.Spacing.sm),
                        )
                    }
                }
            }
        }
    }
}

/** 无拖拽把手 sheet 的统一标题栏：可选返回键 + 标题 + 关闭钮（M3 默认 ≥48dp 触控） */
@Composable
fun MaaSheetHeader(
    title: String,
    onClose: () -> Unit,
    onBack: (() -> Unit)? = null,
) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (onBack != null) {
            IconButton(onClick = onBack) {
                Icon(Icons.AutoMirrored.Outlined.ArrowBack, contentDescription = stringResource(R.string.common_back))
            }
        }
        Text(
            text = title,
            style = MaterialTheme.typography.titleLarge,
            modifier = Modifier.weight(1f),
        )
        IconButton(onClick = onClose) {
            Icon(Icons.Outlined.Close, contentDescription = stringResource(R.string.common_close))
        }
    }
}
