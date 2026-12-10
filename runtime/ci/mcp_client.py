"""Independent stdio client and session lock interoperability check (under Xvfb)."""
import asyncio
import json
import os
import sys
from importlib.metadata import version
from pathlib import Path

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

from agent_task import Mcp, wait_snapshot


async def check(binary, work):
    project = str(work / "sdk-app")
    peer = Mcp(binary, project)
    try:
        peer.create()
        session = peer.start()["session"]
        try:
            # dev_start publishes the runtime connection before the first document is ready.
            wait_snapshot(peer, lambda tree: 'button "Increment"' in tree)
            peer.operation("session.lock")
            params = StdioServerParameters(command=binary, args=["mcp", "serve", "--stdio"], env=dict(os.environ))
            async with stdio_client(params) as streams, ClientSession(*streams) as client:
                hello = await client.initialize()
                listing = await client.list_tools()
                assert len(listing.tools) == 27
                found = await client.call_tool("tureen_ui_waitFor", {"session": session, "find": "Increment"})
                assert not found.isError and "Increment" in found.structuredContent["tree"], found.structuredContent
                read = await client.call_tool("tureen_session_events", {"session": session})
                assert not read.isError and "cursor" in read.structuredContent
                blocked = await client.call_tool("tureen_dev_eval", {"session": session, "js": "123"})
                assert blocked.isError and blocked.structuredContent["error"]["code"] == "E_DEVICE_LOCKED"
                peer.operation("session.unlock")
                acquired = await client.call_tool("tureen_session_lock", {"session": session})
                assert not acquired.isError and acquired.structuredContent["locked"]
                released = await client.call_tool("tureen_session_unlock", {"session": session})
                assert not released.isError and not released.structuredContent["locked"]
                print(json.dumps({"client": "mcp", "version": version("mcp"), "protocol": hello.protocolVersion,
                                  "tools": len(listing.tools), "schemaBytes": peer.schema_bytes,
                                  "approxTokens": (peer.schema_bytes + 3) // 4, "locks": "passed"}))
        finally:
            peer.stop()
    finally:
        peer.close()


if __name__ == "__main__":
    asyncio.run(check(sys.argv[1], Path(sys.argv[2])))
