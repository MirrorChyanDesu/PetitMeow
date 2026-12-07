package com.aliothmoon.maafw.capability

import kotlinx.coroutines.CancellationException
import kotlinx.serialization.Serializable
import kotlinx.serialization.json.JsonObject

/**
 * 能力权限分级（与冻结契约 §5.1 严格一致）。
 * `capability/` 仅通过此枚举与 [CapabilityContext.isPermissionAllowed] 校验权限，不依赖 `mcp/` 或 `ai/`。
 */
enum class PermissionTier {
    READ_ONLY,
    CONFIG_WRITE,
    VIRTUAL_DISPLAY_CONTROL,
}

enum class ToolCategory {
    STATUS_AND_HEALTH,
    CONFIG_AND_ASSETS,
    RUNTIME_EXECUTION,
    VIRTUAL_DISPLAY,
    INPUT_CONTROL,
    VISION_AND_OCR,
}

sealed interface CapabilityResult {
    data class Success(
        val data: JsonObject,
        val imageBlocks: List<InlineImage> = emptyList(),
    ) : CapabilityResult

    data class Failure(
        val code: String,
        val message: String,
        val retryable: Boolean = false,
    ) : CapabilityResult
}

data class InlineImage(
    val mimeType: String, // "image/jpeg" | "image/png"
    val base64: String,
    val width: Int,
    val height: Int,
)

data class CapturedFrame(
    val path: String,
    val width: Int,
    val height: Int,
    val format: String = "png",
    val uidMasked: Boolean = true,
    val gridDrawn: Boolean = false,
    val sizeBytes: Long = 0L,
)

data class BackupEntry(
    val name: String,
    val sizeBytes: Long,
    val modifiedAt: Long,
)

@Serializable
data class PageLoopSettings(
    val enabled: Boolean = false,
    val count: Int = 1,
    val intervalSecs: Int = 0,
    val stopOnError: Boolean = true,
)

data class CapabilityTool(
    val name: String,
    val description: String,
    val category: ToolCategory,
    val tier: PermissionTier,
    val inputSchema: JsonObject,
    val requiresConfirmationInAi: Boolean = tier != PermissionTier.READ_ONLY,
    val execute: suspend (ctx: CapabilityContext, args: JsonObject) -> CapabilityResult,
)

data class CapabilityResource(
    val uri: String,
    val name: String,
    val description: String,
    val mimeType: String,
    val read: suspend (ctx: CapabilityContext) -> Result<String>,
)

interface CapabilityContext {
    suspend fun captureScreen(
        tag: String,
        maskUid: Boolean = true,
        drawGrid: Boolean = false,
        format: String = "png",
        quality: Int = 92,
    ): Result<CapturedFrame>

    suspend fun runProbe(request: JsonObject): Result<JsonObject>

    suspend fun runOcr(
        imagePath: String,
        roi: List<Int>,
        expected: List<String>,
    ): Result<JsonObject>

    fun isPermissionAllowed(tier: PermissionTier): Boolean
}

/**
 * 协议无关的工具与只读资源注册表。
 * 同时校验调用方传入的 [allowedTiers] 与 [CapabilityContext.isPermissionAllowed]，双保险防越权。
 */
class CapabilityRegistry(
    tools: List<CapabilityTool>,
    resources: List<CapabilityResource>,
) {
    private val toolMap: LinkedHashMap<String, CapabilityTool> = linkedMapOf<String, CapabilityTool>().apply {
        for (tool in tools) {
            require(tool.name.isNotBlank()) { "Tool name must not be blank" }
            require(put(tool.name, tool) == null) { "Duplicate capability tool: ${tool.name}" }
        }
    }

    private val resourceMap: LinkedHashMap<String, CapabilityResource> =
        linkedMapOf<String, CapabilityResource>().apply {
            for (resource in resources) {
                require(resource.uri.isNotBlank()) { "Resource uri must not be blank" }
                require(put(resource.uri, resource) == null) { "Duplicate capability resource: ${resource.uri}" }
            }
        }

    fun listTools(allowedTiers: Set<PermissionTier>): List<CapabilityTool> =
        toolMap.values.filter { it.tier in allowedTiers }

    fun findTool(name: String): CapabilityTool? = toolMap[name]

    suspend fun invokeTool(
        name: String,
        args: JsonObject,
        allowedTiers: Set<PermissionTier>,
        ctx: CapabilityContext,
    ): CapabilityResult {
        val tool = toolMap[name]
            ?: return CapabilityResult.Failure(
                code = "unknown_tool",
                message = "Unknown capability tool: $name",
            )
        if (tool.tier !in allowedTiers || !ctx.isPermissionAllowed(tool.tier)) {
            return CapabilityResult.Failure(
                code = "permission_denied",
                message = "Permission tier ${tool.tier.name} is required for tool '$name'",
            )
        }
        return try {
            tool.execute(ctx, args)
        } catch (ce: CancellationException) {
            throw ce
        } catch (t: Throwable) {
            CapabilityResult.Failure(
                code = "internal_error",
                message = "Tool '$name' failed: ${t.message ?: t.javaClass.simpleName}",
            )
        }
    }

    fun listResources(): List<CapabilityResource> = resourceMap.values.toList()

    suspend fun readResource(uri: String, ctx: CapabilityContext): Result<Pair<String, String>> {
        val resource = resourceMap[uri]
            ?: return Result.failure(NoSuchElementException("Unknown capability resource: $uri"))
        if (!ctx.isPermissionAllowed(PermissionTier.READ_ONLY)) {
            return Result.failure(SecurityException("READ_ONLY permission is required to read resource: $uri"))
        }
        return try {
            resource.read(ctx).map { body -> resource.mimeType to body }
        } catch (ce: CancellationException) {
            throw ce
        } catch (t: Throwable) {
            Result.failure(t)
        }
    }
}
