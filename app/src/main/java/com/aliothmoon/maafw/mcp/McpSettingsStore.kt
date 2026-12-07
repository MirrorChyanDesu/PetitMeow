package com.aliothmoon.maafw.mcp

import android.content.Context
import android.content.SharedPreferences
import com.aliothmoon.maafw.capability.PermissionTier
import com.aliothmoon.maafw.log.SecretRedaction
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.net.Inet4Address
import java.net.NetworkInterface
import java.nio.charset.StandardCharsets
import java.security.MessageDigest
import java.security.SecureRandom

/**
 * 外部 MCP 控制桥独立配置快照。
 *
 * 刻意不并入主配置（AppSettings / UserConfiguration），避免随 `PORTABLE_SETTINGS`
 * 导出或备份泄露 256-bit Bearer Token；[toString] 同步遮蔽令牌明文。
 */
data class McpSettings(
    val enabled: Boolean = false,
    val bindHost: String = McpNetworkUtil.LOOPBACK_HOST,
    val port: Int = McpNetworkUtil.DEFAULT_PORT,
    val lanOptIn: Boolean = false,
    val bearerToken: String,
    val allowConfigWrite: Boolean = false,
    val allowVirtualDisplayControl: Boolean = false,
) {
    /** 当前允许暴露的权限档集合；[PermissionTier.READ_ONLY] 始终包含。 */
    fun allowedTiers(): Set<PermissionTier> = buildSet {
        add(PermissionTier.READ_ONLY)
        if (allowConfigWrite) add(PermissionTier.CONFIG_WRITE)
        if (allowVirtualDisplayControl) add(PermissionTier.VIRTUAL_DISPLAY_CONTROL)
    }

    /** 未显式开启 LAN opt-in 时强制锁定回环地址，防止历史脏配置意外监听 0.0.0.0。 */
    fun effectiveBindHost(): String = McpNetworkUtil.sanitizeBindHost(bindHost, lanOptIn)

    override fun toString(): String =
        "McpSettings(enabled=$enabled, bindHost=$bindHost, port=$port, lanOptIn=$lanOptIn, " +
            "bearerToken=${McpTokenCodec.maskToken(bearerToken)}, " +
            "allowConfigWrite=$allowConfigWrite, allowVirtualDisplayControl=$allowVirtualDisplayControl)"
}

/** 256-bit 小写十六进制 Bearer Token 生成、常量时间比对与脱敏工具。 */
object McpTokenCodec {
    const val TOKEN_BYTE_LENGTH: Int = 32
    const val TOKEN_HEX_LENGTH: Int = TOKEN_BYTE_LENGTH * 2

    private const val REDACTED_PLACEHOLDER = "<redacted>"
    private val HEX_DIGITS = "0123456789abcdef".toCharArray()
    private val TOKEN_RE = Regex("^[0-9a-f]{64}$")
    private val BEARER_HEADER_RE = Regex("""(?i)(Bearer\s+)[0-9a-fA-F]{16,}""")

    fun isValidToken(token: String?): Boolean =
        token != null && token.length == TOKEN_HEX_LENGTH && TOKEN_RE.matches(token)

    fun generateToken(random: SecureRandom = SecureRandom()): String {
        val bytes = ByteArray(TOKEN_BYTE_LENGTH)
        random.nextBytes(bytes)
        val out = CharArray(TOKEN_HEX_LENGTH)
        for (i in bytes.indices) {
            val v = bytes[i].toInt() and 0xFF
            out[i * 2] = HEX_DIGITS[v ushr 4]
            out[i * 2 + 1] = HEX_DIGITS[v and 0x0F]
        }
        return String(out)
    }

    /**
     * 常量时间校验 Bearer Token；同时拒绝非 64 位小写 hex 输入。
     * 先检查格式合法性，再通过 [MessageDigest.isEqual] 比较 UTF-8 字节避免时序侧信道。
     */
    fun constantTimeEquals(expected: String, candidate: String?): Boolean {
        if (!isValidToken(expected) || !isValidToken(candidate)) return false
        val expectedBytes = expected.toByteArray(StandardCharsets.UTF_8)
        val candidateBytes = candidate!!.toByteArray(StandardCharsets.UTF_8)
        return MessageDigest.isEqual(expectedBytes, candidateBytes)
    }

    /** 日志与 UI 默认掩码：保留前 4 位与后 4 位。 */
    fun maskToken(token: String): String {
        if (token.length < 12) return "****"
        return "${token.take(4)}...${token.takeLast(4)}"
    }

    /** 从日志、异常或响应文本中剥离精确令牌与 `Bearer <hex>` 片段，不误伤合法文件路径。 */
    fun scrubToken(text: String, activeToken: String? = null): String {
        if (text.isEmpty()) return text
        val secrets = if (activeToken.isNullOrEmpty()) {
            emptyList()
        } else {
            SecretRedaction.redactable(listOf(activeToken))
        }
        var result = if (secrets.isEmpty()) text else SecretRedaction.redact(text, secrets)
        result = BEARER_HEADER_RE.replace(result) { match ->
            "${match.groupValues[1]}$REDACTED_PLACEHOLDER"
        }
        return result
    }
}

/** MCP 网络绑定与本机局域网 IPv4 枚举辅助。 */
object McpNetworkUtil {
    const val LOOPBACK_HOST: String = "127.0.0.1"
    const val LAN_BIND_HOST: String = "0.0.0.0"
    const val DEFAULT_PORT: Int = 18421
    const val MIN_PORT: Int = 1024
    const val MAX_PORT: Int = 65535

    fun isValidPort(port: Int): Boolean = port in MIN_PORT..MAX_PORT

    fun isAllowedBindHost(host: String, lanOptIn: Boolean): Boolean =
        host == LOOPBACK_HOST || (lanOptIn && host == LAN_BIND_HOST)

    fun sanitizeBindHost(host: String, lanOptIn: Boolean): String =
        if (lanOptIn && host == LAN_BIND_HOST) LAN_BIND_HOST else LOOPBACK_HOST

    /**
     * 枚举当前活跃的非回环 IPv4 地址，供 LAN 模式下 `Host` 白名单校验与 UI 徽章展示。
     * 过滤 loopback、link-local（169.254.x.x）、multicast 与虚拟未启用接口。
     */
    fun enumerateLanIpv4Addresses(): List<String> {
        val addresses = linkedSetOf<String>()
        val interfaces = runCatching { NetworkInterface.getNetworkInterfaces() }.getOrNull()
            ?: return emptyList()
        while (interfaces.hasMoreElements()) {
            val iface = interfaces.nextElement()
            val usable = runCatching { iface.isUp && !iface.isLoopback && !iface.isVirtual }
                .getOrDefault(false)
            if (!usable) continue
            val addrs = iface.inetAddresses
            while (addrs.hasMoreElements()) {
                val addr = addrs.nextElement()
                if (addr is Inet4Address &&
                    !addr.isLoopbackAddress &&
                    !addr.isLinkLocalAddress &&
                    !addr.isMulticastAddress &&
                    !addr.isAnyLocalAddress
                ) {
                    addr.hostAddress?.let(addresses::add)
                }
            }
        }
        return addresses.sorted()
    }
}

/**
 * 独立于主设置与 AI 模块的 MCP 配置持久化存储（`SharedPreferences("petit_mcp_settings")`）。
 *
 * 注意：`backup_rules.xml` 与 `data_extraction_rules.xml` 需排除 `petit_mcp_settings.xml`，
 * 防止 256-bit Bearer Token 随系统云备份或换机迁移外泄。
 */
class McpSettingsStore(
    private val prefs: SharedPreferences,
    private val secureRandom: SecureRandom = SecureRandom(),
) {
    constructor(context: Context) : this(
        context.applicationContext.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE),
    )

    private val lock = Any()
    private val _settings: MutableStateFlow<McpSettings> = MutableStateFlow(loadOrInitialize())
    val settings: StateFlow<McpSettings> = _settings.asStateFlow()

    fun current(): McpSettings = _settings.value

    fun allowedTiers(): Set<PermissionTier> = _settings.value.allowedTiers()

    fun setEnabled(enabled: Boolean): McpSettings = update { it.copy(enabled = enabled) }

    fun setPort(port: Int): McpSettings {
        require(McpNetworkUtil.isValidPort(port)) {
            "MCP port must be within ${McpNetworkUtil.MIN_PORT}..${McpNetworkUtil.MAX_PORT}, got $port"
        }
        return update { it.copy(port = port) }
    }

    /** 开启 LAN opt-in 时自动切到 `0.0.0.0`，关闭时强制回落 `127.0.0.1`。 */
    fun setLanOptIn(optIn: Boolean): McpSettings = update {
        it.copy(
            lanOptIn = optIn,
            bindHost = if (optIn) McpNetworkUtil.LAN_BIND_HOST else McpNetworkUtil.LOOPBACK_HOST,
        )
    }

    fun setBindHost(host: String): McpSettings = update { current ->
        require(McpNetworkUtil.isAllowedBindHost(host, current.lanOptIn)) {
            "Bind host '$host' is not allowed when lanOptIn=${current.lanOptIn}"
        }
        current.copy(bindHost = host)
    }

    fun setAllowConfigWrite(allow: Boolean): McpSettings =
        update { it.copy(allowConfigWrite = allow) }

    fun setAllowVirtualDisplayControl(allow: Boolean): McpSettings =
        update { it.copy(allowVirtualDisplayControl = allow) }

    fun rotateToken(): McpSettings = update {
        it.copy(bearerToken = McpTokenCodec.generateToken(secureRandom))
    }

    fun disableImmediately(): McpSettings = setEnabled(false)

    private fun update(transform: (McpSettings) -> McpSettings): McpSettings = synchronized(lock) {
        val next = transform(_settings.value)
        val normalized = next.copy(
            bindHost = McpNetworkUtil.sanitizeBindHost(next.bindHost, next.lanOptIn),
        )
        persist(normalized)
        _settings.value = normalized
        normalized
    }

    private fun loadOrInitialize(): McpSettings = synchronized(lock) {
        val enabled = prefs.getBoolean(KEY_ENABLED, false)
        val lanOptIn = prefs.getBoolean(KEY_LAN_OPT_IN, false)
        val rawHost = prefs.getString(KEY_BIND_HOST, McpNetworkUtil.LOOPBACK_HOST)
            ?: McpNetworkUtil.LOOPBACK_HOST
        val bindHost = McpNetworkUtil.sanitizeBindHost(rawHost, lanOptIn)
        val rawPort = prefs.getInt(KEY_PORT, McpNetworkUtil.DEFAULT_PORT)
        val port = if (McpNetworkUtil.isValidPort(rawPort)) rawPort else McpNetworkUtil.DEFAULT_PORT
        val allowWrite = prefs.getBoolean(KEY_ALLOW_CONFIG_WRITE, false)
        val allowControl = prefs.getBoolean(KEY_ALLOW_VIRTUAL_DISPLAY_CONTROL, false)

        val storedToken = prefs.getString(KEY_BEARER_TOKEN, null)
        val tokenNeedsPersist = !McpTokenCodec.isValidToken(storedToken)
        val bearerToken = if (tokenNeedsPersist) {
            McpTokenCodec.generateToken(secureRandom)
        } else {
            storedToken!!
        }

        val loaded = McpSettings(
            enabled = enabled,
            bindHost = bindHost,
            port = port,
            lanOptIn = lanOptIn,
            bearerToken = bearerToken,
            allowConfigWrite = allowWrite,
            allowVirtualDisplayControl = allowControl,
        )
        if (tokenNeedsPersist || rawHost != bindHost || rawPort != port) {
            persist(loaded)
        }
        loaded
    }

    private fun persist(state: McpSettings) {
        prefs.edit()
            .putBoolean(KEY_ENABLED, state.enabled)
            .putString(KEY_BIND_HOST, state.bindHost)
            .putInt(KEY_PORT, state.port)
            .putBoolean(KEY_LAN_OPT_IN, state.lanOptIn)
            .putString(KEY_BEARER_TOKEN, state.bearerToken)
            .putBoolean(KEY_ALLOW_CONFIG_WRITE, state.allowConfigWrite)
            .putBoolean(KEY_ALLOW_VIRTUAL_DISPLAY_CONTROL, state.allowVirtualDisplayControl)
            .apply()
    }

    companion object {
        const val PREFS_NAME: String = "petit_mcp_settings"
        const val PREFS_FILE_NAME: String = "petit_mcp_settings.xml"

        private const val KEY_ENABLED = "enabled"
        private const val KEY_BIND_HOST = "bind_host"
        private const val KEY_PORT = "port"
        private const val KEY_LAN_OPT_IN = "lan_opt_in"
        private const val KEY_BEARER_TOKEN = "bearer_token"
        private const val KEY_ALLOW_CONFIG_WRITE = "allow_config_write"
        private const val KEY_ALLOW_VIRTUAL_DISPLAY_CONTROL = "allow_virtual_display_control"
    }
}
