"""Exercise two independently implemented SDK clients, each with its own stdio server."""
import asyncio
from importlib.metadata import version
import json
from pathlib import Path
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
        assert not result.isError and isinstance(result.structuredContent["sessions"], list)
        return {"client": "mcp", "version": version("mcp"), "protocol": hello.protocolVersion,
                "tools": len(listing.tools), "tool": tool, "passed": True}


def main(binary):
    py = asyncio.run(asyncio.wait_for(python_probe(binary), 30))
    go = json.loads(subprocess.check_output(["go", "run", "-mod=readonly", ".", binary],
                    cwd=Path(__file__).with_name("mcp_go"), timeout=240, text=True))
    assert (py["version"], go["version"]) == ("1.25.0", "v1.2.0")
    for result in (py, go):
        assert result["protocol"] in {"2025-11-25", "2025-06-18"} and result["tools"] == 27, result
    print(json.dumps({"transport": "stdio", "clients": [py, go]}, indent=2))


if __name__ == "__main__":
    main(str(Path(sys.argv[1]).resolve()))
