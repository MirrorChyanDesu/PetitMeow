package com.aliothmoon.maafw.ui.components

import android.content.Context
import android.content.Intent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.tween
import androidx.compose.animation.expandVertically
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.systemBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.LinkAnnotation
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.TextLinkStyles
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextDecoration
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.text.withLink
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.core.net.toUri
import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.constant.AppPaths
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaIcons
import com.aliothmoon.maafw.theme.OpaqueTheme
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.withContext
import timber.log.Timber
import java.io.File

// 参照 MAA 居中公告弹窗规格独立定档，不复用 12.dp 的 MaaRadii.large 以保留大圆角浮层观感
private val DialogCornerRadius = 24.dp
private val DialogHorizontalPadding = 22.dp
private val DialogVerticalPadding = 22.dp
private val DialogMaxWidth = 420.dp
private const val DialogWidthFraction = 0.88f
private const val DialogMaxHeightFraction = 0.78f
private val DialogMinHeight = 260.dp

private val PillCornerRadius = 11.dp
private val PillHeight = 34.dp
private val PillMaxWidth = 220.dp
private val ConfirmButtonHeight = 46.dp
private val ConfirmButtonCorner = 13.dp
private val CheckboxBoxSize = 20.dp
private val CheckboxCorner = 4.dp

private const val NoticeEnterDurationMs = 160
private const val NoticeScrimAlpha = 0.68f
private const val ScrollbarMinThumbDp = 24f

private const val ASSET_LEGAL_DIR = "legal"
private const val FILE_LICENSE = "LICENSE"
private const val FILE_THIRD_PARTY = "THIRD_PARTY_NOTICES.md"

internal data class NoticeDialogTab(
    val id: String,
    val label: String,
    val showUnreadDot: Boolean = false,
)

/**
 * 居中悬浮大圆角公告弹窗：用于首启欢迎公告与「设置 → 关于 → 查看欢迎信息」。
 *
 * - 纯原生 Compose `LazyColumn` 排版（无 WebView），按 `##` / `###` 自动切分胶囊标签；
 * - [showDontShowAgain] 为 true 时展示「下次公告更新前不再显示」复选框，内容可滚动且未滑到底部时灰显锁定；
 * - 勾选后点确认触发 [onDontShowAgain]，未勾选点确认或点遮罩/返回键触发 [onDismiss]。
 */
@Composable
fun MaaAnnouncementDialog(
    title: String,
    bodies: List<String>,
    onDismiss: () -> Unit,
    showDontShowAgain: Boolean = false,
    requireScrollToUnlock: Boolean = showDontShowAgain,
    hasUnreadIndicator: Boolean = showDontShowAgain,
    onDontShowAgain: () -> Unit = onDismiss,
) {
    if (bodies.isEmpty()) return

    val context = LocalContext.current
    val allLabel = stringResource(R.string.notice_dialog_all_announcements)
    val sections = remember(bodies) { parseAnnouncementSections(bodies) }
    val titledIndices = remember(sections) {
        sections.mapIndexedNotNull { idx, section -> if (section.title != null) idx else null }
    }

    var selectedTab by remember(bodies) { mutableIntStateOf(0) }
    var seenTabs by remember(bodies) { mutableStateOf(emptySet<Int>()) }
    var readSectionIndices by remember(bodies) { mutableStateOf(emptySet<Int>()) }
    var allContentRead by remember(bodies, requireScrollToUnlock) { mutableStateOf(!requireScrollToUnlock) }
    var dontShowChecked by remember(bodies) { mutableStateOf(false) }

    val tabs = remember(sections, titledIndices, allLabel, hasUnreadIndicator, seenTabs) {
        buildList {
            add(NoticeDialogTab(id = "all", label = allLabel))
            titledIndices.forEachIndexed { pos, secIdx ->
                val tabIdx = pos + 1
                val label = sections[secIdx].pillLabel ?: sections[secIdx].title.orEmpty()
                add(
                    NoticeDialogTab(
                        id = "sec_$secIdx",
                        label = label,
                        showUnreadDot = hasUnreadIndicator && tabIdx !in seenTabs,
                    ),
                )
            }
        }
    }

    val safeSelectedTab = selectedTab.coerceIn(0, tabs.lastIndex)
    val visibleSections = remember(sections, titledIndices, safeSelectedTab) {
        if (safeSelectedTab == 0) {
            sections
        } else {
            val secIdx = titledIndices.getOrNull(safeSelectedTab - 1)
            if (secIdx != null) listOf(sections[secIdx]) else sections
        }
    }
    val renderItems = remember(visibleSections) { buildAnnouncementItems(visibleSections) }
    val listState = rememberLazyListState()

    // 切换标签时先复位滚动再监听触底，避免上一标签的滚动位置误解锁当前标签
    LaunchedEffect(safeSelectedTab, renderItems, requireScrollToUnlock) {
        listState.scrollToItem(0)
        if (!requireScrollToUnlock || allContentRead) return@LaunchedEffect
        snapshotFlow {
            val info = listState.layoutInfo
            val total = info.totalItemsCount
            val lastVisible = info.visibleItemsInfo.lastOrNull()?.index ?: -1
            total > 0 && lastVisible >= total - 1 && !listState.canScrollForward
        }
            .distinctUntilChanged()
            .collect { reachedBottom ->
                if (!reachedBottom) return@collect
                if (safeSelectedTab == 0) {
                    allContentRead = true
                } else {
                    val secIdx = titledIndices.getOrNull(safeSelectedTab - 1)
                    if (secIdx != null) {
                        val updated = readSectionIndices + secIdx
                        readSectionIndices = updated
                        if (titledIndices.all { it in updated }) {
                            allContentRead = true
                        }
                    }
                }
            }
    }

    val checkboxEnabled = !requireScrollToUnlock || allContentRead

    MaaFloatingNoticeDialog(
        title = title,
        icon = MaaIcons.Announcement,
        tabs = tabs,
        selectedTabIndex = safeSelectedTab,
        onSelectTab = { index ->
            selectedTab = index
            if (index > 0) seenTabs = seenTabs + index
        },
        confirmText = stringResource(R.string.notice_dialog_confirm),
        onConfirm = {
            if (showDontShowAgain && checkboxEnabled && dontShowChecked) {
                onDontShowAgain()
            } else {
                onDismiss()
            }
        },
        onDismissRequest = onDismiss,
        showDontShowAgain = showDontShowAgain,
        dontShowAgainChecked = dontShowChecked,
        dontShowAgainEnabled = checkboxEnabled,
        onDontShowAgainChange = { dontShowChecked = it },
        dontShowAgainHint = stringResource(R.string.notice_dialog_read_to_bottom_hint),
    ) {
        val bodyStyle = MaterialTheme.typography.bodyMedium.copy(
            fontSize = 15.sp,
            lineHeight = 24.sp,
        )
        val bodyColor = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.90f)
        val dividerColor = noticeSubtleDividerColor()

        LazyColumn(
            state = listState,
            modifier = Modifier
                .fillMaxWidth()
                .weight(1f, fill = false)
                .noticeLazyScrollbar(listState),
            verticalArrangement = Arrangement.spacedBy(14.dp),
            contentPadding = PaddingValues(end = 6.dp, bottom = 4.dp),
        ) {
            itemsIndexed(
                items = renderItems,
                key = { idx, _ -> "${safeSelectedTab}_$idx" },
            ) { _, item ->
                when (item) {
                    is AnnouncementRenderItem.SectionTitle -> SelectionContainer {
                        Text(
                            text = buildNoticeInlineText(
                                text = item.title,
                                primaryColor = MaterialTheme.colorScheme.primary,
                                codeBgColor = MaterialTheme.colorScheme.surfaceContainerHighest,
                                boldColor = MaterialTheme.colorScheme.onSurface,
                                highlightDates = false,
                                onExternalUrl = { context.openExternalUrlSafe(it) },
                            ),
                            style = MaterialTheme.typography.titleMedium.copy(
                                fontSize = 19.sp,
                                lineHeight = 26.sp,
                                fontWeight = FontWeight.Bold,
                            ),
                            color = MaterialTheme.colorScheme.onSurface,
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(top = if (item.isFirst) 0.dp else 4.dp),
                        )
                    }

                    AnnouncementRenderItem.SectionDivider -> Box(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(vertical = 2.dp)
                            .height(1.dp)
                            .background(dividerColor),
                    )

                    is AnnouncementRenderItem.Block -> NoticeMarkdownBlockView(
                        block = item.block,
                        bodyStyle = bodyStyle,
                        bodyColor = bodyColor,
                        highlightDates = true,
                        onExternalUrl = { context.openExternalUrlSafe(it) },
                    )
                }
            }
        }
    }
}

private sealed interface AnnouncementRenderItem {
    data class SectionTitle(val title: String, val isFirst: Boolean) : AnnouncementRenderItem
    data object SectionDivider : AnnouncementRenderItem
    data class Block(val block: NoticeBlock) : AnnouncementRenderItem
}

private fun buildAnnouncementItems(sections: List<AnnouncementSection>): List<AnnouncementRenderItem> {
    val out = mutableListOf<AnnouncementRenderItem>()
    sections.forEachIndexed { index, section ->
        if (index > 0 && (section.title != null || sections[index - 1].title != null)) {
            out += AnnouncementRenderItem.SectionDivider
        }
        section.title?.let { out += AnnouncementRenderItem.SectionTitle(it, isFirst = index == 0) }
        parseNoticeMarkdownBlocks(section.body).forEach { block ->
            out += AnnouncementRenderItem.Block(block)
        }
    }
    return out
}

private sealed interface LegalDocState {
    data object Loading : LegalDocState
    data class Loaded(
        val agplParagraphs: List<LicenseParagraph>,
        val agplLineCount: Int,
        val isAgplV3: Boolean,
        val thirdPartyBlocks: List<NoticeBlock>,
    ) : LegalDocState
}

/**
 * 居中悬浮开源许可弹窗：复用 [MaaFloatingNoticeDialog]，提供「AGPL-3.0-only 全文」与「第三方许可」双标签。
 *
 * 完整 661 行原文在 `MaaDispatchers.IO` 异步读盘并按段落切分到原生 `LazyColumn` + `SelectionContainer`，
 * 优先读取 PI 解包目录副本，缺失时自动回退到 APK 内置 `assets/legal/` 兜底副本。
 */
@Composable
fun MaaLicenseDialog(
    onDismiss: () -> Unit,
    fallbackLicense: String? = null,
    title: String = stringResource(R.string.settings_about_license),
) {
    val context = LocalContext.current
    val tabAgpl = stringResource(R.string.notice_dialog_license_tab_agpl)
    val tabThirdParty = stringResource(R.string.notice_dialog_license_tab_third_party)
    val tabs = remember(tabAgpl, tabThirdParty) {
        listOf(
            NoticeDialogTab(id = "agpl", label = tabAgpl),
            NoticeDialogTab(id = "third_party", label = tabThirdParty),
        )
    }

    var selectedTab by remember { mutableIntStateOf(0) }
    var docState by remember(fallbackLicense) { mutableStateOf<LegalDocState>(LegalDocState.Loading) }
    val agplListState = rememberLazyListState()
    val thirdPartyListState = rememberLazyListState()

    LaunchedEffect(fallbackLicense) {
        docState = LegalDocState.Loading
        docState = withContext(MaaDispatchers.IO) {
            val agplRaw = readLegalDocument(context, FILE_LICENSE)
                ?: fallbackLicense?.takeIf(String::isNotBlank)
            val thirdPartyRaw = readLegalDocument(context, FILE_THIRD_PARTY)
            LegalDocState.Loaded(
                agplParagraphs = agplRaw?.let(::parseLicenseParagraphs).orEmpty(),
                agplLineCount = agplRaw?.let(::countExactLines) ?: 0,
                isAgplV3 = agplRaw?.let(::isAgplV3FullText) == true,
                thirdPartyBlocks = thirdPartyRaw?.let(::parseNoticeMarkdownBlocks).orEmpty(),
            )
        }
    }

    MaaFloatingNoticeDialog(
        title = title,
        icon = MaaIcons.License,
        tabs = tabs,
        selectedTabIndex = selectedTab,
        onSelectTab = { selectedTab = it },
        confirmText = stringResource(R.string.notice_dialog_confirm),
        onConfirm = onDismiss,
        onDismissRequest = onDismiss,
    ) {
        when (val current = docState) {
            LegalDocState.Loading -> Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .heightIn(min = 180.dp)
                    .padding(vertical = 32.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(12.dp, Alignment.CenterVertically),
            ) {
                CircularProgressIndicator(
                    modifier = Modifier.size(28.dp),
                    strokeWidth = MaaDesignTokens.Border.spinner,
                )
                Text(
                    text = stringResource(R.string.notice_dialog_loading),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }

            is LegalDocState.Loaded -> {
                if (selectedTab == 0) {
                    AgplLicenseBody(
                        paragraphs = current.agplParagraphs,
                        lineCount = current.agplLineCount,
                        isAgplV3 = current.isAgplV3,
                        listState = agplListState,
                        modifier = Modifier
                            .fillMaxWidth()
                            .weight(1f, fill = false),
                        onExternalUrl = { context.openExternalUrlSafe(it) },
                    )
                } else {
                    ThirdPartyNoticesBody(
                        blocks = current.thirdPartyBlocks,
                        listState = thirdPartyListState,
                        modifier = Modifier
                            .fillMaxWidth()
                            .weight(1f, fill = false),
                        onOpenLicenseTab = { selectedTab = 0 },
                        onExternalUrl = { context.openExternalUrlSafe(it) },
                    )
                }
            }
        }
    }
}

@Composable
private fun AgplLicenseBody(
    paragraphs: List<LicenseParagraph>,
    lineCount: Int,
    isAgplV3: Boolean,
    listState: LazyListState,
    modifier: Modifier = Modifier,
    onExternalUrl: (String) -> Unit,
) {
    if (paragraphs.isEmpty()) {
        Text(
            text = stringResource(R.string.notice_dialog_license_load_failed),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = modifier.padding(vertical = 24.dp),
        )
        return
    }

    val badgeText = if (isAgplV3) {
        stringResource(R.string.notice_dialog_license_badge, lineCount)
    } else {
        stringResource(R.string.notice_dialog_license_lines_badge, lineCount)
    }
    val primaryColor = MaterialTheme.colorScheme.primary
    val codeBg = MaterialTheme.colorScheme.surfaceContainerHighest
    val onSurface = MaterialTheme.colorScheme.onSurface
    val bodyColor = onSurface.copy(alpha = 0.88f)
    val subColor = MaterialTheme.colorScheme.onSurfaceVariant

    SelectionContainer(modifier = modifier) {
        LazyColumn(
            state = listState,
            modifier = Modifier
                .fillMaxWidth()
                .noticeLazyScrollbar(listState),
            verticalArrangement = Arrangement.spacedBy(12.dp),
            contentPadding = PaddingValues(end = 8.dp, bottom = 6.dp),
        ) {
            item(key = "spdx_badge") {
                Surface(
                    shape = RoundedCornerShape(8.dp),
                    color = MaterialTheme.colorScheme.surfaceContainerHighest,
                ) {
                    Text(
                        text = badgeText,
                        style = MaterialTheme.typography.labelSmall.copy(
                            fontFamily = FontFamily.Monospace,
                            fontSize = 11.5.sp,
                            fontWeight = FontWeight.Medium,
                        ),
                        color = subColor,
                        modifier = Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                    )
                }
            }

            itemsIndexed(
                items = paragraphs,
                key = { idx, _ -> "lic_$idx" },
            ) { _, paragraph ->
                when (paragraph.kind) {
                    LicenseParagraphKind.CenteredTitle -> Text(
                        text = paragraph.text,
                        style = MaterialTheme.typography.titleSmall.copy(
                            fontSize = 14.sp,
                            lineHeight = 20.sp,
                            fontWeight = FontWeight.Bold,
                        ),
                        color = onSurface,
                        textAlign = TextAlign.Center,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(top = 6.dp, bottom = 2.dp),
                    )

                    LicenseParagraphKind.CopyrightHeader -> Text(
                        text = buildBareUrlText(paragraph.text, primaryColor, onExternalUrl),
                        style = MaterialTheme.typography.bodySmall.copy(
                            fontSize = 12.5.sp,
                            lineHeight = 19.sp,
                            fontWeight = FontWeight.Medium,
                        ),
                        color = subColor,
                        modifier = Modifier.fillMaxWidth(),
                    )

                    LicenseParagraphKind.SectionHeading -> Text(
                        text = paragraph.text,
                        style = MaterialTheme.typography.titleSmall.copy(
                            fontSize = 13.5.sp,
                            lineHeight = 20.sp,
                            fontWeight = FontWeight.SemiBold,
                        ),
                        color = onSurface,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(top = 6.dp),
                    )

                    LicenseParagraphKind.SubClause -> Text(
                        text = buildBareUrlText(paragraph.text, primaryColor, onExternalUrl),
                        style = MaterialTheme.typography.bodySmall.copy(
                            fontSize = 12.8.sp,
                            lineHeight = 20.sp,
                        ),
                        color = bodyColor,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(start = 12.dp),
                    )

                    LicenseParagraphKind.NoticeTemplate -> Surface(
                        shape = RoundedCornerShape(10.dp),
                        color = codeBg.copy(alpha = 0.55f),
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Text(
                            text = buildBareUrlText(paragraph.text, primaryColor, onExternalUrl),
                            style = MaterialTheme.typography.bodySmall.copy(
                                fontFamily = FontFamily.Monospace,
                                fontSize = 11.5.sp,
                                lineHeight = 17.5.sp,
                            ),
                            color = bodyColor,
                            modifier = Modifier.padding(horizontal = 12.dp, vertical = 10.dp),
                        )
                    }

                    LicenseParagraphKind.Body -> Text(
                        text = buildBareUrlText(paragraph.text, primaryColor, onExternalUrl),
                        style = MaterialTheme.typography.bodySmall.copy(
                            fontSize = 13.sp,
                            lineHeight = 20.5.sp,
                        ),
                        color = bodyColor,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            }
        }
    }
}

@Composable
private fun ThirdPartyNoticesBody(
    blocks: List<NoticeBlock>,
    listState: LazyListState,
    modifier: Modifier = Modifier,
    onOpenLicenseTab: () -> Unit,
    onExternalUrl: (String) -> Unit,
) {
    if (blocks.isEmpty()) {
        Text(
            text = stringResource(R.string.notice_dialog_third_party_load_failed),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = modifier.padding(vertical = 24.dp),
        )
        return
    }

    val bodyStyle = MaterialTheme.typography.bodySmall.copy(
        fontSize = 13.5.sp,
        lineHeight = 21.sp,
    )
    val bodyColor = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.88f)

    LazyColumn(
        state = listState,
        modifier = modifier.noticeLazyScrollbar(listState),
        verticalArrangement = Arrangement.spacedBy(12.dp),
        contentPadding = PaddingValues(end = 8.dp, bottom = 6.dp),
    ) {
        itemsIndexed(
            items = blocks,
            key = { idx, _ -> "tp_$idx" },
        ) { _, block ->
            NoticeMarkdownBlockView(
                block = block,
                bodyStyle = bodyStyle,
                bodyColor = bodyColor,
                highlightDates = false,
                onExternalUrl = onExternalUrl,
                onInternalLink = { target ->
                    if (target.equals(FILE_LICENSE, ignoreCase = true) || target == "./$FILE_LICENSE") {
                        onOpenLicenseTab()
                    }
                },
            )
        }
    }
}

/**
 * 公告与开源许可复用的居中悬浮大圆角弹窗骨架。
 *
 * 动画进度仅在 `drawBehind` / `graphicsLayer` 延迟读取，入场全程不触发重组。
 */
@Composable
internal fun MaaFloatingNoticeDialog(
    title: String,
    icon: ImageVector,
    tabs: List<NoticeDialogTab>,
    selectedTabIndex: Int,
    onSelectTab: (Int) -> Unit,
    confirmText: String,
    onConfirm: () -> Unit,
    onDismissRequest: () -> Unit,
    dismissText: String? = null,
    onDismissAction: () -> Unit = onDismissRequest,
    showDontShowAgain: Boolean = false,
    dontShowAgainChecked: Boolean = false,
    dontShowAgainEnabled: Boolean = true,
    onDontShowAgainChange: (Boolean) -> Unit = {},
    dontShowAgainHint: String? = null,
    body: @Composable ColumnScope.() -> Unit,
) {
    val progress = remember { Animatable(0f) }
    LaunchedEffect(Unit) {
        progress.animateTo(1f, tween(NoticeEnterDurationMs, easing = FastOutSlowInEasing))
    }

    OpaqueTheme {
        val colorScheme = MaterialTheme.colorScheme
        val isDark = colorScheme.surface.luminance() < 0.5f
        val cardColor = if (isDark) colorScheme.surfaceContainerHigh else colorScheme.surfaceContainerLowest
        val dividerColor = noticeSubtleDividerColor()

        Dialog(
            onDismissRequest = onDismissRequest,
            properties = DialogProperties(
                usePlatformDefaultWidth = false,
                decorFitsSystemWindows = false,
            ),
        ) {
            Box(modifier = Modifier.fillMaxSize()) {
                Box(
                    modifier = Modifier
                        .fillMaxSize()
                        .drawBehind { drawRect(Color.Black, alpha = NoticeScrimAlpha * progress.value) }
                        .pointerInput(onDismissRequest) {
                            detectTapGestures(onTap = { onDismissRequest() })
                        },
                )
                BoxWithConstraints(
                    modifier = Modifier
                        .fillMaxSize()
                        .systemBarsPadding(),
                    contentAlignment = Alignment.Center,
                ) {
                    val dialogMaxHeight = (maxHeight * DialogMaxHeightFraction).coerceAtLeast(DialogMinHeight)
                    Surface(
                        modifier = Modifier
                            .fillMaxWidth(DialogWidthFraction)
                            .widthIn(max = DialogMaxWidth)
                            .heightIn(max = dialogMaxHeight)
                            .graphicsLayer {
                                val p = progress.value
                                alpha = p
                                val s = 0.95f + 0.05f * p
                                scaleX = s
                                scaleY = s
                            },
                        shape = RoundedCornerShape(DialogCornerRadius),
                        color = cardColor,
                        tonalElevation = 0.dp,
                        shadowElevation = if (isDark) 20.dp else 16.dp,
                    ) {
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clearFocusOnBlankTap()
                                .padding(
                                    horizontal = DialogHorizontalPadding,
                                    vertical = DialogVerticalPadding,
                                ),
                        ) {
                            // 顶部标题栏：无右上角冗余 X，左图标 + 粗体大标题
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(10.dp),
                            ) {
                                Icon(
                                    imageVector = icon,
                                    contentDescription = null,
                                    tint = colorScheme.onSurfaceVariant,
                                    modifier = Modifier.size(MaaDesignTokens.IconSize.rowLeading),
                                )
                                Text(
                                    text = title,
                                    style = MaterialTheme.typography.titleLarge.copy(
                                        fontSize = 20.sp,
                                        lineHeight = 26.sp,
                                        fontWeight = FontWeight.Bold,
                                    ),
                                    color = colorScheme.onSurface,
                                    maxLines = 2,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            }

                            if (tabs.isNotEmpty()) {
                                Spacer(Modifier.height(14.dp))
                                NoticePillTabBar(
                                    tabs = tabs,
                                    selectedIndex = selectedTabIndex,
                                    isDark = isDark,
                                    onSelect = onSelectTab,
                                )
                            }

                            Spacer(Modifier.height(16.dp))
                            body()

                            Spacer(Modifier.height(14.dp))
                            Box(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .height(1.5.dp)
                                    .clip(RoundedCornerShape(1.dp))
                                    .background(dividerColor),
                            )

                            if (showDontShowAgain) {
                                Spacer(Modifier.height(12.dp))
                                DontShowAgainRow(
                                    checked = dontShowAgainChecked,
                                    enabled = dontShowAgainEnabled,
                                    hint = dontShowAgainHint,
                                    onCheckedChange = onDontShowAgainChange,
                                )
                                Spacer(Modifier.height(14.dp))
                            } else {
                                Spacer(Modifier.height(16.dp))
                            }

                            // 覆盖默认 button 圆角以匹配居中悬浮弹窗 12-14dp 视觉规格；
                            // 知情同意等需要明确拒绝入口的弹窗提供双按钮并排布局（一律走 MaaButton / MaaOutlinedButton）
                            if (dismissText != null) {
                                Row(
                                    modifier = Modifier.fillMaxWidth(),
                                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                                ) {
                                    MaaOutlinedButton(
                                        onClick = onDismissAction,
                                        shape = RoundedCornerShape(ConfirmButtonCorner),
                                        border = BorderStroke(
                                            1.dp,
                                            colorScheme.onSurfaceVariant.copy(alpha = if (isDark) 0.30f else 0.26f),
                                        ),
                                        modifier = Modifier
                                            .weight(1f)
                                            .height(ConfirmButtonHeight),
                                    ) {
                                        Text(
                                            text = dismissText,
                                            style = MaterialTheme.typography.labelLarge.copy(
                                                fontSize = 14.5.sp,
                                                fontWeight = FontWeight.Medium,
                                            ),
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis,
                                        )
                                    }
                                    MaaButton(
                                        onClick = onConfirm,
                                        shape = RoundedCornerShape(ConfirmButtonCorner),
                                        colors = ButtonDefaults.buttonColors(
                                            containerColor = colorScheme.primary,
                                            contentColor = colorScheme.onPrimary,
                                        ),
                                        modifier = Modifier
                                            .weight(1f)
                                            .height(ConfirmButtonHeight),
                                    ) {
                                        Text(
                                            text = confirmText,
                                            style = MaterialTheme.typography.labelLarge.copy(
                                                fontSize = 14.5.sp,
                                                fontWeight = FontWeight.Medium,
                                            ),
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis,
                                        )
                                    }
                                }
                            } else {
                                MaaButton(
                                    onClick = onConfirm,
                                    shape = RoundedCornerShape(ConfirmButtonCorner),
                                    colors = ButtonDefaults.buttonColors(
                                        containerColor = colorScheme.primary,
                                        contentColor = colorScheme.onPrimary,
                                    ),
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .height(ConfirmButtonHeight),
                                ) {
                                    Text(
                                        text = confirmText,
                                        style = MaterialTheme.typography.labelLarge.copy(
                                            fontSize = 15.sp,
                                            fontWeight = FontWeight.Medium,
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
}

@Composable
private fun NoticePillTabBar(
    tabs: List<NoticeDialogTab>,
    selectedIndex: Int,
    isDark: Boolean,
    onSelect: (Int) -> Unit,
) {
    val colorScheme = MaterialTheme.colorScheme
    val pillShape = RoundedCornerShape(PillCornerRadius)
    // BlueDark 的 outlineVariant 与 surfaceContainerHigh 同为 #2C2C2E，用低透明 onSurfaceVariant 保证描边在四套主题下都柔和可见
    val unselectedBorderColor = colorScheme.onSurfaceVariant.copy(alpha = if (isDark) 0.24f else 0.22f)

    Row(
        modifier = Modifier
            .fillMaxWidth()
            .horizontalScroll(rememberScrollState())
            .selectableGroup(),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        tabs.forEachIndexed { index, tab ->
            val selected = index == selectedIndex
            Surface(
                shape = pillShape,
                color = if (selected) colorScheme.surfaceContainerHighest else Color.Transparent,
                border = if (selected) null else BorderStroke(1.dp, unselectedBorderColor),
                modifier = Modifier
                    .height(PillHeight)
                    .widthIn(max = PillMaxWidth)
                    .selectable(
                        selected = selected,
                        role = Role.Tab,
                        interactionSource = null,
                        indication = MaaPressIndication(pillShape),
                        onClick = { onSelect(index) },
                    ),
            ) {
                Row(
                    modifier = Modifier.padding(horizontal = 14.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Text(
                        text = tab.label,
                        style = MaterialTheme.typography.labelLarge.copy(
                            fontSize = 13.5.sp,
                            fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                        ),
                        color = if (selected) colorScheme.onSurface else colorScheme.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    if (tab.showUnreadDot) {
                        Box(
                            modifier = Modifier
                                .size(MaaDesignTokens.IconSize.dotSm)
                                .clip(CircleShape)
                                .background(colorScheme.error),
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun DontShowAgainRow(
    checked: Boolean,
    enabled: Boolean,
    hint: String?,
    onCheckedChange: (Boolean) -> Unit,
) {
    val colorScheme = MaterialTheme.colorScheme
    val boxShape = RoundedCornerShape(CheckboxCorner)
    val rowShape = RoundedCornerShape(8.dp)

    Column(modifier = Modifier.fillMaxWidth()) {
        // 自绘 20dp 圆角方框以与底部分割线和主按钮左边严格齐平（M3 Checkbox 内置 48dp 留白会错位）
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .heightIn(min = 34.dp)
                .alpha(if (enabled) 1f else 0.48f)
                .clip(rowShape)
                .toggleable(
                    value = checked,
                    enabled = enabled,
                    role = Role.Checkbox,
                    interactionSource = null,
                    indication = MaaPressIndication(rowShape),
                    onValueChange = onCheckedChange,
                )
                .padding(vertical = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Box(
                modifier = Modifier
                    .size(CheckboxBoxSize)
                    .clip(boxShape)
                    .background(if (checked) colorScheme.primary else Color.Transparent)
                    .border(
                        width = 1.6.dp,
                        color = if (checked) colorScheme.primary else colorScheme.onSurfaceVariant,
                        shape = boxShape,
                    ),
                contentAlignment = Alignment.Center,
            ) {
                if (checked) {
                    Icon(
                        imageVector = MaaIcons.Check,
                        contentDescription = null,
                        tint = colorScheme.onPrimary,
                        modifier = Modifier.size(14.dp),
                    )
                }
            }
            Text(
                text = stringResource(R.string.notice_dialog_dont_show_again),
                style = MaterialTheme.typography.bodyMedium.copy(fontSize = 14.sp),
                color = colorScheme.onSurface,
            )
        }
        AnimatedVisibility(
            visible = !enabled && !hint.isNullOrBlank(),
            enter = fadeIn() + expandVertically(expandFrom = Alignment.Top),
            exit = fadeOut() + shrinkVertically(shrinkTowards = Alignment.Top),
        ) {
            Text(
                text = hint.orEmpty(),
                style = MaterialTheme.typography.bodySmall.copy(fontSize = 12.sp),
                color = colorScheme.onSurfaceVariant.copy(alpha = 0.78f),
                modifier = Modifier.padding(top = 2.dp),
            )
        }
    }
}

@Composable
private fun NoticeMarkdownBlockView(
    block: NoticeBlock,
    bodyStyle: TextStyle,
    bodyColor: Color,
    highlightDates: Boolean,
    onExternalUrl: (String) -> Unit,
    onInternalLink: ((String) -> Unit)? = null,
) {
    val colorScheme = MaterialTheme.colorScheme
    val primaryColor = colorScheme.primary
    val codeBg = colorScheme.surfaceContainerHighest
    val dividerColor = noticeSubtleDividerColor()

    when (block) {
        is NoticeBlock.Heading -> SelectionContainer {
            val (fontSize, lineHeight, topPad) = when (block.level) {
                1 -> Triple(19.sp, 26.sp, 2.dp)
                2 -> Triple(17.sp, 24.sp, 6.dp)
                else -> Triple(15.sp, 22.sp, 4.dp)
            }
            Text(
                text = buildNoticeInlineText(
                    text = block.text,
                    primaryColor = primaryColor,
                    codeBgColor = codeBg,
                    boldColor = colorScheme.onSurface,
                    highlightDates = false,
                    onExternalUrl = onExternalUrl,
                    onInternalLink = onInternalLink,
                ),
                style = bodyStyle.copy(
                    fontSize = fontSize,
                    lineHeight = lineHeight,
                    fontWeight = FontWeight.Bold,
                ),
                color = colorScheme.onSurface,
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(top = topPad),
            )
        }

        is NoticeBlock.Paragraph -> SelectionContainer {
            Text(
                text = buildNoticeInlineText(
                    text = block.text,
                    primaryColor = primaryColor,
                    codeBgColor = codeBg,
                    boldColor = colorScheme.onSurface,
                    highlightDates = highlightDates,
                    onExternalUrl = onExternalUrl,
                    onInternalLink = onInternalLink,
                ),
                style = bodyStyle,
                color = bodyColor,
                modifier = Modifier.fillMaxWidth(),
            )
        }

        is NoticeBlock.BulletItem -> SelectionContainer {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.Top,
            ) {
                Text(
                    text = block.marker,
                    style = bodyStyle.copy(fontWeight = FontWeight.SemiBold),
                    color = colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(start = 2.dp),
                )
                Text(
                    text = buildNoticeInlineText(
                        text = block.text,
                        primaryColor = primaryColor,
                        codeBgColor = codeBg,
                        boldColor = colorScheme.onSurface,
                        highlightDates = highlightDates,
                        onExternalUrl = onExternalUrl,
                        onInternalLink = onInternalLink,
                    ),
                    style = bodyStyle,
                    color = bodyColor,
                    modifier = Modifier.weight(1f),
                )
            }
        }

        is NoticeBlock.Quote -> SelectionContainer {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(IntrinsicSize.Min),
            ) {
                Box(
                    modifier = Modifier
                        .width(3.dp)
                        .fillMaxHeight()
                        .heightIn(min = 18.dp)
                        .clip(RoundedCornerShape(2.dp))
                        .background(primaryColor.copy(alpha = 0.45f)),
                )
                Spacer(Modifier.width(10.dp))
                Text(
                    text = buildNoticeInlineText(
                        text = block.text,
                        primaryColor = primaryColor,
                        codeBgColor = codeBg,
                        boldColor = colorScheme.onSurface,
                        highlightDates = highlightDates,
                        onExternalUrl = onExternalUrl,
                        onInternalLink = onInternalLink,
                    ),
                    style = bodyStyle.copy(fontSize = (bodyStyle.fontSize.value - 1f).sp),
                    color = colorScheme.onSurfaceVariant,
                    modifier = Modifier.weight(1f),
                )
            }
        }

        is NoticeBlock.CodeBlock -> SelectionContainer {
            Surface(
                shape = RoundedCornerShape(10.dp),
                color = codeBg.copy(alpha = 0.6f),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text(
                    text = block.code,
                    style = MaterialTheme.typography.bodySmall.copy(
                        fontFamily = FontFamily.Monospace,
                        fontSize = 12.sp,
                        lineHeight = 18.sp,
                    ),
                    color = bodyColor,
                    modifier = Modifier
                        .horizontalScroll(rememberScrollState())
                        .padding(horizontal = 12.dp, vertical = 10.dp),
                )
            }
        }

        is NoticeBlock.Table -> NoticeMarkdownTable(
            table = block,
            onExternalUrl = onExternalUrl,
            onInternalLink = onInternalLink,
        )

        NoticeBlock.Divider -> Box(
            modifier = Modifier
                .fillMaxWidth()
                .padding(vertical = 2.dp)
                .height(1.dp)
                .background(dividerColor),
        )

        is NoticeBlock.RichFallback -> MaaMarkdown(
            text = block.markdown,
            style = bodyStyle,
            color = bodyColor,
        )
    }
}

@Composable
private fun NoticeMarkdownTable(
    table: NoticeBlock.Table,
    onExternalUrl: (String) -> Unit,
    onInternalLink: ((String) -> Unit)?,
) {
    val colorScheme = MaterialTheme.colorScheme
    val borderColor = noticeSubtleDividerColor()
    val cellWidth: Dp = 156.dp
    val cellStyle = MaterialTheme.typography.bodySmall.copy(
        fontSize = 12.sp,
        lineHeight = 17.5.sp,
    )

    SelectionContainer {
        Surface(
            shape = RoundedCornerShape(10.dp),
            color = Color.Transparent,
            border = BorderStroke(1.dp, borderColor),
            modifier = Modifier.fillMaxWidth(),
        ) {
            Column(
                modifier = Modifier.horizontalScroll(rememberScrollState()),
            ) {
                Row(
                    modifier = Modifier
                        .background(colorScheme.surfaceContainerHighest.copy(alpha = 0.72f))
                        .padding(vertical = 8.dp),
                ) {
                    table.headers.forEach { header ->
                        Text(
                            text = buildNoticeInlineText(
                                text = header,
                                primaryColor = colorScheme.primary,
                                codeBgColor = colorScheme.surfaceContainerHighest,
                                boldColor = colorScheme.onSurface,
                                highlightDates = false,
                                onExternalUrl = onExternalUrl,
                                onInternalLink = onInternalLink,
                            ),
                            style = cellStyle.copy(fontWeight = FontWeight.SemiBold),
                            color = colorScheme.onSurface,
                            modifier = Modifier
                                .width(cellWidth)
                                .padding(horizontal = 10.dp),
                        )
                    }
                }
                table.rows.forEach { row ->
                    Box(
                        modifier = Modifier
                            .width(cellWidth * table.headers.size)
                            .height(1.dp)
                            .background(borderColor),
                    )
                    Row(modifier = Modifier.padding(vertical = 8.dp)) {
                        row.forEach { cell ->
                            Text(
                                text = buildNoticeInlineText(
                                    text = cell,
                                    primaryColor = colorScheme.primary,
                                    codeBgColor = colorScheme.surfaceContainerHighest,
                                    boldColor = colorScheme.onSurface,
                                    highlightDates = false,
                                    onExternalUrl = onExternalUrl,
                                    onInternalLink = onInternalLink,
                                ),
                                style = cellStyle,
                                color = colorScheme.onSurface.copy(alpha = 0.88f),
                                modifier = Modifier
                                    .width(cellWidth)
                                    .padding(horizontal = 10.dp),
                            )
                        }
                    }
                }
            }
        }
    }
}

/**
 * 本仓 `Theme.kt` 的 `BlueDark` 中 `outlineVariant` 与 `surfaceContainerHigh` 同值（#2C2C2E），
 * 直接用 `outlineVariant.copy(alpha = 0.35f)` 在暗色弹窗上会完全隐形，因此统一取低透明 `onSurfaceVariant`。
 */
@Composable
private fun noticeSubtleDividerColor(): Color {
    val colorScheme = MaterialTheme.colorScheme
    val isDark = colorScheme.surface.luminance() < 0.5f
    return colorScheme.onSurfaceVariant.copy(alpha = if (isDark) 0.22f else 0.16f)
}

/** 在绘制阶段读取 `LazyListState.layoutInfo` 绘制极细右侧滚动条，滚动全程零重组 */
@Composable
internal fun Modifier.noticeLazyScrollbar(
    state: LazyListState,
    color: Color = MaterialTheme.colorScheme.onSurfaceVariant,
): Modifier = drawWithContent {
    drawContent()
    val info = state.layoutInfo
    val total = info.totalItemsCount
    val visible = info.visibleItemsInfo
    if (total == 0 || visible.isEmpty()) return@drawWithContent
    if (!state.canScrollBackward && !state.canScrollForward) return@drawWithContent

    val avgItemPx = visible.sumOf { it.size }.toFloat() / visible.size.coerceAtLeast(1)
    val estimatedContentPx = (avgItemPx * total).coerceAtLeast(size.height + 1f)
    val viewportPx = size.height
    val thumbHeight = (viewportPx * (viewportPx / estimatedContentPx))
        .coerceIn(ScrollbarMinThumbDp * density, viewportPx * 0.7f)
    val first = visible.first()
    val scrollPx = (first.index * avgItemPx - first.offset).coerceAtLeast(0f)
    val maxScrollPx = (estimatedContentPx - viewportPx).coerceAtLeast(1f)
    val fraction = (scrollPx / maxScrollPx).coerceIn(0f, 1f)
    val thumbTop = fraction * (viewportPx - thumbHeight)
    val thicknessPx = 2.5f * density
    val left = if (layoutDirection == LayoutDirection.Ltr) size.width - thicknessPx else 0f
    val alpha = if (state.isScrollInProgress) 0.50f else 0.22f

    drawRoundRect(
        color = color.copy(alpha = alpha),
        topLeft = Offset(left, thumbTop),
        size = Size(thicknessPx, thumbHeight),
        cornerRadius = CornerRadius(thicknessPx / 2f, thicknessPx / 2f),
    )
}

private val INLINE_TOKEN_RE = Regex(
    """(`[^`\n]+`)|(\[[^\]\n]+]\([^)\s]+\))|(\*\*[^*\n]+\*\*)|(__[^_\n]+__)|(~~[^~\n]+~~)|(\*[^*\n]+\*)|(https?://[^\s<>\])"']+)|((?<![\d.])(?:19|20)\d{2}[.\-/](?:0?[1-9]|1[0-2])[.\-/](?:0?[1-9]|[12]\d|3[01])(?![\d.]))""",
)

private val BARE_URL_RE = Regex("""https?://[^\s<>\])"']+""")

private fun buildBareUrlText(
    text: String,
    primaryColor: Color,
    onExternalUrl: (String) -> Unit,
): AnnotatedString = buildAnnotatedString {
    var cursor = 0
    for (match in BARE_URL_RE.findAll(text)) {
        if (match.range.first > cursor) append(text.substring(cursor, match.range.first))
        val rawUrl = match.value
        val trimmedUrl = rawUrl.trimEnd('.', ',', ';', ':', ')')
        val linkStyle = TextLinkStyles(
            style = SpanStyle(color = primaryColor, textDecoration = TextDecoration.Underline),
        )
        withLink(LinkAnnotation.Clickable(tag = "url", styles = linkStyle) { onExternalUrl(trimmedUrl) }) {
            append(trimmedUrl)
        }
        if (trimmedUrl.length < rawUrl.length) {
            append(rawUrl.substring(trimmedUrl.length))
        }
        cursor = match.range.last + 1
    }
    if (cursor < text.length) append(text.substring(cursor))
}

private fun buildNoticeInlineText(
    text: String,
    primaryColor: Color,
    codeBgColor: Color,
    boldColor: Color,
    highlightDates: Boolean,
    onExternalUrl: (String) -> Unit,
    onInternalLink: ((String) -> Unit)? = null,
): AnnotatedString = buildAnnotatedString {
    appendNoticeInline(
        text = text,
        primaryColor = primaryColor,
        codeBgColor = codeBgColor,
        boldColor = boldColor,
        highlightDates = highlightDates,
        onExternalUrl = onExternalUrl,
        onInternalLink = onInternalLink,
        depth = 0,
    )
}

private fun AnnotatedString.Builder.appendNoticeInline(
    text: String,
    primaryColor: Color,
    codeBgColor: Color,
    boldColor: Color,
    highlightDates: Boolean,
    onExternalUrl: (String) -> Unit,
    onInternalLink: ((String) -> Unit)?,
    depth: Int,
) {
    if (depth >= 3) {
        append(text)
        return
    }
    var cursor = 0
    for (match in INLINE_TOKEN_RE.findAll(text)) {
        if (match.range.first > cursor) append(text.substring(cursor, match.range.first))
        val token = match.value
        when {
            match.groups[1] != null -> {
                withStyle(
                    SpanStyle(
                        fontFamily = FontFamily.Monospace,
                        background = codeBgColor.copy(alpha = 0.72f),
                        fontSize = 12.5.sp,
                    ),
                ) {
                    append(token.substring(1, token.length - 1))
                }
            }

            match.groups[2] != null -> {
                val sep = token.indexOf("](")
                val label = token.substring(1, sep)
                val target = token.substring(sep + 2, token.length - 1)
                val isHttp = target.startsWith("https://", ignoreCase = true) ||
                    target.startsWith("http://", ignoreCase = true)
                when {
                    isHttp -> {
                        val linkStyle = TextLinkStyles(
                            style = SpanStyle(color = primaryColor, textDecoration = TextDecoration.Underline),
                        )
                        withLink(LinkAnnotation.Clickable("url", linkStyle) { onExternalUrl(target) }) {
                            append(label)
                        }
                    }

                    onInternalLink != null &&
                        (target.equals(FILE_LICENSE, ignoreCase = true) || target == "./$FILE_LICENSE") -> {
                        val linkStyle = TextLinkStyles(
                            style = SpanStyle(color = primaryColor, textDecoration = TextDecoration.Underline),
                        )
                        withLink(LinkAnnotation.Clickable("internal", linkStyle) { onInternalLink(target) }) {
                            append(label)
                        }
                    }

                    else -> append(label)
                }
            }

            match.groups[3] != null || match.groups[4] != null -> {
                withStyle(SpanStyle(fontWeight = FontWeight.Bold, color = boldColor)) {
                    appendNoticeInline(
                        text = token.substring(2, token.length - 2),
                        primaryColor = primaryColor,
                        codeBgColor = codeBgColor,
                        boldColor = boldColor,
                        highlightDates = highlightDates,
                        onExternalUrl = onExternalUrl,
                        onInternalLink = onInternalLink,
                        depth = depth + 1,
                    )
                }
            }

            match.groups[5] != null -> {
                withStyle(SpanStyle(textDecoration = TextDecoration.LineThrough)) {
                    appendNoticeInline(
                        text = token.substring(2, token.length - 2),
                        primaryColor = primaryColor,
                        codeBgColor = codeBgColor,
                        boldColor = boldColor,
                        highlightDates = highlightDates,
                        onExternalUrl = onExternalUrl,
                        onInternalLink = onInternalLink,
                        depth = depth + 1,
                    )
                }
            }

            match.groups[6] != null -> {
                withStyle(SpanStyle(fontStyle = FontStyle.Italic)) {
                    appendNoticeInline(
                        text = token.substring(1, token.length - 1),
                        primaryColor = primaryColor,
                        codeBgColor = codeBgColor,
                        boldColor = boldColor,
                        highlightDates = highlightDates,
                        onExternalUrl = onExternalUrl,
                        onInternalLink = onInternalLink,
                        depth = depth + 1,
                    )
                }
            }

            match.groups[7] != null -> {
                val trimmedUrl = token.trimEnd('.', ',', ';', ':', ')')
                val linkStyle = TextLinkStyles(
                    style = SpanStyle(color = primaryColor, textDecoration = TextDecoration.Underline),
                )
                withLink(LinkAnnotation.Clickable("url", linkStyle) { onExternalUrl(trimmedUrl) }) {
                    append(trimmedUrl)
                }
                if (trimmedUrl.length < token.length) append(token.substring(trimmedUrl.length))
            }

            match.groups[8] != null -> {
                if (highlightDates) {
                    withStyle(SpanStyle(color = primaryColor, textDecoration = TextDecoration.Underline)) {
                        append(token)
                    }
                } else {
                    append(token)
                }
            }

            else -> append(token)
        }
        cursor = match.range.last + 1
    }
    if (cursor < text.length) append(text.substring(cursor))
}

/** 优先读取 PI 解包根下的许可文件；缺失或读取失败时回退到 APK 内置 `assets/legal/` 副本 */
private fun readLegalDocument(context: Context, fileName: String): String? {
    runCatching {
        val piFile = File(File(AppPaths.ROOT, AppFiles.PI_DIR), fileName)
        if (piFile.isFile && piFile.canRead()) {
            piFile.readText(Charsets.UTF_8).takeIf(String::isNotBlank)
        } else {
            null
        }
    }
        .onFailure { Timber.w(it, "Failed to read PI legal document %s, falling back to bundled asset", fileName) }
        .getOrNull()
        ?.let { return it }

    return runCatching {
        context.assets.open("$ASSET_LEGAL_DIR/$fileName")
            .bufferedReader(Charsets.UTF_8)
            .use { it.readText() }
            .takeIf(String::isNotBlank)
    }
        .onFailure { Timber.w(it, "Failed to read bundled legal asset %s", fileName) }
        .getOrNull()
}

private fun Context.openExternalUrlSafe(url: String) {
    val intent = Intent(Intent.ACTION_VIEW, url.toUri()).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
    runCatching { startActivity(intent) }
        .onFailure { Timber.w(it, "No activity handles the link %s", url) }
}
