"""Real MCP server and local client bridge for Realtime function calls.

The official MCP SDK carries messages in memory inside the Pi process. The
timer server shares the persistent store with the robot's HTTPS alarm routes.
It opens no extra listening port and sends no API keys through MCP.
"""
import json
import logging

from mcp import Client
from mcp.server import MCPServer

logger = logging.getLogger("uvicorn.error")


class TimerTools:
    def __init__(self, store):
        self.call_id = None
        self.server = MCPServer("Desk assistant timers", log_level="WARNING")

        @self.server.tool()
        def set_timer(duration_seconds: int) -> dict:
            """Set a timer for an explicit duration in seconds (1 second to 24 hours).

            Use only when the user asks to set a timer. Convert minutes/hours to
            seconds. If no duration was given, ask the user rather than guessing.
            The robot plays an alarm when the timer expires.
            """
            return store.set_timer(duration_seconds, self.call_id)

        @self.server.tool()
        def list_timers() -> dict:
            """List active timers and their remaining seconds."""
            return store.list_timers()

        @self.server.tool()
        def cancel_timers() -> dict:
            """Cancel all active timers, only when the user asks to cancel all timers."""
            return store.cancel_timers()

        self.client = Client(self.server)

    async def __aenter__(self):
        await self.client.__aenter__()
        try:
            listed = await self.client.list_tools()
        except BaseException:
            await self.client.__aexit__(None, None, None)
            raise
        self.definitions = [{"type": "function", "name": tool.name,
                             "description": tool.description, "parameters": tool.input_schema}
                            for tool in listed.tools]
        return self

    async def __aexit__(self, *args):
        # Close the SDK transport normally, then let the caller's exception
        # propagate unchanged rather than wrapping it in an SDK task group.
        await self.client.__aexit__(None, None, None)
        return False

    async def call(self, name, arguments, call_id):
        # Explicit validation before MCP also rejects coerced bool/float/string durations.
        allowed = {"set_timer": {"duration_seconds"}, "list_timers": set(), "cancel_timers": set()}
        if name not in allowed or not isinstance(arguments, dict) or set(arguments) != allowed[name]:
            return {"ok": False, "error": "Unknown tool or invalid arguments"}
        if name == "set_timer" and (type(arguments["duration_seconds"]) is not int or
                                    not 1 <= arguments["duration_seconds"] <= 86400):
            return {"ok": False, "error": "Timer duration must be 1 to 86400 whole seconds"}
        self.call_id = call_id
        result = await self.client.call_tool(name, arguments)
        if result.is_error:
            return {"ok": False, "error": "Timer tool failed; no success confirmed"}
        for block in result.content:
            if block.type == "text":
                output = json.loads(block.text)
                logger.info("MCP TIMER TOOL: %s ok=%s", name, output.get("ok"))
                return output
        return {"ok": False, "error": "Timer tool returned no result"}
