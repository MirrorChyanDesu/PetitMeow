package com.aliothmoon.maafw.theme

import androidx.compose.runtime.Immutable
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

/**
 * 与 [ThemeStyle] 无关的静态尺寸：间距、图标、描边、透明度
 * 圆角与卡片 elevation 随风格变，见 [MaaStyleTokens] / [MaaTheme.style]
 */
object MaaDesignTokens {

    object Spacing {
        val xxs: Dp = 2.dp

        /** 介于 [xxs] 与 [xs]：紧凑行竖直内边距等「再收一档又不贴死」 */
        val xxsLg: Dp = 3.dp

        val xs: Dp = 4.dp
        val sm: Dp = 8.dp
        val md: Dp = 12.dp
        val lg: Dp = 16.dp
        val xl: Dp = 20.dp

        /** 自绘对话框的内边距：比 [xl] 再松一档，与 M3 弹窗的 24dp 对齐 */
        val xxl: Dp = 24.dp
    }

    /**
     * DEFAULT 风格的圆角档；Composable 内优先 [MaaTheme.style].radii，
     * 仅非组合上下文或默认参数回落时用这里
     */
    object CornerRadius {
        val card: Dp = DefaultStyleTokens.radii.card
        val button: Dp = DefaultStyleTokens.radii.button
        val inner: Dp = DefaultStyleTokens.radii.inner
        val segment: Dp = DefaultStyleTokens.radii.segment
    }

    object Separator {
        val thickness: Dp = 0.5.dp
    }

    /** 描边宽度；分隔线用 [Separator] */
    object Border {
        /** 选中态卡片 */
        val selected: Dp = 1.dp

        /** 单选标记的圈 */
        val marker: Dp = 2.dp

        /** 与 [IconSize.sm] 同大的行内转圈；M3 默认 4dp 在这个尺寸下糊成一团 */
        val spinner: Dp = 2.dp
    }

    /**
     * 图标绘制尺寸；不要在 `Modifier.size(N.dp)` 上拍裸数
     * 新场景对不上现有档时，先在这里加档并写清用途
     */
    object IconSize {
        /** badge 与选中标记里的图标 */
        val xs: Dp = 12.dp

        /** 行内装饰图标，与 bodyLarge / labelLarge 并排 */
        val sm: Dp = 16.dp

        /** IconButton 与按钮前置图标的标准档 */
        val md: Dp = 20.dp

        /** 顶替勾选框的圆形标记：圆要比 18dp 的方框大一圈，看着才一样大 */
        val checkboxMark: Dp = 24.dp

        /** 设置列表行首的单色图标（对齐 MaaMeow 的 SettingIcon）：比按钮图标大一圈，单独一列时才压得住标题 */
        val rowLeading: Dp = 22.dp

        /** 卡片内的占位插画 */
        val lg: Dp = 32.dp

        /** 整屏空状态与错误态插画 */
        val xl: Dp = 44.dp

        /** 分组色点：chip 内 */
        val dotSm: Dp = 6.dp

        /** 分组色点：列表分组头 */
        val dotMd: Dp = 8.dp
    }

    /**
     * 行的固定高度；只在「同一列表里各行尾控件高矮不一」时用来压平
     * 尾控件本身也要跟着定高，否则行定住了、控件内部仍按自己的最小高撑
     */
    object RowHeight {
        /** 尾部挂 TextButton 的紧凑信息行：M3 按钮最小高 40dp，连着摞几行太散 */
        val compact: Dp = 32.dp

        /** 设置列表的一行：标准行档（§2），开关、箭头、纯文字几种行尾放在一起高度齐 */
        val setting: Dp = 56.dp
    }

    /** 按钮高度；首页服务操作那排主按钮的大号档，对齐 MaaMeow 的 52dp */
    object ButtonHeight {
        val prominent: Dp = 52.dp
    }

    /** 图标外面那层圆或圆角方容器；内部图标仍取 [IconSize] */
    object IconContainer {
        /** 单选标记的圈 */
        val xs: Dp = 20.dp

        /** 行尾的展开/收起圆钮 */
        val sm: Dp = 28.dp

        /** 行首的主图标底 */
        val md: Dp = 32.dp

        /** 行内图标按钮的可视区，与 M3 IconButton 一致 */
        val lg: Dp = 40.dp
    }

    /**
     * DEFAULT 卡片度量；elevation 随风格变时用 [MaaTheme.style]
     * innerPadding / dragElevation 两风格共用
     */
    object Card {
        val elevation: Dp = DefaultStyleTokens.cardElevation
        val dragElevation: Dp = DefaultStyleTokens.dragElevation
        val innerPadding: Dp = DefaultStyleTokens.cardInnerPadding
    }

    object Alpha {
        /** 不可交互的卡片整体压暗 */
        const val disabled = 0.5f

        /** 锁定时的文字与图标 */
        const val disabledContent = 0.4f

        /** 次要说明文字 */
        const val secondary = 0.7f
    }

    object Sheet {
        /** 全部 modal sheet 统一固定高度：屏幕的 3/4 */
        const val heightFraction = 0.75f
    }

    /**
     * 前台悬浮窗专用密度；对齐 MaaMeow ExpandedControlPanel（12 外框、4/6 行垫、36 底栏）
     * 再收一档：窗是屏宽 85% × 屏高 60%，任务页那套 40dp 按钮和内容卡会把左栏撑满
     */
    object Overlay {
        val pad: Dp = 8.dp
        val gap: Dp = 6.dp
        val row: Dp = 28.dp
        val bar: Dp = 32.dp
        val iconHit: Dp = 24.dp

        /**
         * M3 Checkbox 画布 20 + 两侧 2 padding；再小会溢出贴上同行文字
         */
        val checkbox: Dp = 24.dp

        val field: Dp = 32.dp
        val leftMax: Dp = 156.dp

        /** 相对 M3 Switch 轨道 52×32，压进 overlay 行高 */
        const val switchScale = 0.7f

        val switchTrackWidth: Dp = 52.dp
        val switchTrackHeight: Dp = 32.dp
    }
}

/** 主页底部导航栏形态，随 [ThemeStyle] 切换 */
enum class MaaNavBarStyle {
    /** 经典通栏平铺 + 顶部分隔线（DEFAULT / SEMI_DESIGN） */
    CLASSIC_FLAT,
    /** 悬浮胶囊 dock + 柔和内胶囊高亮（APPLE_HIG） */
    FLOATING_CAPSULE,
    /** 无硬边框色阶底栏 + 横向展开胶囊指示器（MATERIAL_EXPRESSIVE） */
    EXPRESSIVE_PILL,
    /** 锐利 1dp 顶线控制台底栏 + 顶部 2dp 强调条（LINEAR_STUDIO） */
    HAIRLINE_CONSOLE,
}

/**
 * 随 [ThemeStyle] 变化的圆角档；间距/触控节奏按风格度量放在 [MaaStyleTokens]
 * Semi 档位对应官方 token：small→button/inner，medium→card，large→large
 *
 * [navPill] 独立于 M3 `Shapes`：避免把大胶囊半径经 `Shapes.extraLarge` 漏进对话框把它压成椭圆
 */
@Immutable
data class MaaRadii(
    val card: Dp,
    val button: Dp,
    val inner: Dp,
    /** 分段按钮相邻侧；比 [inner] 更收 */
    val segment: Dp,
    /** 大容器（sheet / 对话框 / 大面板）；Semi 的 border-radius-large */
    val large: Dp = card,
    /** 底栏指示胶囊 / 悬浮 dock 圆角 */
    val navPill: Dp = button,
)

/**
 * 随 [ThemeStyle] 变化的表面、间距与物理动效度量
 *
 * - DEFAULT：暖石蓝 + 略圆 + 卡片 1dp 轻投影
 * - SEMI_DESIGN：对齐 Semi Design token（small 3 / medium 6 / large 12），0 投影靠描边分层
 * - APPLE_HIG：苹果风大圆角 + 0.5dp 极细描边 + 悬浮胶囊底栏 + 临界阻尼弹簧
 * - MATERIAL_EXPRESSIVE：无框色阶分层（tonal elevation）+ 胶囊按钮与底栏 + 轻弹反馈
 * - LINEAR_STUDIO：精密高密度锐利 1dp 描边 + 控制台底栏 + 等宽数字 + 干脆回弹
 */
@Immutable
data class MaaStyleTokens(
    val radii: MaaRadii,
    val cardElevation: Dp,
    val dragElevation: Dp = 6.dp,
    val cardInnerPadding: Dp = 16.dp,
    val navBarStyle: MaaNavBarStyle = MaaNavBarStyle.CLASSIC_FLAT,
    val cardBorderWidth: Dp = MaaDesignTokens.Separator.thickness,
    val cardBorderAlpha: Float = 1f,
    val useTonalElevationOnly: Boolean = false,
    val cardPaddingHorizontal: Dp = cardInnerPadding,
    val cardPaddingVertical: Dp = cardInnerPadding,
    val sectionSpacing: Dp = MaaDesignTokens.Spacing.md,
    val pressScale: Float = 0.97f,
    val springDamping: Float = 1f,
    val springStiffness: Float = 460f,
    val useTabularFigures: Boolean = false,
    val showSheetHandle: Boolean = false,
)

val DefaultStyleTokens = MaaStyleTokens(
    radii = MaaRadii(
        card = 12.dp,
        button = 10.dp,
        inner = 8.dp,
        segment = 4.dp,
        large = 12.dp,
        navPill = 10.dp,
    ),
    cardElevation = 1.dp,
    navBarStyle = MaaNavBarStyle.CLASSIC_FLAT,
    cardBorderWidth = MaaDesignTokens.Separator.thickness,
    cardBorderAlpha = 1f,
    useTonalElevationOnly = false,
    cardPaddingHorizontal = 16.dp,
    cardPaddingVertical = 16.dp,
    sectionSpacing = MaaDesignTokens.Spacing.md,
    pressScale = 0.97f,
    springDamping = 1.0f,
    springStiffness = 460f,
    useTabularFigures = false,
    showSheetHandle = false,
)

/**
 * Semi Design 默认主题圆角（@douyinfe/semi-theme-default global.scss）
 * small=3 控件/chip；medium=6 菜单与卡片面；large=12 大容器
 * elevation 0 = 平面优先，层级靠 outline + surface 底色
 */
val SemiStyleTokens = MaaStyleTokens(
    radii = MaaRadii(
        card = 6.dp,
        button = 3.dp,
        inner = 3.dp,
        segment = 2.dp,
        large = 12.dp,
        navPill = 4.dp,
    ),
    cardElevation = 0.dp,
    navBarStyle = MaaNavBarStyle.CLASSIC_FLAT,
    cardBorderWidth = MaaDesignTokens.Separator.thickness,
    cardBorderAlpha = 1f,
    useTonalElevationOnly = false,
    cardPaddingHorizontal = 16.dp,
    cardPaddingVertical = 14.dp,
    sectionSpacing = MaaDesignTokens.Spacing.md,
    pressScale = 0.978f,
    springDamping = 1.0f,
    springStiffness = 500f,
    useTabularFigures = false,
    showSheetHandle = false,
)

/** Apple HIG / Cupertino 极简液态风：大方圆角、极细描边、舒展留白、悬浮胶囊底栏 */
val AppleHigStyleTokens = MaaStyleTokens(
    radii = MaaRadii(
        card = 20.dp,
        button = 14.dp,
        inner = 12.dp,
        segment = 10.dp,
        large = 24.dp,
        navPill = 999.dp,
    ),
    cardElevation = 0.dp,
    dragElevation = 8.dp,
    cardInnerPadding = 18.dp,
    navBarStyle = MaaNavBarStyle.FLOATING_CAPSULE,
    cardBorderWidth = 0.5.dp,
    cardBorderAlpha = 0.45f,
    useTonalElevationOnly = false,
    cardPaddingHorizontal = 18.dp,
    cardPaddingVertical = 16.dp,
    sectionSpacing = 16.dp,
    pressScale = 0.972f,
    springDamping = 1.0f,
    springStiffness = 420f,
    useTabularFigures = false,
    showSheetHandle = true,
)

/** Material Expressive 质感跃动风：无硬框线纯色阶分层、饱满胶囊圆角与受控轻弹 */
val MaterialExpressiveStyleTokens = MaaStyleTokens(
    radii = MaaRadii(
        card = 22.dp,
        button = 24.dp,
        inner = 14.dp,
        segment = 16.dp,
        large = 28.dp,
        navPill = 999.dp,
    ),
    cardElevation = 0.dp,
    dragElevation = 6.dp,
    cardInnerPadding = 18.dp,
    navBarStyle = MaaNavBarStyle.EXPRESSIVE_PILL,
    cardBorderWidth = 0.dp,
    cardBorderAlpha = 0f,
    useTonalElevationOnly = true,
    cardPaddingHorizontal = 18.dp,
    cardPaddingVertical = 16.dp,
    sectionSpacing = 14.dp,
    pressScale = 0.968f,
    springDamping = 0.82f,
    springStiffness = 380f,
    useTabularFigures = false,
    showSheetHandle = true,
)

/** Precision Studio 精密工坊风：高密度紧凑节奏、1dp 锐利框线、等宽数字与干脆阻尼 */
val LinearStudioStyleTokens = MaaStyleTokens(
    radii = MaaRadii(
        card = 10.dp,
        button = 8.dp,
        inner = 6.dp,
        segment = 6.dp,
        large = 14.dp,
        navPill = 8.dp,
    ),
    cardElevation = 0.dp,
    dragElevation = 4.dp,
    cardInnerPadding = 14.dp,
    navBarStyle = MaaNavBarStyle.HAIRLINE_CONSOLE,
    cardBorderWidth = 1.dp,
    cardBorderAlpha = 0.85f,
    useTonalElevationOnly = false,
    cardPaddingHorizontal = 14.dp,
    cardPaddingVertical = 12.dp,
    sectionSpacing = 10.dp,
    pressScale = 0.988f,
    springDamping = 1.0f,
    springStiffness = 560f,
    useTabularFigures = true,
    showSheetHandle = true,
)

fun styleTokensOf(style: ThemeStyle): MaaStyleTokens = when (style) {
    ThemeStyle.DEFAULT -> DefaultStyleTokens
    ThemeStyle.SEMI_DESIGN -> SemiStyleTokens
    ThemeStyle.APPLE_HIG -> AppleHigStyleTokens
    ThemeStyle.MATERIAL_EXPRESSIVE -> MaterialExpressiveStyleTokens
    ThemeStyle.LINEAR_STUDIO -> LinearStudioStyleTokens
}
