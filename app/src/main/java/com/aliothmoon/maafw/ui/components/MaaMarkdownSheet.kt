package com.aliothmoon.maafw.ui.components

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier

/** PI 正文通用底部抽屉（公告与开源许可已迁移至 [MaaAnnouncementDialog] / [MaaLicenseDialog]） */
@Composable
fun MaaMarkdownSheet(
    title: String,
    body: String?,
    onDismiss: () -> Unit,
) {
    MaaMarkdownSheet(title = title, bodies = listOfNotNull(body), onDismiss = onDismiss)
}

/** 多段正文按序排在同一个 sheet 里，段间一条分隔线；标题由各段自己写在 Markdown 里 */
@Composable
fun MaaMarkdownSheet(
    title: String,
    bodies: List<String>,
    onDismiss: () -> Unit,
) {
    if (bodies.isEmpty()) return
    MaaModalSheet(onDismiss = onDismiss) { modifier ->
        Column(modifier) {
            MaaSheetHeader(title = title, onClose = onDismiss)
            // WebView 自己滚动，外层不再套 verticalScroll
            MaaHtmlBody(
                bodies = bodies,
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth(),
            )
        }
    }
}
