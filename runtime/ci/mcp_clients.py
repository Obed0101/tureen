"""Exercise two independently implemented SDK clients, each with its own stdio server."""
import asyncio
from importlib.metadata import version
import json
from pathlib import Path
import re
import subprocess
import sys

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client


async def python_probe(binary):
    params = StdioServerParameters(command=binary, args=["mcp", "serve", "--stdio"])
    async with stdio_client(params) as streams, ClientSession(*streams) as client:
        hello = await client.initialize()
        listing = await client.list_tools()
        tool = "tureen_session_list"
        assert tool in {t.name for t in listing.tools}
        result = await client.call_tool(tool, {})
        assert not result.is_error and isinstance(result.structured_content["sessions"], list)
        return {"client": "mcp", "version": version("mcp"), "protocol": hello.protocol_version,
                "tools": len(listing.tools), "tool": tool, "passed": True}


def main(binary):
    py = asyncio.run(asyncio.wait_for(python_probe(binary), 30))
    go = json.loads(subprocess.check_output(["go", "run", "-mod=readonly", ".", binary],
                    cwd=Path(__file__).with_name("mcp_go"), timeout=240, text=True))
    here = Path(__file__).parent
    pinned_py = re.search(r"^mcp==(\S+)", (here / "mcp-requirements.txt").read_text(), re.M).group(1)
    pinned_go = re.search(r"modelcontextprotocol/go-sdk (\S+)", (here / "mcp_go" / "go.mod").read_text()).group(1)
    assert (py["version"], go["version"]) == (pinned_py, pinned_go), (py, go)
    for result in (py, go):
        assert result["protocol"] in {"2026-07-28", "2025-11-25", "2025-06-18"} and result["tools"] == 27, result
    print(json.dumps({"transport": "stdio", "clients": [py, go]}, indent=2))


if __name__ == "__main__":
    main(str(Path(sys.argv[1]).resolve()))
