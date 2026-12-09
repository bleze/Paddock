#pragma once

#include <QString>

// Web access for Llama Chat. Paddock itself is the tool: llama-server starts `Paddock.exe --mcp-web`
// (through --mcp-servers-config) and talks MCP to it over stdin/stdout. It offers two tools, shown in
// Llama Chat as web_search (DuckDuckGo) and web_fetch (a page as text). Only Llama Chat sees them; coding
// tools send their own tool lists and are not affected.
namespace PdWebTools {

inline constexpr const char* kMcpFlag = "--mcp-web";

[[nodiscard]] QString configPath(); // the MCP config llama-server is pointed at
// writes the config that starts this Paddock.exe as the MCP server
bool writeConfig(QString* error);

// The MCP server: reads JSON-RPC requests, one per line, from stdin and answers on stdout until stdin
// closes. Needs a QCoreApplication.
int runMcpServer();

// pieces, public for tests
[[nodiscard]] QString htmlToText(const QString& html, QString* title = nullptr);

} // namespace PdWebTools
