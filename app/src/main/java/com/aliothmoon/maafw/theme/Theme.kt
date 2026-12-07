package com.aliothmoon.maafw.theme

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.LocalIndication
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.ReadOnlyComposable
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import com.aliothmoon.maafw.ui.components.MaaPressIndication

// 暖石色（stone）中性系，对齐早期原型 UI 观感
private val LightBackground = Color(0xFFFAF9F6)
private val LightSurface = Color(0xFFFFFFFF)
private val LightSurfaceVariant = Color(0xFFF5F5F4)
private val LightOnSurface = Color(0xFF1C1917)
private val LightOnSurfaceVariant = Color(0xFF78716C)
private val LightOutline = Color(0xFFE7E5E4)

private val DarkBackground = Color(0xFF121212)
private val DarkSurface = Color(0xFF1C1C1E)
private val DarkSurfaceVariant = Color(0xFF2C2C2E)
private val DarkOnSurface = Color(0xFFFFFFFF)
private val DarkOnSurfaceVariant = Color(0xFF98989D)
private val DarkOutline = Color(0xFF3A3A3C)

private fun createLightColorScheme(
    primary: Color,
    primaryContainer: Color,
    onPrimaryContainer: Color
): ColorScheme = lightColorScheme(
    primary = primary,
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = primaryContainer,
    onPrimaryContainer = onPrimaryContainer,
    secondary = Color(0xFFA8A29E),
    onSecondary = Color(0xFFFFFFFF),
    secondaryContainer = Color(0xFFF5F5F4),
    onSecondaryContainer = Color(0xFF1C1917),
    tertiary = primary.copy(alpha = 0.8f),
    onTertiary = Color(0xFFFFFFFF),
    tertiaryContainer = primaryContainer.copy(alpha = 0.5f),
    onTertiaryContainer = onPrimaryContainer,
    background = LightBackground,
    onBackground = LightOnSurface,
    surface = LightSurface,
    onSurface = LightOnSurface,
    surfaceVariant = LightSurfaceVariant,
    onSurfaceVariant = LightOnSurfaceVariant,
    // M3 baseline 的 surfaceContainer* 带紫调，会与暖石色盘冲突（sheet/menu 底色）；
    // sheet 底（surfaceContainerLow）取 background 同源暖灰，衬白卡片建立层级
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = LightBackground,
    surfaceContainer = Color(0xFFFAF9F6),
    surfaceContainerHigh = Color(0xFFF5F5F4),
    surfaceContainerHighest = Color(0xFFE7E5E4),
    outline = LightOutline,
    outlineVariant = LightSurfaceVariant,
    error = Color(0xfff53f3f),
    onError = Color.White,
    errorContainer = Color(0xFFFFD8D6),
    onErrorContainer = Color(0xFF690005)
)

private fun createDarkColorScheme(
    primary: Color,
    primaryContainer: Color,
    onPrimaryContainer: Color
): ColorScheme = darkColorScheme(
    primary = primary,
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = primaryContainer,
    onPrimaryContainer = onPrimaryContainer,
    secondary = Color(0xFF98989D),
    onSecondary = Color(0xFFFFFFFF),
    secondaryContainer = Color(0xFF2C2C2E),
    onSecondaryContainer = Color(0xFFE5E5EA),
    tertiary = primary.copy(alpha = 0.8f),
    onTertiary = Color(0xFFFFFFFF),
    tertiaryContainer = primaryContainer.copy(alpha = 0.5f),
    onTertiaryContainer = onPrimaryContainer,
    background = DarkBackground,
    onBackground = DarkOnSurface,
    surface = DarkSurface,
    onSurface = DarkOnSurface,
    surfaceVariant = DarkSurfaceVariant,
    onSurfaceVariant = DarkOnSurfaceVariant,
    surfaceContainerLowest = Color(0xFF0F0F0F),
    surfaceContainerLow = DarkBackground,
    surfaceContainer = Color(0xFF232325),
    surfaceContainerHigh = Color(0xFF2C2C2E),
    surfaceContainerHighest = Color(0xFF3A3A3C),
    outline = DarkOutline,
    outlineVariant = DarkSurfaceVariant,
    error = Color(0xFFFF453A),
    onError = Color(0xFF690005),
    errorContainer = Color(0xFF93000A),
    onErrorContainer = Color(0xFFFFDAD6)
)

private val BlueLight = createLightColorScheme(
    primary = Color(0xFF2563EB),
    primaryContainer = Color(0xFFDBEAFE),
    onPrimaryContainer = Color(0xFF1E3A8A)
)

private val BlueDark = createDarkColorScheme(
    primary = Color(0xFF3B82F6),
    primaryContainer = Color(0xFF1E3A8A),
    onPrimaryContainer = Color(0xFFDBEAFE)
)

/**
 * 可选主题风格（保留 DEFAULT / SEMI_DESIGN 枚举名以维持配置 100% 向后兼容）
 * - DEFAULT：暖石色 + 钴蓝
 * - SEMI_DESIGN：Semi Design 冷灰 + 品牌蓝 + Semi 线性图标
 * - APPLE_HIG：Cupertino 极简分组画布 + iOS 蓝 + 悬浮胶囊底栏
 * - MATERIAL_EXPRESSIVE：谷歌风青翠色阶无框分层 + 胶囊控件
 * - LINEAR_STUDIO：精密控制台高密度锐利框线 + 靛蓝强调 + 等宽数字
 */
enum class ThemeStyle {
    DEFAULT,
    SEMI_DESIGN,
    APPLE_HIG,
    MATERIAL_EXPRESSIVE,
    LINEAR_STUDIO,
}

/** 盘上是历史遗留或非法值时安全回落 [ThemeStyle.DEFAULT] */
fun parseThemeStyle(raw: String): ThemeStyle =
    runCatching { ThemeStyle.valueOf(raw.trim()) }.getOrDefault(ThemeStyle.DEFAULT)

// Semi Design 默认主题配色；色值取自 @douyinfe/semi-theme-default 的 _palette.scss / global.scss
// （primary=blue-5 #0064FA，中性 grey 冷灰，暗色 palette 反转）
private val SemiLight = lightColorScheme(
    primary = Color(0xFF0064FA),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFFEAF5FF),
    onPrimaryContainer = Color(0xFF004FB3),
    secondary = Color(0xFF6B7075),
    onSecondary = Color(0xFFFFFFFF),
    secondaryContainer = Color(0xFFF9F9F9),
    onSecondaryContainer = Color(0xFF1C1F23),
    tertiary = Color(0xFF0064FA),
    onTertiary = Color(0xFFFFFFFF),
    tertiaryContainer = Color(0xFFEAF5FF),
    onTertiaryContainer = Color(0xFF004FB3),
    background = Color(0xFFFFFFFF),
    onBackground = Color(0xFF1C1F23),
    surface = Color(0xFFFFFFFF),
    onSurface = Color(0xFF1C1F23),
    surfaceVariant = Color(0xFFF9F9F9),
    onSurfaceVariant = Color(0xFF555B61),
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFF6F6F6),
    surfaceContainer = Color(0xFFFFFFFF),
    surfaceContainerHigh = Color(0xFFF9F9F9),
    surfaceContainerHighest = Color(0xFFE6E8EA),
    outline = Color(0xFFC6CACD),
    outlineVariant = Color(0xFFE6E8EA),
    error = Color(0xFFF93920),
    onError = Color(0xFFFFFFFF),
    errorContainer = Color(0xFFFEDDD2),
    onErrorContainer = Color(0xFF6A0103),
)

private val SemiDark = darkColorScheme(
    primary = Color(0xFF54A9FF),
    onPrimary = Color(0xFF053170),
    primaryContainer = Color(0xFF053170),
    onPrimaryContainer = Color(0xFF54A9FF),
    secondary = Color(0xFFA7ABB0),
    onSecondary = Color(0xFF1C1F23),
    secondaryContainer = Color(0xFF2E3238),
    onSecondaryContainer = Color(0xFFF9F9F9),
    tertiary = Color(0xFF54A9FF),
    onTertiary = Color(0xFF053170),
    tertiaryContainer = Color(0xFF053170),
    onTertiaryContainer = Color(0xFF54A9FF),
    background = Color(0xFF16161A),
    onBackground = Color(0xFFF9F9F9),
    surface = Color(0xFF16161A),
    onSurface = Color(0xFFF9F9F9),
    surfaceVariant = Color(0xFF2E3238),
    onSurfaceVariant = Color(0xFFA7ABB0),
    surfaceContainerLowest = Color(0xFF0F0F12),
    surfaceContainerLow = Color(0xFF16161A),
    surfaceContainer = Color(0xFF232429),
    surfaceContainerHigh = Color(0xFF35363C),
    surfaceContainerHighest = Color(0xFF43444A),
    outline = Color(0xFF41464C),
    outlineVariant = Color(0xFF2E3238),
    error = Color(0xFFFC725A),
    onError = Color(0xFF6A0103),
    errorContainer = Color(0xFF901110),
    onErrorContainer = Color(0xFFFDBEAC),
)

// Apple HIG / Cupertino 极简配色：亮色分组灰底衬纯白卡，暗色深邃黑曜底衬抬升灰卡
// 暗色 background 取 #09090B（视觉近纯黑），既与 #1C1C1E 卡片拉出层次，又让 PureDark 保留独立纯黑态
private val AppleHigLight = lightColorScheme(
    primary = Color(0xFF007AFF),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFFDCEBFF),
    onPrimaryContainer = Color(0xFF004099),
    secondary = Color(0xFF5856D6),
    onSecondary = Color(0xFFFFFFFF),
    secondaryContainer = Color(0xFFEAEAFE),
    onSecondaryContainer = Color(0xFF2F2D93),
    tertiary = Color(0xFFFF9500),
    onTertiary = Color(0xFFFFFFFF),
    tertiaryContainer = Color(0xFFFFF1DC),
    onTertiaryContainer = Color(0xFF8A4F00),
    background = Color(0xFFF2F2F7),
    onBackground = Color(0xFF1C1C1E),
    surface = Color(0xFFFFFFFF),
    onSurface = Color(0xFF1C1C1E),
    surfaceVariant = Color(0xFFE5E5EA),
    onSurfaceVariant = Color(0xFF6E6E73),
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFF2F2F7),
    surfaceContainer = Color(0xFFFFFFFF),
    surfaceContainerHigh = Color(0xFFEBEBF0),
    surfaceContainerHighest = Color(0xFFE5E5EA),
    outline = Color(0xFFD1D1D6),
    outlineVariant = Color(0xFFE5E5EA),
    error = Color(0xFFFF3B30),
    onError = Color(0xFFFFFFFF),
    errorContainer = Color(0xFFFFE5E3),
    onErrorContainer = Color(0xFF8F150E),
)

private val AppleHigDark = darkColorScheme(
    primary = Color(0xFF0A84FF),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFF0B3566),
    onPrimaryContainer = Color(0xFFB8DBFF),
    secondary = Color(0xFF5E5CE6),
    onSecondary = Color(0xFFFFFFFF),
    secondaryContainer = Color(0xFF25245C),
    onSecondaryContainer = Color(0xFFD6D5FF),
    tertiary = Color(0xFFFF9F0A),
    onTertiary = Color(0xFF1C1C1E),
    tertiaryContainer = Color(0xFF4F3200),
    onTertiaryContainer = Color(0xFFFFD799),
    background = Color(0xFF09090B),
    onBackground = Color(0xFFF5F5F7),
    surface = Color(0xFF1C1C1E),
    onSurface = Color(0xFFF5F5F7),
    surfaceVariant = Color(0xFF2C2C2E),
    onSurfaceVariant = Color(0xFF98989D),
    surfaceContainerLowest = Color(0xFF09090B),
    surfaceContainerLow = Color(0xFF141416),
    surfaceContainer = Color(0xFF1C1C1E),
    surfaceContainerHigh = Color(0xFF2C2C2E),
    surfaceContainerHighest = Color(0xFF3A3A3C),
    outline = Color(0xFF38383A),
    outlineVariant = Color(0xFF2C2C2E),
    error = Color(0xFFFF453A),
    onError = Color(0xFFFFFFFF),
    errorContainer = Color(0xFF5C1510),
    onErrorContainer = Color(0xFFFFD6D4),
)

// Material Expressive 质感跃动：有机薄荷冷青色阶 + 翡翠主色 + 暖琥珀点缀，靠色阶而非硬框线分层
private val MaterialExpressiveLight = lightColorScheme(
    primary = Color(0xFF0F766E),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFFCCFBF1),
    onPrimaryContainer = Color(0xFF064E3B),
    secondary = Color(0xFF4A6560),
    onSecondary = Color(0xFFFFFFFF),
    secondaryContainer = Color(0xFFD8EBE6),
    onSecondaryContainer = Color(0xFF13302B),
    tertiary = Color(0xFFB45309),
    onTertiary = Color(0xFFFFFFFF),
    tertiaryContainer = Color(0xFFFEF3C7),
    onTertiaryContainer = Color(0xFF78350F),
    background = Color(0xFFF3F7F6),
    onBackground = Color(0xFF141E1C),
    surface = Color(0xFFFFFFFF),
    onSurface = Color(0xFF141E1C),
    surfaceVariant = Color(0xFFE0ECE9),
    onSurfaceVariant = Color(0xFF4B5D59),
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFECF3F1),
    surfaceContainer = Color(0xFFE6F0ED),
    surfaceContainerHigh = Color(0xFFD7E6E2),
    surfaceContainerHighest = Color(0xFFCADDD8),
    outline = Color(0xFFB8CBC6),
    outlineVariant = Color(0xFFDCE7E4),
    error = Color(0xFFBA1A1A),
    onError = Color(0xFFFFFFFF),
    errorContainer = Color(0xFFFFDAD6),
    onErrorContainer = Color(0xFF410002),
)

private val MaterialExpressiveDark = darkColorScheme(
    primary = Color(0xFF2DD4BF),
    onPrimary = Color(0xFF042F2E),
    primaryContainer = Color(0xFF134E4A),
    onPrimaryContainer = Color(0xFFCCFBF1),
    secondary = Color(0xFF94B8B0),
    onSecondary = Color(0xFF0E2924),
    secondaryContainer = Color(0xFF1E3A35),
    onSecondaryContainer = Color(0xFFCEEAE3),
    tertiary = Color(0xFFFBBF24),
    onTertiary = Color(0xFF3D2300),
    tertiaryContainer = Color(0xFF5C3A06),
    onTertiaryContainer = Color(0xFFFEF3C7),
    background = Color(0xFF0D1514),
    onBackground = Color(0xFFE6F0EE),
    surface = Color(0xFF14201E),
    onSurface = Color(0xFFE6F0EE),
    surfaceVariant = Color(0xFF1B2B28),
    onSurfaceVariant = Color(0xFF9CB3AE),
    surfaceContainerLowest = Color(0xFF09100F),
    surfaceContainerLow = Color(0xFF14201E),
    surfaceContainer = Color(0xFF1B2B28),
    surfaceContainerHigh = Color(0xFF243834),
    surfaceContainerHighest = Color(0xFF2D4540),
    outline = Color(0xFF354D48),
    outlineVariant = Color(0xFF223430),
    error = Color(0xFFFFB4AB),
    onError = Color(0xFF690005),
    errorContainer = Color(0xFF93000A),
    onErrorContainer = Color(0xFFFFDAD6),
)

// Precision Studio 精密工坊：雪花石中性亮面 / 黑曜石墨暗面 + 靛蓝高光 + 锐利 1dp 框线
private val LinearStudioLight = lightColorScheme(
    primary = Color(0xFF4F46E5),
    onPrimary = Color(0xFFFFFFFF),
    primaryContainer = Color(0xFFEEF2FF),
    onPrimaryContainer = Color(0xFF312E81),
    secondary = Color(0xFF525866),
    onSecondary = Color(0xFFFFFFFF),
    secondaryContainer = Color(0xFFECEEF2),
    onSecondaryContainer = Color(0xFF111318),
    tertiary = Color(0xFF0284C7),
    onTertiary = Color(0xFFFFFFFF),
    tertiaryContainer = Color(0xFFE0F2FE),
    onTertiaryContainer = Color(0xFF0C4A6E),
    background = Color(0xFFF7F8FA),
    onBackground = Color(0xFF111318),
    surface = Color(0xFFFFFFFF),
    onSurface = Color(0xFF111318),
    surfaceVariant = Color(0xFFECEEF2),
    onSurfaceVariant = Color(0xFF5A6070),
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFF2F4F7),
    surfaceContainer = Color(0xFFFFFFFF),
    surfaceContainerHigh = Color(0xFFECEEF2),
    surfaceContainerHighest = Color(0xFFDFE3EA),
    outline = Color(0xFFD8DCE3),
    outlineVariant = Color(0xFFE5E8EE),
    error = Color(0xFFDC2626),
    onError = Color(0xFFFFFFFF),
    errorContainer = Color(0xFFFEE2E2),
    onErrorContainer = Color(0xFF7F1D1D),
)

private val LinearStudioDark = darkColorScheme(
    primary = Color(0xFF818CF8),
    onPrimary = Color(0xFF0E1030),
    primaryContainer = Color(0xFF1E2148),
    onPrimaryContainer = Color(0xFFE0E7FF),
    secondary = Color(0xFF9499A8),
    onSecondary = Color(0xFF111318),
    secondaryContainer = Color(0xFF1C1F26),
    onSecondaryContainer = Color(0xFFE4E6EE),
    tertiary = Color(0xFF38BDF8),
    onTertiary = Color(0xFF082032),
    tertiaryContainer = Color(0xFF0F2D42),
    onTertiaryContainer = Color(0xFFBAE6FD),
    background = Color(0xFF0B0C0F),
    onBackground = Color(0xFFECEEF4),
    surface = Color(0xFF13151A),
    onSurface = Color(0xFFECEEF4),
    surfaceVariant = Color(0xFF1C1F26),
    onSurfaceVariant = Color(0xFF8A90A0),
    surfaceContainerLowest = Color(0xFF08090C),
    surfaceContainerLow = Color(0xFF0F1116),
    surfaceContainer = Color(0xFF171A21),
    surfaceContainerHigh = Color(0xFF1C1F26),
    surfaceContainerHighest = Color(0xFF272B35),
    outline = Color(0xFF262A34),
    outlineVariant = Color(0xFF1E222B),
    error = Color(0xFFF87171),
    onError = Color(0xFF3B0909),
    errorContainer = Color(0xFF5B1616),
    onErrorContainer = Color(0xFFFEE2E2),
)

/** 徽章/状态用的语义配色对：content + container */
data class MaaTone(val content: Color, val container: Color)

/** M3 colorScheme 之外的语义扩展色（成功/警示/信息/强调），随风格 × 明暗切换 */
data class MaaPalette(
    val success: MaaTone,
    val warning: MaaTone,
    val info: MaaTone,
    val violet: MaaTone,
    val neutral: MaaTone,
    /**
     * 未选中开关的滑块与描边
     *
     * 单开一档是因为四套 scheme 里没有现成角色能接：`outline` 在暖石亮色下与
     * `surfaceContainerHighest`（未选中轨道）同为 `#E7E5E4`，滑块会整个糊进轨道；
     * 退回 `onSurfaceVariant` 又是中性色里最重的一档，整圈描边压得慌。
     * 取值落在两者中间——亮色比轨道深一档可辨即可，暗色维持原亮度
     */
    val switchOff: Color,
) {
    /** 按稳定顺序取一组强调色，用于分组徽章、任务色条等 */
    val accents: List<MaaTone> get() = listOf(info, violet, warning, success)
}

private val LightMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF059669), Color(0xFFD1FAE5)),
    warning = MaaTone(Color(0xFFB45309), Color(0xFFFEF3C7)),
    info = MaaTone(Color(0xFF0284C7), Color(0xFFE0F2FE)),
    violet = MaaTone(Color(0xFF7C3AED), Color(0xFFEDE9FE)),
    neutral = MaaTone(Color(0xFF78716C), Color(0xFFF5F5F4)),
    // stone-400：比轨道 stone-200 深一档，比 onSurfaceVariant（stone-500）轻
    switchOff = Color(0xFFA8A29E),
)

private val DarkMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF34D399), Color(0xFF064E3B)),
    warning = MaaTone(Color(0xFFFBBF24), Color(0xFF78350F)),
    info = MaaTone(Color(0xFF38BDF8), Color(0xFF0C4A6E)),
    violet = MaaTone(Color(0xFFA78BFA), Color(0xFF4C1D95)),
    neutral = MaaTone(Color(0xFF98989D), Color(0xFF2C2C2E)),
    // 暗色下轨道本就深，滑块再压就看不见了；维持 onSurfaceVariant 的亮度
    switchOff = Color(0xFF98989D),
)

// Semi 功能色：success=green-5、warning=orange-5、info=blue-5、violet=violet-5（global.scss）
private val SemiLightMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF3BB346), Color(0xFFECF7EC)),
    warning = MaaTone(Color(0xFFFC8800), Color(0xFFFFF8EA)),
    info = MaaTone(Color(0xFF0064FA), Color(0xFFEAF5FF)),
    violet = MaaTone(Color(0xFF6A3AC7), Color(0xFFF3EDF9)),
    neutral = MaaTone(Color(0xFF6B7075), Color(0xFFF9F9F9)),
    // Semi 的边框色 grey-3；它自己的开关关闭态描边是 transparent、滑块纯白，比这还轻
    switchOff = Color(0xFFC6CACD),
)

private val SemiDarkMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF6BCF7A), Color(0xFF1A3D1F)),
    warning = MaaTone(Color(0xFFFFB84D), Color(0xFF4A2800)),
    info = MaaTone(Color(0xFF54A9FF), Color(0xFF053170)),
    violet = MaaTone(Color(0xFF9B7CF0), Color(0xFF2A1A5C)),
    neutral = MaaTone(Color(0xFFA7ABB0), Color(0xFF2E3238)),
    switchOff = Color(0xFFA7ABB0),
)

// Apple HIG 系统语义色：green #34C759/#30D158、orange #FF9500/#FF9F0A、blue #007AFF/#0A84FF、indigo #5856D6/#5E5CE6
private val AppleHigLightMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF34C759), Color(0xFFEAF9EE)),
    warning = MaaTone(Color(0xFFFF9500), Color(0xFFFFF4E0)),
    info = MaaTone(Color(0xFF007AFF), Color(0xFFE5F1FF)),
    violet = MaaTone(Color(0xFF5856D6), Color(0xFFEEEDFC)),
    neutral = MaaTone(Color(0xFF6E6E73), Color(0xFFE5E5EA)),
    switchOff = Color(0xFFAEAEB2),
)

private val AppleHigDarkMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF30D158), Color(0xFF10381C)),
    warning = MaaTone(Color(0xFFFF9F0A), Color(0xFF472D00)),
    info = MaaTone(Color(0xFF0A84FF), Color(0xFF0B3566)),
    violet = MaaTone(Color(0xFF5E5CE6), Color(0xFF25245C)),
    neutral = MaaTone(Color(0xFF98989D), Color(0xFF2C2C2E)),
    switchOff = Color(0xFF8E8E93),
)

private val MaterialExpressiveLightMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF15803D), Color(0xFFDCFCE7)),
    warning = MaaTone(Color(0xFFB45309), Color(0xFFFEF3C7)),
    info = MaaTone(Color(0xFF0F766E), Color(0xFFCCFBF1)),
    violet = MaaTone(Color(0xFF6D28D9), Color(0xFFEDE9FE)),
    neutral = MaaTone(Color(0xFF4B5D59), Color(0xFFE0ECE9)),
    switchOff = Color(0xFF8DA49E),
)

private val MaterialExpressiveDarkMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF4ADE80), Color(0xFF144225)),
    warning = MaaTone(Color(0xFFFBBF24), Color(0xFF5C3A06)),
    info = MaaTone(Color(0xFF2DD4BF), Color(0xFF134E4A)),
    violet = MaaTone(Color(0xFFC4B5FD), Color(0xFF3B1D6E)),
    neutral = MaaTone(Color(0xFF9CB3AE), Color(0xFF1B2B28)),
    switchOff = Color(0xFF7C9690),
)

private val LinearStudioLightMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF16A34A), Color(0xFFDCFCE7)),
    warning = MaaTone(Color(0xFFD97706), Color(0xFFFEF3C7)),
    info = MaaTone(Color(0xFF2563EB), Color(0xFFDBEAFE)),
    violet = MaaTone(Color(0xFF4F46E5), Color(0xFFEEF2FF)),
    neutral = MaaTone(Color(0xFF5A6070), Color(0xFFECEEF2)),
    switchOff = Color(0xFFA0A6B4),
)

private val LinearStudioDarkMaaPalette = MaaPalette(
    success = MaaTone(Color(0xFF4ADE80), Color(0xFF123620)),
    warning = MaaTone(Color(0xFFFBBF24), Color(0xFF422906)),
    info = MaaTone(Color(0xFF60A5FA), Color(0xFF132C52)),
    violet = MaaTone(Color(0xFF818CF8), Color(0xFF1E2148)),
    neutral = MaaTone(Color(0xFF8A90A0), Color(0xFF1C1F26)),
    switchOff = Color(0xFF6F7687),
)

val LocalMaaPalette = staticCompositionLocalOf { LightMaaPalette }

val LocalMaaStyleTokens = staticCompositionLocalOf { DefaultStyleTokens }

val LocalThemeStyle = staticCompositionLocalOf { ThemeStyle.DEFAULT }

/**
 * 套玻璃配色之前的不透明配色，供 [OpaqueTheme] 在弹窗里恢复；由 [MaaFwTheme] 下发
 */
val LocalOpaqueColorScheme = staticCompositionLocalOf<ColorScheme?> { null }

/** 主题扩展读取入口；Screen 不直接碰 DataStore / ThemeStyle 分支 */
object MaaTheme {
    val palette: MaaPalette
        @Composable
        @ReadOnlyComposable
        get() = LocalMaaPalette.current

    val style: MaaStyleTokens
        @Composable
        @ReadOnlyComposable
        get() = LocalMaaStyleTokens.current

    val themeStyle: ThemeStyle
        @Composable
        @ReadOnlyComposable
        get() = LocalThemeStyle.current
}

/**
 * M3 的 [Shapes] 五档全是**容器**圆角，没有一档表示胶囊——胶囊在 M3 里走 `CornerFull`，
 * 直接解析成 `CircleShape`，不经过这个对象
 *
 * 所以 extraLarge 只能给大容器档：它是 DatePickerDialog / TimePickerDialog / ModalBottomSheet
 * 的默认容器形状，喂胶囊半径进去，对话框会缩成椭圆并把自己的标题与按钮裁掉
 */
private fun shapesOf(tokens: MaaStyleTokens): Shapes = Shapes(
    extraSmall = RoundedCornerShape(tokens.radii.inner),
    small = RoundedCornerShape(tokens.radii.button),
    medium = RoundedCornerShape(tokens.radii.card),
    large = RoundedCornerShape(tokens.radii.large),
    extraLarge = RoundedCornerShape(tokens.radii.large),
)

internal fun colorSchemeOf(style: ThemeStyle, dark: Boolean, pureBlack: Boolean = false): ColorScheme {
    val scheme = when (style) {
        ThemeStyle.DEFAULT -> if (dark) BlueDark else BlueLight
        ThemeStyle.SEMI_DESIGN -> if (dark) SemiDark else SemiLight
        ThemeStyle.APPLE_HIG -> if (dark) AppleHigDark else AppleHigLight
        ThemeStyle.MATERIAL_EXPRESSIVE -> if (dark) MaterialExpressiveDark else MaterialExpressiveLight
        ThemeStyle.LINEAR_STUDIO -> if (dark) LinearStudioDark else LinearStudioLight
    }
    return if (dark && pureBlack) scheme.toPureBlack(pureBlackRaisedOf(style)) else scheme
}

private val PureBlack = Color(0xFF000000)
private val PureBlackRaised = Color(0xFF121212)

private fun pureBlackRaisedOf(style: ThemeStyle): Color = when (style) {
    ThemeStyle.DEFAULT,
    ThemeStyle.SEMI_DESIGN,
    -> PureBlackRaised
    ThemeStyle.APPLE_HIG -> Color(0xFF141416)
    ThemeStyle.MATERIAL_EXPRESSIVE -> Color(0xFF101B19)
    ThemeStyle.LINEAR_STUDIO -> Color(0xFF111318)
}

/**
 * 纯黑（OLED）：页面底、surface、sheet 底压成纯黑以兼容 [PureBlackSchemeTest] 与既有 OLED 约定；
 * `surfaceContainer` / `surfaceVariant` 保留带风格微调的深色抬升层（!= #000000），
 * 配合 `outline` 与 [cardContainerColorOf] / [cardBorderOf] 确保卡片不会糊进纯黑
 */
private fun ColorScheme.toPureBlack(raised: Color = PureBlackRaised): ColorScheme = copy(
    background = PureBlack,
    surface = PureBlack,
    surfaceDim = PureBlack,
    surfaceContainerLowest = PureBlack,
    surfaceContainerLow = PureBlack,
    surfaceVariant = raised,
    surfaceContainer = raised,
)

/** 当前配色是否处于 OLED 纯黑态（区别于普通暗色与壁纸玻璃态） */
internal fun ColorScheme.isPureBlackSurface(): Boolean =
    background == PureBlack && surface == PureBlack

/**
 * 卡片容器底色单一事实来源：
 * 无框色阶风格（[MaaStyleTokens.useTonalElevationOnly]）在 OLED 纯黑态下改用抬升的
 * `surfaceContainer`（!= #000000），避免卡片与纯黑背景融成一片
 */
internal fun cardContainerColorOf(scheme: ColorScheme, tokens: MaaStyleTokens): Color =
    if (tokens.useTonalElevationOnly && scheme.isPureBlackSurface()) {
        scheme.surfaceContainer
    } else {
        scheme.surface
    }

/**
 * 卡片描边单一事实来源：
 * - 普通无框色阶风格返回 null，纯靠 tonal surface 分层
 * - OLED 纯黑或壁纸玻璃态下补细描边 / 抬高最低透明度，保证卡片边缘清晰可辨
 */
internal fun cardBorderOf(scheme: ColorScheme, tokens: MaaStyleTokens): BorderStroke? {
    val isPureBlack = scheme.isPureBlackSurface()
    val isGlass = scheme.background == Color.Transparent
    if (tokens.useTonalElevationOnly || tokens.cardBorderWidth <= 0.dp) {
        return when {
            isPureBlack -> BorderStroke(MaaDesignTokens.Separator.thickness, scheme.outline.copy(alpha = 0.6f))
            isGlass -> BorderStroke(MaaDesignTokens.Separator.thickness, scheme.outline.copy(alpha = 0.45f))
            else -> null
        }
    }
    val alpha = if (isPureBlack) tokens.cardBorderAlpha.coerceAtLeast(0.8f) else tokens.cardBorderAlpha
    return BorderStroke(tokens.cardBorderWidth, scheme.outline.copy(alpha = alpha))
}

internal fun paletteOf(style: ThemeStyle, dark: Boolean): MaaPalette = when (style) {
    ThemeStyle.DEFAULT -> if (dark) DarkMaaPalette else LightMaaPalette
    ThemeStyle.SEMI_DESIGN -> if (dark) SemiDarkMaaPalette else SemiLightMaaPalette
    ThemeStyle.APPLE_HIG -> if (dark) AppleHigDarkMaaPalette else AppleHigLightMaaPalette
    ThemeStyle.MATERIAL_EXPRESSIVE -> if (dark) MaterialExpressiveDarkMaaPalette else MaterialExpressiveLightMaaPalette
    ThemeStyle.LINEAR_STUDIO -> if (dark) LinearStudioDarkMaaPalette else LinearStudioLightMaaPalette
}

@Composable
fun MaaFwTheme(
    themeStyle: ThemeStyle = ThemeStyle.DEFAULT,
    darkTheme: Boolean = isSystemInDarkTheme(),
    /** 只在 [darkTheme] 时生效 */
    pureBlack: Boolean = false,
    content: @Composable () -> Unit
) {
    val styleTokens = styleTokensOf(themeStyle)
    val colorScheme = colorSchemeOf(themeStyle, darkTheme, pureBlack)
    val palette = paletteOf(themeStyle, darkTheme)
    val typography = typographyOf(themeStyle)

    CompositionLocalProvider(
        LocalMaaPalette provides palette,
        LocalMaaStyleTokens provides styleTokens,
        LocalThemeStyle provides themeStyle,
        LocalOpaqueColorScheme provides colorScheme,
    ) {
        MaterialTheme(
            colorScheme = colorScheme,
            typography = typography,
            shapes = shapesOf(styleTokens),
        ) {
            // 必须放在 MaterialTheme 里面：它会把 LocalIndication 换成 ripple()，放外层等于没设。
            // foundation 层 clickable / selectable / toggleable 由此统一用 MaaPressIndication，
            // 不再借原生 ripple 的宿主视图池（按下反馈会串到别的组件上，见 MaaPressIndication）
            CompositionLocalProvider(LocalIndication provides MaaPressIndication(), content = content)
        }
    }
}

/** 有自定义背景时卡片与各级 surface 的不透明度 */
const val GLASS_SURFACE_ALPHA = 0.82f

/**
 * 玻璃配色（移植自 MaaMeow）：页面底透明露出背景图，各级 surface 半透，前景 on* 色保持不透明
 */
fun ColorScheme.toGlass(surfaceAlpha: Float = GLASS_SURFACE_ALPHA): ColorScheme = copy(
    background = Color.Transparent,
    surface = surface.copy(alpha = surfaceAlpha),
    surfaceVariant = surfaceVariant.copy(alpha = surfaceAlpha),
    surfaceBright = surfaceBright.copy(alpha = surfaceAlpha),
    surfaceDim = surfaceDim.copy(alpha = surfaceAlpha),
    surfaceContainer = surfaceContainer.copy(alpha = surfaceAlpha),
    surfaceContainerLowest = surfaceContainerLowest.copy(alpha = surfaceAlpha),
    surfaceContainerLow = surfaceContainerLow.copy(alpha = surfaceAlpha),
    surfaceContainerHigh = surfaceContainerHigh.copy(alpha = surfaceAlpha),
    surfaceContainerHighest = surfaceContainerHighest.copy(alpha = surfaceAlpha),
)

/**
 * 在玻璃作用域里恢复不透明配色
 *
 * 弹窗与 sheet 另开窗口，底下是别的页面而不是背景图，半透只会把下层文字透出来。
 * 不在玻璃作用域里时是无副作用的透传
 */
@Composable
fun OpaqueTheme(content: @Composable () -> Unit) {
    val opaque = LocalOpaqueColorScheme.current
    if (opaque == null || opaque === MaterialTheme.colorScheme) {
        content()
    } else {
        ProvideColorScheme(opaque, content)
    }
}

/**
 * 换一套配色重新套 MaterialTheme，排版与形状照旧
 *
 * MaterialTheme 会把 LocalIndication 换回 ripple，这里要再压回 [MaaPressIndication]；
 * 内容色同步成新配色的 onSurface
 */
@Composable
fun ProvideColorScheme(scheme: ColorScheme, content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = scheme, typography = MaterialTheme.typography, shapes = MaterialTheme.shapes) {
        CompositionLocalProvider(
            LocalIndication provides MaaPressIndication(),
            LocalContentColor provides scheme.onSurface,
            content = content,
        )
    }
}
