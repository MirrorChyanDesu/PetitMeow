package com.aliothmoon.maafw.ui.logs

import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.log.AppLogDetailViewModel
import com.aliothmoon.maafw.runner.AppLogLevelFilter
import com.aliothmoon.maafw.runner.DEFAULT_MAX_HIGHLIGHTS
import com.aliothmoon.maafw.runner.filterAppLogLines
import com.aliothmoon.maafw.runner.formatRawLinesRedactedText
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.ui.components.ListPlaceholder
import com.aliothmoon.maafw.ui.components.applySearchHighlights
import com.aliothmoon.maafw.ui.components.copyRedactedTextToClipboard
import com.aliothmoon.maafw.ui.components.runLogSeverityGutter
import kotlinx.coroutines.launch
import org.koin.androidx.compose.koinViewModel

/**
 * 一份错误日志的正文（二级页面）
 *
 * 默认自动换行；关闭自动换行时仅对单行挂 `horizontalScroll`，绝不在 `LazyColumn` 外层套
 * `horizontalScroll`（外层套会导致竖滑时动态改宽、真机卡顿）。
 * 不截断：截尾等于让用户看半个现场。
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AppLogDetailScreen(
    fileName: String,
    onBack: () -> Unit,
    viewModel: AppLogDetailViewModel = koinViewModel(),
) {
    val context = LocalContext.current
    val state by viewModel.uiState.collectAsStateWithLifecycle()
    LaunchedEffect(fileName) { viewModel.load(fileName) }

    var levelName by rememberSaveable(fileName) { mutableStateOf(AppLogLevelFilter.ALL.name) }
    val selectedLevel = runCatching { AppLogLevelFilter.valueOf(levelName) }
        .getOrDefault(AppLogLevelFilter.ALL)
    var query by rememberSaveable(fileName) { mutableStateOf("") }
    var useRegex by rememberSaveable(fileName) { mutableStateOf(false) }
    var softWrap by rememberSaveable(fileName) { mutableStateOf(true) }
    var errorJumpCursor by rememberSaveable(fileName) { mutableIntStateOf(0) }
    var highlightedSourceIndex by remember(fileName) { mutableStateOf<Int?>(null) }

    val filterResult = remember(state.lines, query, useRegex, selectedLevel) {
        filterAppLogLines(
            lines = state.lines,
            query = query,
            useRegex = useRegex,
            minOrExactLevel = selectedLevel,
            exactLevel = true,
        )
    }
    LaunchedEffect(filterResult.errorLinePositions.size) {
        if (filterResult.errorLinePositions.isEmpty()) {
            errorJumpCursor = 0
            highlightedSourceIndex = null
        } else if (errorJumpCursor >= filterResult.errorLinePositions.size) {
            errorJumpCursor = filterResult.errorLinePositions.lastIndex
        }
    }

    val listState = rememberLazyListState()
    val scope = rememberCoroutineScope()

    fun jumpToError(nextCursor: Int) {
        val positions = filterResult.errorLinePositions
        if (positions.isEmpty()) return
        val wrapped = ((nextCursor % positions.size) + positions.size) % positions.size
        errorJumpCursor = wrapped
        val listIndex = positions[wrapped]
        highlightedSourceIndex = filterResult.lines.getOrNull(listIndex)?.sourceIndex
        scope.launch { listState.scrollToItem(listIndex) }
    }

    Scaffold(
        modifier = Modifier.fillMaxSize(),
        containerColor = MaterialTheme.colorScheme.background,
        topBar = {
            TopAppBar(
                colors = TopAppBarDefaults.topAppBarColors(
                    containerColor = MaterialTheme.colorScheme.background,
                ),
                title = { Text(fileName) },
                navigationIcon = {
                    IconButton(onClick = onBack) {
                        Icon(
                            imageVector = Icons.AutoMirrored.Filled.ArrowBack,
                            contentDescription = stringResource(R.string.common_back),
                        )
                    }
                },
            )
        },
    ) { padding ->
        val scheme = MaterialTheme.colorScheme
        val palette = MaaTheme.palette
        // 在列表外算一次：给 Text 传 copy 会每行每次重组合成一份新 TextStyle
        val lineStyle = MaterialTheme.typography.labelSmall.copy(
            fontFamily = FontFamily.Monospace,
            fontSize = 10.5.sp,
            lineHeight = 15.sp,
        )
        val lineNumStyle = MaterialTheme.typography.labelSmall.copy(
            fontFamily = FontFamily.Monospace,
            fontFeatureSettings = "tnum",
            fontSize = 9.5.sp,
            lineHeight = 15.sp,
        )
        val lineNumColor = scheme.onSurfaceVariant.copy(alpha = 0.55f)
        val errorColor = scheme.error
        val errorBg = scheme.errorContainer.copy(alpha = 0.2f)
        val errorJumpBg = scheme.errorContainer.copy(alpha = 0.5f)
        val warningColor = palette.warning.content
        val warningBg = palette.warning.container.copy(alpha = 0.14f)
        val infoAccent = palette.info.content.copy(alpha = 0.7f)
        val neutralAccent = palette.neutral.content.copy(alpha = 0.35f)
        val highlightBg = palette.warning.container
        val highlightFg = palette.warning.content
        val rowShape = RoundedCornerShape(3.dp)

        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding),
        ) {
            if (state.lines.isNotEmpty()) {
                AppLogConsoleBar(
                    selectedLevel = selectedLevel,
                    onSelectLevel = { levelName = it.name },
                    query = query,
                    onQueryChange = { query = it },
                    useRegex = useRegex,
                    onToggleRegex = { useRegex = !useRegex },
                    regexError = filterResult.regexError,
                    softWrap = softWrap,
                    onToggleSoftWrap = { softWrap = !softWrap },
                    matchedCount = filterResult.lines.size,
                    totalCount = filterResult.totalCount,
                    debugCount = filterResult.debugCount,
                    infoCount = filterResult.infoCount,
                    warnCount = filterResult.warnCount,
                    errorCount = filterResult.errorCount,
                    errorJumpIndex = errorJumpCursor,
                    errorJumpTotal = filterResult.errorLinePositions.size,
                    onPrevError = { jumpToError(errorJumpCursor - 1) },
                    onNextError = { jumpToError(errorJumpCursor + 1) },
                    onCopyRedacted = {
                        val redacted = formatRawLinesRedactedText(filterResult.lines.map { it.text })
                        copyRedactedTextToClipboard(context, redacted, label = "PetitMeow App Log")
                    },
                    modifier = Modifier.padding(
                        horizontal = MaaDesignTokens.Spacing.lg,
                        vertical = MaaDesignTokens.Spacing.xs,
                    ),
                )
                HorizontalDivider(
                    thickness = MaaDesignTokens.Separator.thickness,
                    color = scheme.outlineVariant,
                )
            }

            Box(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth(),
            ) {
                if (state.lines.isEmpty()) {
                    ListPlaceholder(if (state.loading) R.string.common_loading else R.string.app_log_empty)
                } else if (filterResult.lines.isEmpty()) {
                    Column(
                        modifier = Modifier.align(Alignment.Center),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                    ) {
                        Text(
                            text = stringResource(R.string.log_console_filter_empty),
                            style = MaterialTheme.typography.bodySmall,
                            color = scheme.onSurfaceVariant,
                        )
                        TextButton(
                            onClick = {
                                levelName = AppLogLevelFilter.ALL.name
                                query = ""
                            },
                        ) {
                            Text(stringResource(R.string.log_console_reset_filters))
                        }
                    }
                } else {
                    LazyColumn(
                        state = listState,
                        modifier = Modifier
                            .fillMaxSize()
                            .padding(horizontal = MaaDesignTokens.Spacing.md),
                        verticalArrangement = Arrangement.spacedBy(1.dp),
                        contentPadding = PaddingValues(vertical = MaaDesignTokens.Spacing.sm),
                    ) {
                        items(filterResult.lines, key = { it.sourceIndex }) { item ->
                            val isJumpTarget = highlightedSourceIndex == item.sourceIndex
                            val textColor = when (item.level) {
                                AppLogLevelFilter.ERROR -> errorColor
                                AppLogLevelFilter.WARN -> warningColor
                                else -> Color.Unspecified
                            }
                            val gutterColor = when (item.level) {
                                AppLogLevelFilter.ERROR -> if (item.isContinuation) errorColor.copy(alpha = 0.45f) else errorColor
                                AppLogLevelFilter.WARN -> if (item.isContinuation) warningColor.copy(alpha = 0.45f) else warningColor
                                AppLogLevelFilter.INFO -> if (item.isContinuation) infoAccent.copy(alpha = 0.35f) else infoAccent
                                else -> neutralAccent
                            }
                            val bg = when {
                                isJumpTarget -> errorJumpBg
                                item.level == AppLogLevelFilter.ERROR -> errorBg
                                item.level == AppLogLevelFilter.WARN -> warningBg
                                else -> Color.Transparent
                            }
                            val rendered = remember(
                                item.text,
                                query,
                                useRegex,
                                filterResult.compiledRegex,
                                highlightBg,
                                highlightFg,
                            ) {
                                applySearchHighlights(
                                    source = AnnotatedString(item.text),
                                    query = query,
                                    useRegex = useRegex,
                                    compiledRegex = filterResult.compiledRegex,
                                    highlightBg = highlightBg,
                                    highlightFg = highlightFg,
                                    maxMatches = DEFAULT_MAX_HIGHLIGHTS,
                                )
                            }
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .then(if (bg != Color.Transparent) Modifier.background(bg, rowShape) else Modifier)
                                    .runLogSeverityGutter(gutterColor, width = 2.5.dp, insetVertical = 1.dp)
                                    .padding(start = 7.dp, end = 4.dp, top = 1.dp, bottom = 1.dp),
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                                verticalAlignment = Alignment.Top,
                            ) {
                                val textModifier = if (!softWrap) {
                                    Modifier
                                        .weight(1f)
                                        .horizontalScroll(rememberScrollState())
                                } else {
                                    Modifier.weight(1f)
                                }
                                Text(
                                    text = (item.sourceIndex + 1).toString(),
                                    style = lineNumStyle,
                                    color = lineNumColor,
                                    textAlign = TextAlign.End,
                                    maxLines = 1,
                                    modifier = Modifier.widthIn(min = 28.dp),
                                )
                                Text(
                                    text = rendered,
                                    style = lineStyle,
                                    color = textColor,
                                    softWrap = softWrap,
                                    maxLines = if (softWrap) Int.MAX_VALUE else 1,
                                    modifier = textModifier,
                                )
                            }
                        }
                    }
                }
            }
        }
    }
}
