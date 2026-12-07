package com.aliothmoon.maafw.ui.components

import androidx.annotation.StringRes
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.domain.ThemeMode
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaMotion
import com.aliothmoon.maafw.theme.MaaNavBarStyle
import com.aliothmoon.maafw.theme.MaaPalette
import com.aliothmoon.maafw.theme.MaaStyleTokens
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.theme.ThemeStyle
import com.aliothmoon.maafw.theme.cardBorderOf
import com.aliothmoon.maafw.theme.cardContainerColorOf
import com.aliothmoon.maafw.theme.colorSchemeOf
import com.aliothmoon.maafw.theme.isPureBlackSurface
import com.aliothmoon.maafw.theme.paletteOf
import com.aliothmoon.maafw.theme.styleTokensOf

private val NarrowSingleColumnCutoff = 260.dp
private val WideThreeColumnCutoff = 540.dp
private val PickerGridGap = 10.dp
private val MiniPreviewHeight = 104.dp

@StringRes
fun themeStyleNameRes(style: ThemeStyle): Int = when (style) {
    ThemeStyle.DEFAULT -> R.string.ui_style_default_name
    ThemeStyle.SEMI_DESIGN -> R.string.ui_style_semi_name
    ThemeStyle.APPLE_HIG -> R.string.ui_style_apple_hig_name
    ThemeStyle.MATERIAL_EXPRESSIVE -> R.string.ui_style_material_expressive_name
    ThemeStyle.LINEAR_STUDIO -> R.string.ui_style_linear_studio_name
}

@StringRes
fun themeStyleDescRes(style: ThemeStyle): Int = when (style) {
    ThemeStyle.DEFAULT -> R.string.ui_style_default_desc
    ThemeStyle.SEMI_DESIGN -> R.string.ui_style_semi_desc
    ThemeStyle.APPLE_HIG -> R.string.ui_style_apple_hig_desc
    ThemeStyle.MATERIAL_EXPRESSIVE -> R.string.ui_style_material_expressive_desc
    ThemeStyle.LINEAR_STUDIO -> R.string.ui_style_linear_studio_desc
}

/**
 * 实时微缩线框预览的全应用 UI 风格选择器：
 * 每张卡片直接使用对应 [ThemeStyle] 真实的 [colorSchemeOf]、[paletteOf] 与 [styleTokensOf]，
 * 同步反映 Light / Dark / PureDark 与底栏形态差异，并自适应 1 / 2 / 3 列网格
 */
@Composable
fun ThemeStylePicker(
    selected: ThemeStyle,
    themeMode: ThemeMode,
    onSelect: (ThemeStyle) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    val systemDark = isSystemInDarkTheme()
    val isDark = when (themeMode) {
        ThemeMode.System -> systemDark
        ThemeMode.Light -> false
        ThemeMode.Dark, ThemeMode.PureDark -> true
    }
    val pureBlack = themeMode == ThemeMode.PureDark
    val presets = ThemeStyle.entries

    BoxWithConstraints(
        modifier = modifier
            .fillMaxWidth()
            .selectableGroup(),
    ) {
        val columns = when {
            maxWidth < NarrowSingleColumnCutoff -> 1
            maxWidth >= WideThreeColumnCutoff -> 3
            else -> 2
        }
        val rows = presets.chunked(columns)
        Column(
            modifier = Modifier.fillMaxWidth(),
            verticalArrangement = Arrangement.spacedBy(PickerGridGap),
        ) {
            rows.forEach { rowItems ->
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(IntrinsicSize.Max),
                    horizontalArrangement = Arrangement.spacedBy(PickerGridGap),
                ) {
                    rowItems.forEach { preset ->
                        ThemeStylePreviewCard(
                            preset = preset,
                            selected = preset == selected,
                            isDark = isDark,
                            pureBlack = pureBlack,
                            enabled = enabled,
                            onClick = { onSelect(preset) },
                            modifier = Modifier
                                .weight(1f)
                                .fillMaxHeight(),
                        )
                    }
                    repeat(columns - rowItems.size) {
                        Spacer(Modifier.weight(1f))
                    }
                }
            }
        }
    }
}

@Composable
private fun ThemeStylePreviewCard(
    preset: ThemeStyle,
    selected: Boolean,
    isDark: Boolean,
    pureBlack: Boolean,
    enabled: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val activeStyle = MaaTheme.style
    val hostScheme = MaterialTheme.colorScheme
    val previewTokens = remember(preset) { styleTokensOf(preset) }
    val previewScheme = remember(preset, isDark, pureBlack) {
        colorSchemeOf(preset, dark = isDark, pureBlack = pureBlack)
    }
    val previewPalette = remember(preset, isDark) { paletteOf(preset, dark = isDark) }

    // 外框圆角温和映射预设自身几何，未切换前就能直观感受到 5 套风格的张力差异
    val cardRadius = previewTokens.radii.card.coerceIn(6.dp, 18.dp)
    val cardShape = RoundedCornerShape(cardRadius)
    val innerPreviewShape = RoundedCornerShape((cardRadius - 4.dp).coerceAtLeast(3.dp))
    val interactionSource = remember { MutableInteractionSource() }

    val borderWidth by animateDpAsState(
        targetValue = if (selected) 2.dp else activeStyle.cardBorderWidth.coerceAtLeast(MaaDesignTokens.Separator.thickness),
        animationSpec = MaaMotion.styleSpring(activeStyle),
        label = "styleCardBorderWidth",
    )
    val borderColor by animateColorAsState(
        targetValue = if (selected) {
            hostScheme.primary
        } else {
            hostScheme.outline.copy(alpha = if (hostScheme.isPureBlackSurface()) 0.78f else 0.6f)
        },
        animationSpec = MaaMotion.press(MaaMotion.DURATION_SHORT),
        label = "styleCardBorderColor",
    )
    val containerColor by animateColorAsState(
        targetValue = when {
            selected -> hostScheme.primaryContainer.copy(alpha = if (isDark) 0.42f else 0.48f)
            activeStyle.useTonalElevationOnly && !hostScheme.isPureBlackSurface() -> hostScheme.surfaceContainerLow
            hostScheme.isPureBlackSurface() -> hostScheme.surfaceContainer
            else -> hostScheme.surface
        },
        animationSpec = MaaMotion.press(MaaMotion.DURATION_SHORT),
        label = "styleCardBg",
    )
    val checkScale by animateFloatAsState(
        targetValue = if (selected) 1f else 0.75f,
        animationSpec = MaaMotion.styleSpring(activeStyle),
        label = "styleCardCheckScale",
    )
    val checkAlpha by animateFloatAsState(
        targetValue = if (selected) 1f else 0f,
        animationSpec = MaaMotion.press(MaaMotion.DURATION_SHORT),
        label = "styleCardCheckAlpha",
    )

    Surface(
        shape = cardShape,
        color = containerColor,
        border = BorderStroke(borderWidth, borderColor),
        modifier = modifier
            .alpha(if (enabled) 1f else MaaDesignTokens.Alpha.disabled)
            .maaPressScale(interactionSource, enabled = enabled)
            .selectable(
                selected = selected,
                enabled = enabled,
                role = Role.RadioButton,
                interactionSource = interactionSource,
                indication = MaaPressIndication(cardShape),
                onClick = onClick,
            ),
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(MaaDesignTokens.Spacing.sm),
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(MiniPreviewHeight),
            ) {
                MiniatureStyleWireframe(
                    preset = preset,
                    scheme = previewScheme,
                    palette = previewPalette,
                    tokens = previewTokens,
                    shape = innerPreviewShape,
                    modifier = Modifier.fillMaxSize(),
                )
                if (checkAlpha > 0.01f) {
                    Box(
                        contentAlignment = Alignment.Center,
                        modifier = Modifier
                            .align(Alignment.TopEnd)
                            .padding(5.dp)
                            .size(18.dp)
                            .graphicsLayer {
                                scaleX = checkScale
                                scaleY = checkScale
                                alpha = checkAlpha
                            }
                            .clip(CircleShape)
                            .background(previewScheme.primary),
                    ) {
                        Icon(
                            imageVector = Icons.Outlined.Check,
                            contentDescription = null,
                            tint = previewScheme.onPrimary,
                            modifier = Modifier.size(11.dp),
                        )
                    }
                }
            }

            Column(
                modifier = Modifier.fillMaxWidth(),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                ) {
                    Text(
                        text = stringResource(themeStyleNameRes(preset)),
                        style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.SemiBold),
                        color = if (selected) hostScheme.onPrimaryContainer else hostScheme.onSurface,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f),
                    )
                    if (selected) {
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(previewTokens.radii.inner.coerceIn(3.dp, 99.dp)))
                                .background(hostScheme.primary)
                                .padding(horizontal = 5.dp, vertical = 1.dp),
                        ) {
                            Text(
                                text = stringResource(R.string.ui_style_active_badge),
                                style = MaterialTheme.typography.labelSmall,
                                color = hostScheme.onPrimary,
                                maxLines = 1,
                                softWrap = false,
                            )
                        }
                    } else {
                        PaletteSwatchDots(
                            primary = previewScheme.primary,
                            accent = previewScheme.tertiary,
                            surface = previewScheme.surfaceContainerHigh,
                            outline = previewScheme.outline,
                        )
                    }
                }
                Text(
                    text = stringResource(themeStyleDescRes(preset)),
                    style = MaterialTheme.typography.bodySmall,
                    color = if (selected) {
                        hostScheme.onPrimaryContainer.copy(alpha = 0.8f)
                    } else {
                        hostScheme.onSurfaceVariant
                    },
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}

@Composable
private fun PaletteSwatchDots(
    primary: Color,
    accent: Color,
    surface: Color,
    outline: Color,
) {
    Row(
        horizontalArrangement = Arrangement.spacedBy(3.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        SwatchDot(primary, outline)
        SwatchDot(accent, outline)
        SwatchDot(surface, outline)
    }
}

@Composable
private fun SwatchDot(fill: Color, outline: Color) {
    Box(
        modifier = Modifier
            .size(7.dp)
            .clip(CircleShape)
            .background(fill)
            .border(0.5.dp, outline.copy(alpha = 0.6f), CircleShape),
    )
}

/**
 * 微缩手机界面预览：真实渲染该风格的画布底色、顶栏、两张分组卡片（含圆角/描边/色阶）、
 * 主色胶囊按钮以及 4 种截然不同的底部导航栏形态
 */
@Composable
private fun MiniatureStyleWireframe(
    preset: ThemeStyle,
    scheme: ColorScheme,
    palette: MaaPalette,
    tokens: MaaStyleTokens,
    shape: RoundedCornerShape,
    modifier: Modifier = Modifier,
) {
    val miniCardRadius = (tokens.radii.card * 0.42f).coerceIn(2.dp, 10.dp)
    val miniButtonRadius = (tokens.radii.button * 0.45f).coerceIn(2.dp, 99.dp)
    val miniCardShape = RoundedCornerShape(miniCardRadius)
    val miniCardBg = cardContainerColorOf(scheme, tokens)
    val miniCardBorder = cardBorderOf(scheme, tokens)?.let { base ->
        BorderStroke(base.width.coerceAtMost(1.dp), base.brush)
    }
    val frameBorderColor = scheme.outline.copy(alpha = if (scheme.isPureBlackSurface()) 0.72f else 0.55f)

    Column(
        modifier = modifier
            .clip(shape)
            .background(scheme.background)
            .border(0.5.dp, frameBorderColor, shape),
    ) {
        // 微缩顶栏
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 8.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                Box(
                    modifier = Modifier
                        .width(26.dp)
                        .height(5.dp)
                        .clip(CircleShape)
                        .background(scheme.onBackground.copy(alpha = 0.85f)),
                )
                Box(
                    modifier = Modifier
                        .size(4.dp)
                        .clip(CircleShape)
                        .background(palette.success.content),
                )
            }
            Box(
                modifier = Modifier
                    .width(12.dp)
                    .height(4.dp)
                    .clip(CircleShape)
                    .background(scheme.onSurfaceVariant.copy(alpha = 0.35f)),
            )
        }

        // 微缩内容区：2 张分组卡
        Column(
            modifier = Modifier
                .weight(1f)
                .fillMaxWidth()
                .padding(horizontal = 7.dp),
            verticalArrangement = Arrangement.spacedBy(5.dp),
        ) {
            // 卡片 1：概览 + 语义小徽章 + 主色操作按钮
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(miniCardShape)
                    .background(miniCardBg)
                    .then(if (miniCardBorder != null) Modifier.border(miniCardBorder, miniCardShape) else Modifier)
                    .padding(horizontal = 7.dp, vertical = 6.dp),
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    Column(
                        verticalArrangement = Arrangement.spacedBy(3.dp),
                        modifier = Modifier.weight(1f),
                    ) {
                        Box(
                            modifier = Modifier
                                .fillMaxWidth(0.68f)
                                .height(4.5.dp)
                                .clip(CircleShape)
                                .background(scheme.onSurface.copy(alpha = 0.78f)),
                        )
                        Row(
                            horizontalArrangement = Arrangement.spacedBy(3.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Box(
                                modifier = Modifier
                                    .width(16.dp)
                                    .height(3.dp)
                                    .clip(CircleShape)
                                    .background(scheme.onSurfaceVariant.copy(alpha = 0.42f)),
                            )
                            Box(
                                modifier = Modifier
                                    .width(10.dp)
                                    .height(3.dp)
                                    .clip(RoundedCornerShape(2.dp))
                                    .background(
                                        if (preset == ThemeStyle.MATERIAL_EXPRESSIVE) {
                                            scheme.tertiary.copy(alpha = 0.75f)
                                        } else {
                                            palette.info.content.copy(alpha = 0.7f)
                                        },
                                    ),
                            )
                        }
                    }
                    Spacer(Modifier.width(6.dp))
                    // 主色按钮
                    Box(
                        contentAlignment = Alignment.Center,
                        modifier = Modifier
                            .width(24.dp)
                            .height(12.dp)
                            .clip(RoundedCornerShape(miniButtonRadius))
                            .background(scheme.primary),
                    ) {
                        Box(
                            modifier = Modifier
                                .width(10.dp)
                                .height(2.5.dp)
                                .clip(CircleShape)
                                .background(scheme.onPrimary.copy(alpha = 0.9f)),
                        )
                    }
                }
            }

            // 卡片 2：任务行（含 Linear 左侧强调条、勾选圆点与开关）
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(miniCardShape)
                    .background(miniCardBg)
                    .then(if (miniCardBorder != null) Modifier.border(miniCardBorder, miniCardShape) else Modifier)
                    .padding(horizontal = 6.dp, vertical = 5.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                if (preset == ThemeStyle.LINEAR_STUDIO) {
                    Box(
                        modifier = Modifier
                            .width(2.dp)
                            .height(10.dp)
                            .clip(RoundedCornerShape(1.dp))
                            .background(scheme.primary),
                    )
                }
                Box(
                    modifier = Modifier
                        .size(7.dp)
                        .clip(if (preset == ThemeStyle.SEMI_DESIGN) RoundedCornerShape(2.dp) else CircleShape)
                        .background(scheme.primaryContainer)
                        .border(0.75.dp, scheme.primary, if (preset == ThemeStyle.SEMI_DESIGN) RoundedCornerShape(2.dp) else CircleShape),
                )
                Box(
                    modifier = Modifier
                        .weight(1f)
                        .height(3.5.dp)
                        .clip(CircleShape)
                        .background(scheme.onSurface.copy(alpha = 0.6f)),
                )
                // 微缩开关轨道
                Box(
                    contentAlignment = Alignment.CenterEnd,
                    modifier = Modifier
                        .width(14.dp)
                        .height(7.dp)
                        .clip(CircleShape)
                        .background(scheme.primary.copy(alpha = 0.85f))
                        .padding(1.5.dp),
                ) {
                    Box(
                        modifier = Modifier
                            .size(4.dp)
                            .clip(CircleShape)
                            .background(scheme.onPrimary),
                    )
                }
            }
        }

        // 微缩底部导航栏：按 navBarStyle 真实呈现 4 种底栏形态
        MiniatureNavBar(scheme = scheme, tokens = tokens)
    }
}

@Composable
private fun MiniatureNavBar(
    scheme: ColorScheme,
    tokens: MaaStyleTokens,
) {
    val isPureBlack = scheme.isPureBlackSurface()
    when (tokens.navBarStyle) {
        MaaNavBarStyle.CLASSIC_FLAT -> {
            Column(modifier = Modifier.fillMaxWidth()) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(0.5.dp)
                        .background(scheme.outline.copy(alpha = 0.8f)),
                )
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(17.dp)
                        .background(scheme.surface)
                        .padding(horizontal = 8.dp),
                    horizontalArrangement = Arrangement.SpaceEvenly,
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    repeat(4) { idx ->
                        val active = idx == 0
                        Box(
                            modifier = Modifier
                                .size(if (active) 5.5.dp else 4.dp)
                                .clip(RoundedCornerShape(1.5.dp))
                                .background(
                                    if (active) scheme.primary else scheme.onSurfaceVariant.copy(alpha = 0.35f),
                                ),
                        )
                    }
                }
            }
        }

        MaaNavBarStyle.FLOATING_CAPSULE -> {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 10.dp, vertical = 4.dp),
                contentAlignment = Alignment.Center,
            ) {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(16.dp)
                        .clip(CircleShape)
                        .background(if (isPureBlack) scheme.surfaceContainer else scheme.surface)
                        .border(0.5.dp, scheme.outline.copy(alpha = if (isPureBlack) 0.75f else 0.5f), CircleShape)
                        .padding(horizontal = 3.dp),
                    horizontalArrangement = Arrangement.SpaceEvenly,
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    repeat(4) { idx ->
                        val active = idx == 0
                        Box(
                            contentAlignment = Alignment.Center,
                            modifier = Modifier
                                .weight(1f)
                                .height(11.dp)
                                .clip(CircleShape)
                                .background(if (active) scheme.primary.copy(alpha = 0.16f) else Color.Transparent),
                        ) {
                            Box(
                                modifier = Modifier
                                    .size(if (active) 5.dp else 3.5.dp)
                                    .clip(CircleShape)
                                    .background(
                                        if (active) scheme.primary else scheme.onSurfaceVariant.copy(alpha = 0.38f),
                                    ),
                            )
                        }
                    }
                }
            }
        }

        MaaNavBarStyle.EXPRESSIVE_PILL -> {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(19.dp)
                    .background(if (isPureBlack) scheme.surfaceContainer else scheme.surfaceContainerLow)
                    .padding(horizontal = 6.dp),
                horizontalArrangement = Arrangement.SpaceEvenly,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                repeat(4) { idx ->
                    val active = idx == 0
                    Box(
                        contentAlignment = Alignment.Center,
                        modifier = Modifier
                            .width(if (active) 18.dp else 10.dp)
                            .height(10.dp)
                            .clip(CircleShape)
                            .background(if (active) scheme.primaryContainer else Color.Transparent),
                    ) {
                        Box(
                            modifier = Modifier
                                .size(if (active) 4.5.dp else 3.5.dp)
                                .clip(CircleShape)
                                .background(
                                    if (active) scheme.onPrimaryContainer else scheme.onSurfaceVariant.copy(alpha = 0.38f),
                                ),
                        )
                    }
                }
            }
        }

        MaaNavBarStyle.HAIRLINE_CONSOLE -> {
            Column(modifier = Modifier.fillMaxWidth()) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(1.dp)
                        .background(scheme.outline.copy(alpha = 0.85f)),
                )
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(17.dp)
                        .background(scheme.surface)
                        .padding(horizontal = 4.dp),
                    horizontalArrangement = Arrangement.SpaceEvenly,
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    repeat(4) { idx ->
                        val active = idx == 0
                        Box(
                            modifier = Modifier
                                .weight(1f)
                                .fillMaxHeight(),
                            contentAlignment = Alignment.Center,
                        ) {
                            if (active) {
                                Box(
                                    modifier = Modifier
                                        .align(Alignment.TopCenter)
                                        .width(12.dp)
                                        .height(1.5.dp)
                                        .background(scheme.primary),
                                )
                            }
                            Box(
                                contentAlignment = Alignment.Center,
                                modifier = Modifier
                                    .width(14.dp)
                                    .height(10.dp)
                                    .clip(RoundedCornerShape(3.dp))
                                    .background(if (active) scheme.primary.copy(alpha = 0.14f) else Color.Transparent),
                            ) {
                                Box(
                                    modifier = Modifier
                                        .size(3.5.dp)
                                        .clip(RoundedCornerShape(1.dp))
                                        .background(
                                            if (active) scheme.primary else scheme.onSurfaceVariant.copy(alpha = 0.38f),
                                        ),
                                )
                            }
                        }
                    }
                }
            }
        }
    }
}
