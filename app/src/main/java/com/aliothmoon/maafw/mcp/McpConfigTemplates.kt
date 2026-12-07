package com.aliothmoon.maafw.mcp

/**
 * 为外部 MCP 客户端（Claude Code / Codex / Cursor 等）生成一键复制的接入配置模板。
 *
 * 模板刻意使用环境变量占位符 `PETITMEOW_MCP_TOKEN`，不把 256-bit Bearer Token 明文拼进配置预览，
 * 降低用户截图或粘贴配置文件时意外泄露令牌的风险；真实令牌在设置页「访问令牌」区单独复制。
 */
object McpConfigTemplates {
    const val DEFAULT_TOKEN_ENV: String = "PETITMEOW_MCP_TOKEN"
    const val PLACEHOLDER_LAN_IP: String = "<PHONE_LAN_IP>"
    const val PLACEHOLDER_TOKEN: String = "<PASTE_64_HEX_TOKEN>"

    fun buildAdbForwardCommand(port: Int): String =
        "adb forward tcp:$port tcp:$port"

    fun buildAdbProxyJson(port: Int): String =
        """
        {
          "mcpServers": {
            "petitmeow-mobile": {
              "command": "python",
              "args": [
                "scripts/mcp/petitmeow_mcp_proxy.py",
                "--adb-forward",
                "--local-port",
                "$port",
                "--remote-port",
                "$port",
                "--token-env",
                "$DEFAULT_TOKEN_ENV"
              ],
              "env": {
                "$DEFAULT_TOKEN_ENV": "$PLACEHOLDER_TOKEN"
              }
            }
          }
        }
        """.trimIndent()

    fun buildLanProxyJson(lanIp: String?, port: Int): String {
        val host = lanIp?.takeIf { it.isNotBlank() } ?: PLACEHOLDER_LAN_IP
        return """
        {
          "mcpServers": {
            "petitmeow-mobile": {
              "command": "python",
              "args": [
                "scripts/mcp/petitmeow_mcp_proxy.py",
                "--url",
                "http://$host:$port/mcp",
                "--token-env",
                "$DEFAULT_TOKEN_ENV"
              ],
              "env": {
                "$DEFAULT_TOKEN_ENV": "$PLACEHOLDER_TOKEN"
              }
            }
          }
        }
        """.trimIndent()
    }
}
