package com.aliothmoon.maafw.theme

import androidx.compose.material3.Typography
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp

/**
 * 字阶对齐 Material 3 type scale 的常用业务档（size 用偶数 sp）
 * 角色用法见 docs/design-system.md §1；Screen 只取 typography 角色，不写裸 sp
 */
val Typography = Typography(
    displayLarge = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 36.sp,
        lineHeight = 44.sp,
        letterSpacing = 0.sp,
    ),
    displayMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 28.sp,
        lineHeight = 36.sp,
        letterSpacing = 0.sp,
    ),
    displaySmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 24.sp,
        lineHeight = 32.sp,
        letterSpacing = 0.sp,
    ),
    headlineLarge = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.SemiBold,
        fontSize = 28.sp,
        lineHeight = 36.sp,
        letterSpacing = 0.sp,
    ),
    // 页面顶栏：比 M3 Headline Medium(28) 收一档，贴近 Title Large 体量
    headlineMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.SemiBold,
        fontSize = 22.sp,
        lineHeight = 28.sp,
        letterSpacing = 0.sp,
    ),
    headlineSmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.SemiBold,
        fontSize = 20.sp,
        lineHeight = 28.sp,
        letterSpacing = 0.sp,
    ),
    titleLarge = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 22.sp,
        lineHeight = 28.sp,
        letterSpacing = 0.sp,
    ),
    titleMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 16.sp,
        lineHeight = 24.sp,
        letterSpacing = 0.sp,
    ),
    titleSmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 14.sp,
        lineHeight = 20.sp,
        letterSpacing = 0.sp,
    ),
    bodyLarge = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 16.sp,
        lineHeight = 24.sp,
        letterSpacing = 0.sp,
    ),
    bodyMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 14.sp,
        lineHeight = 20.sp,
        letterSpacing = 0.sp,
    ),
    bodySmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Normal,
        fontSize = 12.sp,
        lineHeight = 16.sp,
        letterSpacing = 0.sp,
    ),
    labelLarge = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 14.sp,
        lineHeight = 20.sp,
        letterSpacing = 0.sp,
    ),
    labelMedium = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 12.sp,
        lineHeight = 16.sp,
        letterSpacing = 0.sp,
    ),
    labelSmall = TextStyle(
        fontFamily = FontFamily.Default,
        fontWeight = FontWeight.Medium,
        fontSize = 12.sp,
        lineHeight = 16.sp,
        letterSpacing = 0.sp,
    ),
)

private val AppleHigTypography = Typography.copy(
    displayLarge = Typography.displayLarge.copy(fontWeight = FontWeight.SemiBold, letterSpacing = (-0.4).sp),
    displayMedium = Typography.displayMedium.copy(fontWeight = FontWeight.SemiBold, letterSpacing = (-0.3).sp),
    displaySmall = Typography.displaySmall.copy(fontWeight = FontWeight.SemiBold, letterSpacing = (-0.25).sp),
    headlineLarge = Typography.headlineLarge.copy(fontWeight = FontWeight.Bold, letterSpacing = (-0.25).sp),
    headlineMedium = Typography.headlineMedium.copy(fontWeight = FontWeight.Bold, letterSpacing = (-0.2).sp),
    headlineSmall = Typography.headlineSmall.copy(fontWeight = FontWeight.SemiBold, letterSpacing = (-0.15).sp),
    titleLarge = Typography.titleLarge.copy(fontWeight = FontWeight.SemiBold, letterSpacing = (-0.15).sp),
    titleMedium = Typography.titleMedium.copy(fontWeight = FontWeight.SemiBold, letterSpacing = (-0.1).sp),
    titleSmall = Typography.titleSmall.copy(fontWeight = FontWeight.SemiBold, letterSpacing = 0.sp),
    labelLarge = Typography.labelLarge.copy(fontWeight = FontWeight.SemiBold, letterSpacing = 0.sp),
)

private val MaterialExpressiveTypography = Typography.copy(
    displayLarge = Typography.displayLarge.copy(fontWeight = FontWeight.Medium, letterSpacing = (-0.25).sp),
    displayMedium = Typography.displayMedium.copy(fontWeight = FontWeight.Medium, letterSpacing = (-0.15).sp),
    displaySmall = Typography.displaySmall.copy(fontWeight = FontWeight.Medium, letterSpacing = (-0.1).sp),
    headlineLarge = Typography.headlineLarge.copy(fontWeight = FontWeight.Bold, letterSpacing = (-0.15).sp),
    headlineMedium = Typography.headlineMedium.copy(fontWeight = FontWeight.Bold, letterSpacing = (-0.1).sp),
    headlineSmall = Typography.headlineSmall.copy(fontWeight = FontWeight.SemiBold, letterSpacing = (-0.05).sp),
    titleLarge = Typography.titleLarge.copy(fontWeight = FontWeight.SemiBold, letterSpacing = 0.sp),
    titleMedium = Typography.titleMedium.copy(fontWeight = FontWeight.SemiBold, letterSpacing = 0.05.sp),
    labelLarge = Typography.labelLarge.copy(fontWeight = FontWeight.SemiBold, letterSpacing = 0.1.sp),
    labelMedium = Typography.labelMedium.copy(fontWeight = FontWeight.Medium, letterSpacing = 0.15.sp),
    labelSmall = Typography.labelSmall.copy(fontWeight = FontWeight.Medium, letterSpacing = 0.15.sp),
)

private const val TabularFiguresFeature = "tnum"

private val LinearStudioTypography = Typography(
    displayLarge = Typography.displayLarge.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.4).sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    displayMedium = Typography.displayMedium.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.3).sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    displaySmall = Typography.displaySmall.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.2).sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    headlineLarge = Typography.headlineLarge.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.25).sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    headlineMedium = Typography.headlineMedium.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.2).sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    headlineSmall = Typography.headlineSmall.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.15).sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    titleLarge = Typography.titleLarge.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.15).sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    titleMedium = Typography.titleMedium.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = (-0.1).sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    titleSmall = Typography.titleSmall.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = 0.sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    bodyLarge = Typography.bodyLarge.copy(fontFeatureSettings = TabularFiguresFeature),
    bodyMedium = Typography.bodyMedium.copy(fontFeatureSettings = TabularFiguresFeature),
    bodySmall = Typography.bodySmall.copy(fontFeatureSettings = TabularFiguresFeature),
    labelLarge = Typography.labelLarge.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = 0.05.sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    labelMedium = Typography.labelMedium.copy(
        fontWeight = FontWeight.SemiBold,
        letterSpacing = 0.1.sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
    labelSmall = Typography.labelSmall.copy(
        fontWeight = FontWeight.Medium,
        letterSpacing = 0.1.sp,
        fontFeatureSettings = TabularFiguresFeature,
    ),
)

/** 按 [ThemeStyle] 返回缓存的光学字距/等宽数字字阶；中英文混排均保持舒适字重与行高 */
fun typographyOf(style: ThemeStyle): Typography = when (style) {
    ThemeStyle.DEFAULT,
    ThemeStyle.SEMI_DESIGN,
    -> Typography
    ThemeStyle.APPLE_HIG -> AppleHigTypography
    ThemeStyle.MATERIAL_EXPRESSIVE -> MaterialExpressiveTypography
    ThemeStyle.LINEAR_STUDIO -> LinearStudioTypography
}
