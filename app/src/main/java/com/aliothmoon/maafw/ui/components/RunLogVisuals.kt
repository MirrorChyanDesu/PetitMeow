package com.aliothmoon.maafw.ui.components

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import androidx.annotation.StringRes
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawWithCache
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.RectangleShape
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.i18n.UiText
import com.aliothmoon.maafw.i18n.asString
import com.aliothmoon.maafw.runner.DEFAULT_MAX_HIGHLIGHTS
import com.aliothmoon.maafw.runner.LogChannel
import com.aliothmoon.maafw.runner.RunLogKind
import com.aliothmoon.maafw.runner.RunLogTaskStatus
import com.aliothmoon.maafw.runner.computeMatchRanges
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaIcons
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.theme.MaaTone
import com.aliothmoon.maafw.theme.cardBorderOf
import com.aliothmoon.maafw.theme.cardContainerColorOf

/**
 * 分级配色，对齐桌面端 MXU 的 `getLogColor`
 *
 * 运行日志面板与历史详情页共用一份：同一档在两处不同色，用户会以为是两种东西
 */
@Composable
fun runLogColor(kind: RunLogKind): Color = when (kind) {
    RunLogKind.Success -> MaaTheme.palette.success.content
    RunLogKind.Warning -> MaaTheme.palette.warning.content
    RunLogKind.Error -> MaterialTheme.colorScheme.error
    RunLogKind.Info -> MaterialTheme.colorScheme.primary
    // PI 作者写给用户的那条，颜色要压得住满屏灰字
    RunLogKind.Focus -> MaterialTheme.colorScheme.onSurface
    // stderr 上多半是 traceback 或加载器警告，切到「全部」时要能一眼挑出来
    RunLogKind.AgentError -> MaterialTheme.colorScheme.error
    RunLogKind.Agent, RunLogKind.Verbose -> MaterialTheme.colorScheme.onSurfaceVariant
}

/** 左侧 2.5dp 级别色条配色；错误色取 M3 error（MaaPalette 无 error 槽） */
@Composable
fun runLogAccentColor(kind: RunLogKind): Color = when (kind) {
    RunLogKind.Error, RunLogKind.AgentError -> MaterialTheme.colorScheme.error
    RunLogKind.Warning -> MaaTheme.palette.warning.content
    RunLogKind.Success -> MaaTheme.palette.success.content
    RunLogKind.Info, RunLogKind.Focus -> MaaTheme.palette.info.content
    RunLogKind.Agent, RunLogKind.Verbose -> MaaTheme.palette.neutral.content.copy(alpha = 0.45f)
}

/** 左侧 2.5dp 级别强调条，直接绘制在行背景上避免额外子布局测量 */
fun Modifier.runLogSeverityGutter(
    color: Color,
    width: Dp = 2.5.dp,
    insetVertical: Dp = 1.dp,
): Modifier = drawWithCache {
    val barWidth = width.toPx()
    val inset = insetVertical.toPx()
    val radius = barWidth / 2f
    onDrawBehind {
        val barHeight = (size.height - inset * 2f).coerceAtLeast(barWidth)
        drawRoundRect(
            color = color,
            topLeft = Offset(0f, inset),
            size = Size(barWidth, barHeight),
            cornerRadius = CornerRadius(radius, radius),
        )
    }
}

@Composable
fun runLogChannelTone(channel: LogChannel): MaaTone = when (channel) {
    LogChannel.AGENT -> MaaTheme.palette.violet
    LogChannel.NAV -> MaaTheme.palette.info
    LogChannel.VISION -> MaaTheme.palette.success
    LogChannel.FRAMEWORK -> MaaTheme.palette.warning
    LogChannel.APP -> MaaTone(
        content = MaterialTheme.colorScheme.primary,
        container = MaterialTheme.colorScheme.primaryContainer,
    )
    LogChannel.SYSTEM -> MaaTheme.palette.neutral
}

@StringRes
fun LogChannel.shortLabelRes(): Int = when (this) {
    LogChannel.AGENT -> R.string.log_console_channel_agent
    LogChannel.NAV -> R.string.log_console_channel_nav
    LogChannel.VISION -> R.string.log_console_channel_vision
    LogChannel.FRAMEWORK -> R.string.log_console_channel_framework
    LogChannel.APP -> R.string.log_console_channel_app
    LogChannel.SYSTEM -> R.string.log_console_channel_system
}

/** 紧凑等宽通道徽章（`AGENT` / `NAV` / `VISION` / `FW` / `APP` / `SYS`） */
@Composable
fun LogChannelBadge(
    channel: LogChannel,
    modifier: Modifier = Modifier,
    compact: Boolean = false,
) {
    val tone = runLogChannelTone(channel)
    Surface(
        modifier = modifier,
        shape = RoundedCornerShape(MaaTheme.style.radii.inner.coerceAtMost(4.dp)),
        color = tone.container.copy(alpha = 0.65f),
    ) {
        Text(
            text = stringResource(channel.shortLabelRes()),
            style = MaterialTheme.typography.labelSmall.copy(
                fontFamily = FontFamily.Monospace,
                fontSize = if (compact) 8.5.sp else 9.sp,
                lineHeight = if (compact) 11.sp else 12.sp,
                fontWeight = FontWeight.SemiBold,
                fontFeatureSettings = "tnum",
            ),
            color = tone.content,
            maxLines = 1,
            modifier = Modifier.padding(
                horizontal = if (compact) 3.dp else 4.dp,
                vertical = if (compact) 0.5.dp else 1.dp,
            ),
        )
    }
}

/**
 * 在保留原有 ANSI 颜色 span 的前提下叠加关键词/正则命中高亮；
 * 单行命中数由 [maxMatches] 封顶，保证高频滚动流畅。
 */
fun applySearchHighlights(
    source: AnnotatedString,
    query: String,
    useRegex: Boolean,
    compiledRegex: Regex?,
    highlightBg: Color,
    highlightFg: Color,
    maxMatches: Int = DEFAULT_MAX_HIGHLIGHTS,
): AnnotatedString {
    if (source.isEmpty() || query.isBlank()) return source
    if (useRegex && compiledRegex == null) return source
    val ranges = computeMatchRanges(source.text, query, useRegex, compiledRegex, maxMatches)
    if (ranges.isEmpty()) return source
    val markStyle = SpanStyle(
        background = highlightBg,
        color = highlightFg,
        fontWeight = FontWeight.SemiBold,
    )
    return buildAnnotatedString {
        append(source)
        for (range in ranges) {
            addStyle(markStyle, range.first, range.last + 1)
        }
    }
}

/** 写入系统剪贴板；调用方必须先通过脱敏格式化器处理文本，严禁传入未脱敏原文 */
fun copyRedactedTextToClipboard(
    context: Context,
    text: String,
    label: String = "PetitMeow Redacted Logs",
) {
    context.getSystemService(ClipboardManager::class.java)
        ?.setPrimaryClip(ClipData.newPlainText(label, text))
}

/**
 * 等级只靠颜色表达，读屏要补一个前缀；与 [runLogColor] 同口径，标成错误色的两档都算错误
 *
 * 面板级解析一次传给各行：长列表不在每行调 stringResource
 */
@Immutable
class RunLogLevelPrefixes(private val warning: String, private val error: String) {

    /** null 表示照读正文 */
    fun describe(kind: RunLogKind, body: String): String? = template(kind)?.format(body)

    internal fun marks(kind: RunLogKind): Boolean = template(kind) != null

    private fun template(kind: RunLogKind): String? = when (kind) {
        RunLogKind.Warning -> warning
        RunLogKind.Error, RunLogKind.AgentError -> error
        else -> null
    }
}

@Composable
fun rememberRunLogLevelPrefixes(): RunLogLevelPrefixes {
    val warning = stringResource(R.string.run_log_a11y_warning)
    val error = stringResource(R.string.run_log_a11y_error)
    return remember(warning, error) { RunLogLevelPrefixes(warning, error) }
}

/** 告警与错误行读成「警告：正文」；描述只在读屏取语义时才拼 */
fun Modifier.runLogLevelSemantics(prefixes: RunLogLevelPrefixes, kind: RunLogKind, body: String): Modifier =
    if (!prefixes.marks(kind)) {
        this
    } else {
        semantics(mergeDescendants = true) {
            prefixes.describe(kind, body)?.let { contentDescription = it }
        }
    }

/**
 * 任务卡的配色与四种分段形状
 *
 * 一张卡拆成表头与逐行几个 LazyColumn 项：整张卡做成一项的话，跑着的那组几百行会一次全组合，
 * 跟随贴底也只能贴到卡顶
 */
@Immutable
class RunLogCardStyle(
    val fill: Color,
    val outline: Color,
    val radius: Dp,
    val border: BorderStroke? = BorderStroke(MaaDesignTokens.Separator.thickness, outline),
) {
    internal val single: Shape = RoundedCornerShape(radius)
    internal val top: Shape = RoundedCornerShape(topStart = radius, topEnd = radius)
    internal val bottom: Shape = RoundedCornerShape(bottomStart = radius, bottomEnd = radius)
    internal val middle: Shape = RectangleShape
}

@Composable
fun rememberRunLogCardStyle(): RunLogCardStyle {
    val scheme = MaterialTheme.colorScheme
    val style = MaaTheme.style
    val fill = cardContainerColorOf(scheme, style)
    val border = cardBorderOf(scheme, style)
    val radius = style.radii.card
    return remember(fill, border, radius, scheme.outline) {
        RunLogCardStyle(
            fill = fill,
            outline = scheme.outline,
            radius = radius,
            border = border,
        )
    }
}

/**
 * 任务卡的一截：首截上方留组间距，首尾两截带圆角
 *
 * 底色与描边统一走 [cardContainerColorOf] / [cardBorderOf]（与 [MaaCard] 同口径）：
 * `MATERIAL_EXPRESSIVE` 在亮/暗态保持无框 tonal 分层、`PureDark` 抬升至 `surfaceContainer`，
 * `LINEAR_STUDIO` 呈现 `1.dp` 描边；中间几截的上下边伸到项外被裁掉，同组的行之间不出横线
 */
fun Modifier.runLogCardSegment(style: RunLogCardStyle, first: Boolean, last: Boolean): Modifier {
    val shape = when {
        first && last -> style.single
        first -> style.top
        last -> style.bottom
        else -> style.middle
    }
    val border = style.border
    val base = fillMaxWidth()
        .then(if (first) Modifier.padding(top = MaaDesignTokens.Spacing.sm) else Modifier)
        .clip(shape)
        .background(style.fill)
    if (border == null) return base
    return base.drawWithCache {
        val stroke = border.width.toPx()
        val radius = style.radius.toPx()
        val top = if (first) stroke / 2f else -radius * 2f
        val bottom = if (last) size.height - stroke / 2f else size.height + radius * 2f
        val corner = (radius - stroke / 2f).coerceAtLeast(0f)
        onDrawBehind {
            drawRoundRect(
                brush = border.brush,
                topLeft = Offset(stroke / 2f, top),
                size = Size(size.width - stroke, bottom - top),
                cornerRadius = CornerRadius(corner),
                style = Stroke(stroke),
            )
        }
    }
}

/**
 * 一行日志的外框：卡里的行是卡的中间或末截，卡外的（无标题组）照旧平铺
 *
 * 行距落在每行的下内边距上，不用 LazyColumn 的 spacedBy：那会在卡的两截之间切出缝
 */
fun Modifier.runLogLineFrame(style: RunLogCardStyle, inCard: Boolean, last: Boolean): Modifier =
    if (inCard) {
        runLogCardSegment(style, first = false, last = last)
            .padding(
                start = MaaDesignTokens.Spacing.md,
                end = MaaDesignTokens.Spacing.md,
                bottom = if (last) MaaDesignTokens.Spacing.sm else MaaDesignTokens.Spacing.xxs,
            )
    } else {
        padding(bottom = MaaDesignTokens.Spacing.xxs)
    }

/**
 * 任务卡的表头：状态、任务名、警告数、用时与展开箭头
 *
 * 运行日志面板与历史详情共用；整行一个读屏焦点，读成「任务名, 状态, 用时, n 条警告」
 */
@Composable
fun MaaRunLogTaskHeader(
    title: String,
    status: RunLogTaskStatus,
    elapsed: UiText?,
    warnings: Int,
    expanded: Boolean,
    /** 组里没有行时不可点，也不画箭头 */
    expandable: Boolean,
    style: RunLogCardStyle,
    /** 收起或组里没有行时表头就是整张卡，要画出底边 */
    closesCard: Boolean,
    onToggle: () -> Unit,
) {
    val statusLabel = stringResource(status.labelRes())
    val elapsedText = elapsed?.asString()
    val warningsLabel = if (warnings > 0) {
        pluralStringResource(R.plurals.run_log_group_warnings, warnings, warnings)
    } else {
        null
    }
    val stateLabel = stringResource(if (expanded) R.string.run_log_group_expanded else R.string.run_log_group_collapsed)
    val actionLabel = stringResource(if (expanded) R.string.common_collapse_action else R.string.common_expand_action)

    Row(
        modifier = Modifier
            .runLogCardSegment(style, first = true, last = closesCard)
            // 排在点击之前：同一节点上内层的语义先算，到这里被整份清掉重设，onClick 由这里带上「展开 / 收起」标签
            .clearAndSetSemantics {
                contentDescription = listOfNotNull(title, statusLabel, elapsedText, warningsLabel).joinToString(", ")
                if (expandable) {
                    role = Role.Button
                    stateDescription = stateLabel
                    onClick(actionLabel) {
                        onToggle()
                        true
                    }
                }
            }
            .then(if (expandable) Modifier.maaClickable(pressScale = false, onClick = onToggle) else Modifier)
            .padding(horizontal = MaaDesignTokens.Spacing.md, vertical = MaaDesignTokens.Spacing.sm),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
    ) {
        RunLogTaskStatusIcon(status)
        // 任务名按自身宽度先排、超长截断，警告数紧跟其后；剩下的空白归这一段，用时与箭头靠右
        Row(
            modifier = Modifier.weight(1f),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            Text(
                text = title,
                style = MaterialTheme.typography.titleSmall,
                color = MaterialTheme.colorScheme.onSurface,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f, fill = false),
            )
            if (warnings > 0) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xxs),
                ) {
                    Icon(
                        imageVector = MaaIcons.Warning,
                        contentDescription = null,
                        tint = MaaTheme.palette.warning.content,
                        modifier = Modifier.size(MaaDesignTokens.IconSize.xs),
                    )
                    Text(
                        text = warnings.toString(),
                        style = MaterialTheme.typography.labelSmall,
                        color = MaaTheme.palette.warning.content,
                    )
                }
            }
        }
        if (elapsedText != null) {
            Text(
                text = elapsedText,
                style = MaterialTheme.typography.labelSmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
            )
        }
        if (expandable) MaaExpandChevron(expanded)
    }
}

@Composable
private fun RunLogTaskStatusIcon(status: RunLogTaskStatus) {
    val modifier = Modifier.size(MaaDesignTokens.IconSize.sm)
    when (status) {
        RunLogTaskStatus.Running -> CircularProgressIndicator(
            modifier = modifier,
            strokeWidth = MaaDesignTokens.Border.spinner,
        )

        RunLogTaskStatus.Succeeded -> Icon(
            imageVector = MaaIcons.Check,
            contentDescription = null,
            tint = MaaTheme.palette.success.content,
            modifier = modifier,
        )

        RunLogTaskStatus.Failed -> Icon(
            imageVector = MaaIcons.Error,
            contentDescription = null,
            tint = MaterialTheme.colorScheme.error,
            modifier = modifier,
        )

        RunLogTaskStatus.Interrupted -> Icon(
            imageVector = MaaIcons.Skipped,
            contentDescription = null,
            tint = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = modifier,
        )
    }
}

private fun RunLogTaskStatus.labelRes(): Int = when (this) {
    RunLogTaskStatus.Running -> R.string.run_log_group_running
    RunLogTaskStatus.Succeeded -> R.string.run_log_group_succeeded
    RunLogTaskStatus.Failed -> R.string.run_log_group_failed
    RunLogTaskStatus.Interrupted -> R.string.run_log_group_interrupted
}
