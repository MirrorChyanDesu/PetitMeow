package com.aliothmoon.maafw.ui.components

import android.content.Context
import android.provider.Settings
import androidx.compose.animation.core.Animatable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.interaction.InteractionSource
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.PressInteraction
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.RectangleShape
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.input.pointer.PointerInputScope
import androidx.compose.ui.input.pointer.SuspendingPointerInputModifierNode
import androidx.compose.ui.layout.Measurable
import androidx.compose.ui.layout.MeasureResult
import androidx.compose.ui.layout.MeasureScope
import androidx.compose.ui.node.CompositionLocalConsumerModifierNode
import androidx.compose.ui.node.DelegatableNode
import androidx.compose.ui.node.DelegatingNode
import androidx.compose.ui.node.LayoutModifierNode
import androidx.compose.ui.node.ModifierNodeElement
import androidx.compose.ui.node.SemanticsModifierNode
import androidx.compose.ui.node.currentValueOf
import androidx.compose.ui.node.invalidateSemantics
import androidx.compose.ui.platform.InspectorInfo
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.SemanticsPropertyReceiver
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.unit.Constraints
import com.aliothmoon.maafw.theme.LocalMaaStyleTokens
import com.aliothmoon.maafw.theme.MaaMotion
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

/** 系统关闭动画（开发者选项动画时长缩放为 0）时跳过按压缩放与位移动效 */
internal fun isReduceMotionEnabled(context: Context): Boolean =
    runCatching {
        Settings.Global.getFloat(context.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f
    }.getOrDefault(false)

/**
 * 卡片与行的统一点击手感：按下高亮（[MaaPressIndication]）+ 随 [LocalMaaStyleTokens] 变化的按压缩放
 *
 * 走 Modifier.Node 而非 `composed {}`：`composed` 每次组合都产出新 Modifier 实例，
 * 破坏 Modifier 相等性比较，调用点所在子树跟着失去跳过机会。
 * Node 的状态（InteractionSource、缩放动画）挂在节点上，重组只走 [ModifierNodeElement.update]
 *
 * 高亮不读 LocalIndication：主题外层的 MaterialTheme 会把它换成 ripple()，
 * 而原生 ripple 的宿主视图池会让按下反馈串到别的组件上，见 [MaaPressIndication]
 *
 * @param indication 是否挂按下高亮；卡片表头这类通栏点击区关掉——缩放已经够表达按下了
 * @param shape 高亮轮廓；本修饰符在组件形状裁剪之外（卡片、胶囊）时传入同一形状，否则会露出方角
 * @param pressScale 按下时是否按风格 token 缩放；铺满卡片宽度的通栏行关掉，缩了高亮就离开卡片两边
 */
fun Modifier.maaClickable(
    enabled: Boolean = true,
    indication: Boolean = true,
    shape: Shape = RectangleShape,
    pressScale: Boolean = true,
    onClick: () -> Unit,
): Modifier = this then MaaClickableElement(enabled, indication, shape, pressScale, onClick)

/**
 * 挂在已有 [InteractionSource]（Button / selectable / 底栏 Tab）上的轻量按压缩放节点；
 * 按下走 [MaaMotion.press] 瞬间到位，松手走当前风格的 [MaaMotion.styleSpring] 回弹
 */
internal fun Modifier.maaPressScale(
    interactionSource: InteractionSource,
    enabled: Boolean = true,
): Modifier = this then MaaPressScaleElement(interactionSource, enabled)

private data class MaaPressScaleElement(
    val interactionSource: InteractionSource,
    val enabled: Boolean,
) : ModifierNodeElement<MaaPressScaleNode>() {

    override fun create(): MaaPressScaleNode = MaaPressScaleNode(interactionSource, enabled)

    override fun update(node: MaaPressScaleNode) {
        node.update(interactionSource, enabled)
    }

    override fun InspectorInfo.inspectableProperties() {
        name = "maaPressScale"
        properties["enabled"] = enabled
    }
}

private class MaaPressScaleNode(
    private var interactionSource: InteractionSource,
    private var enabled: Boolean,
) : Modifier.Node(),
    LayoutModifierNode,
    CompositionLocalConsumerModifierNode {

    private var scale = Animatable(1f)
    private var reduceMotion = false
    private var collectJob: Job? = null

    override fun onAttach() {
        reduceMotion = isReduceMotionEnabled(currentValueOf(LocalContext))
        startCollecting()
    }

    override fun onDetach() {
        collectJob?.cancel()
        collectJob = null
        scale = Animatable(1f)
    }

    fun update(interactionSource: InteractionSource, enabled: Boolean) {
        val sourceChanged = this.interactionSource != interactionSource
        this.interactionSource = interactionSource
        if (this.enabled != enabled) {
            this.enabled = enabled
            if (!enabled && isAttached && scale.value != 1f) {
                val tokens = currentValueOf(LocalMaaStyleTokens)
                coroutineScope.launch { scale.animateTo(1f, MaaMotion.styleSpring(tokens)) }
            }
        }
        if (sourceChanged && isAttached) {
            startCollecting()
        }
    }

    private fun startCollecting() {
        collectJob?.cancel()
        collectJob = coroutineScope.launch {
            val presses = mutableListOf<PressInteraction.Press>()
            interactionSource.interactions.collect { interaction ->
                when (interaction) {
                    is PressInteraction.Press -> presses += interaction
                    is PressInteraction.Release -> presses -= interaction.press
                    is PressInteraction.Cancel -> presses -= interaction.press
                    else -> return@collect
                }
                if (reduceMotion) return@collect
                val pressed = enabled && presses.isNotEmpty()
                val tokens = currentValueOf(LocalMaaStyleTokens)
                launch {
                    if (pressed) {
                        scale.animateTo(tokens.pressScale, MaaMotion.press())
                    } else {
                        scale.animateTo(1f, MaaMotion.styleSpring(tokens))
                    }
                }
            }
        }
    }

    override fun MeasureScope.measure(measurable: Measurable, constraints: Constraints): MeasureResult {
        val placeable = measurable.measure(constraints)
        return layout(placeable.width, placeable.height) {
            placeable.placeWithLayer(0, 0) {
                val value = scale.value
                scaleX = value
                scaleY = value
            }
        }
    }
}

private data class MaaClickableElement(
    val enabled: Boolean,
    val indication: Boolean,
    val shape: Shape,
    val pressScale: Boolean,
    val onClick: () -> Unit,
) : ModifierNodeElement<MaaClickableNode>() {

    override fun create(): MaaClickableNode = MaaClickableNode(enabled, indication, shape, pressScale, onClick)

    override fun update(node: MaaClickableNode) {
        node.update(enabled, indication, shape, pressScale, onClick)
    }

    override fun InspectorInfo.inspectableProperties() {
        name = "maaClickable"
        properties["enabled"] = enabled
        properties["indication"] = indication
    }
}

private class MaaClickableNode(
    private var enabled: Boolean,
    private var indication: Boolean,
    private var shape: Shape,
    private var pressScale: Boolean,
    private var onClick: () -> Unit,
) : DelegatingNode(),
    LayoutModifierNode,
    SemanticsModifierNode,
    CompositionLocalConsumerModifierNode {

    private val interactionSource = MutableInteractionSource()
    private var scale = Animatable(1f)
    private var reduceMotion = false

    /** 未配对 Release/Cancel 的按下；节点被复用时残留会让按下高亮出现在另一张卡上 */
    private var pendingPress: PressInteraction.Press? = null

    // 禁用时整个撤掉指针节点，而不是在回调里判 enabled：
    // detectTapGestures 会消费 down，留着会让禁用的卡片挡住外层列表的滚动
    private var pointerNode: SuspendingPointerInputModifierNode? = null

    private var indicationNode: DelegatableNode? = null

    override fun onAttach() {
        reduceMotion = isReduceMotionEnabled(currentValueOf(LocalContext))
        syncPointerNode()
        syncIndication()
    }

    /** detach 时 coroutineScope 已被取消，补发只能走 tryEmit */
    override fun onDetach() {
        cancelPendingPress()
        super.onDetach()
    }

    override fun onReset() {
        cancelPendingPress()
        // Animatable 没有非挂起的复位入口，直接换一个新的——此刻动画协程已随 detach 取消
        scale = Animatable(1f)
        super.onReset()
    }

    private fun cancelPendingPress() {
        val press = pendingPress ?: return
        pendingPress = null
        interactionSource.tryEmit(PressInteraction.Cancel(press))
    }

    fun update(enabled: Boolean, indication: Boolean, shape: Shape, pressScale: Boolean, onClick: () -> Unit) {
        this.onClick = onClick
        this.pressScale = pressScale
        if (this.indication != indication || this.shape != shape) {
            this.indication = indication
            this.shape = shape
            syncIndication()
        }
        if (this.enabled == enabled) return
        this.enabled = enabled
        syncPointerNode()
        invalidateSemantics()
        if (!enabled && isAttached) {
            // 按下中途被禁用时手动收回缩放，否则卡片会停在按压态
            val tokens = currentValueOf(LocalMaaStyleTokens)
            coroutineScope.launch { scale.animateTo(1f, MaaMotion.styleSpring(tokens)) }
        }
    }

    private fun syncPointerNode() {
        val current = pointerNode
        if (enabled && current == null) {
            pointerNode = delegate(SuspendingPointerInputModifierNode { detectPress() })
        } else if (!enabled && current != null) {
            undelegate(current)
            pointerNode = null
        }
    }

    private suspend fun PointerInputScope.detectPress() {
        detectTapGestures(
            onPress = { offset ->
                val press = PressInteraction.Press(offset)
                pendingPress = press
                val tokens = currentValueOf(LocalMaaStyleTokens)
                // 一律另起协程：emit 与动画都会挂起，卡在这里就来不及等 tryAwaitRelease，
                // 快速点击会被吞掉
                coroutineScope.launch { interactionSource.emit(press) }
                if (pressScale && !reduceMotion) {
                    coroutineScope.launch { scale.animateTo(tokens.pressScale, MaaMotion.press()) }
                }
                val released = tryAwaitRelease()
                // 先清标记再补发：onDetach 抢在前面时由它 tryEmit Cancel，不能两边都发
                if (pendingPress === press) {
                    pendingPress = null
                    coroutineScope.launch {
                        interactionSource.emit(
                            if (released) PressInteraction.Release(press) else PressInteraction.Cancel(press),
                        )
                    }
                }
                if (scale.value != 1f || (pressScale && !reduceMotion)) {
                    val releaseTokens = if (isAttached) currentValueOf(LocalMaaStyleTokens) else tokens
                    coroutineScope.launch { scale.animateTo(1f, MaaMotion.styleSpring(releaseTokens)) }
                }
            },
            onTap = { onClick() },
        )
    }

    private fun syncIndication() {
        indicationNode?.let { undelegate(it) }
        indicationNode = if (indication) {
            delegate(MaaPressIndication(shape).create(interactionSource))
        } else {
            null
        }
    }

    override fun MeasureScope.measure(measurable: Measurable, constraints: Constraints): MeasureResult {
        val placeable = measurable.measure(constraints)
        return layout(placeable.width, placeable.height) {
            // 缩放读在图层块里：动画只触发图层失效，不重新测量也不重组
            placeable.placeWithLayer(0, 0) {
                val value = scale.value
                scaleX = value
                scaleY = value
            }
        }
    }

    override fun SemanticsPropertyReceiver.applySemantics() {
        if (enabled) {
            onClick {
                this@MaaClickableNode.onClick()
                true
            }
        } else {
            disabled()
        }
    }
}
