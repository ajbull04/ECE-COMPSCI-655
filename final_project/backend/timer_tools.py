"""Real MCP server and local client bridge for Realtime function calls.

The official MCP SDK carries messages in memory inside the Pi process. The
server shares the timer store and acknowledged light-command service with the
robot's HTTPS routes.
It opens no extra listening port and sends no API keys through MCP.
"""
import json
import logging

from mcp import Client
from mcp.server import MCPServer

logger = logging.getLogger("uvicorn.error")


class TimerTools:
    def __init__(self, store, *, actuators=None, camera=None):
        self.call_id = None
        self.server = MCPServer("Desk assistant tools", log_level="WARNING")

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

        if actuators is not None:
            @self.server.tool()
            def get_motion_status() -> dict:
                """Read the latest PIR motion signal and seconds since its last detection.

                Use for questions about recent movement or when motion was last
                detected. recent_motion_detected covers the last 60 seconds.
                Data older than 10 seconds is stale; report unavailable readings
                honestly. PIR cannot identify the user or prove anyone is present
                or absent, and sitting still may not trigger it. Read-only: this
                does not activate the camera, microphone, lamp, or head motors.
                """
                return actuators.motion.status()

            @self.server.tool()
            async def set_desk_light(state: str) -> dict:
                """Press the desk lamp switch to on or off, only on user request.

                state must be exactly on or off. Wait for the robot's servo
                acknowledgment before confirming. A successful press cycle is
                not a sensor measurement of whether the lamp is lit.
                """
                return await actuators.execute("set_desk_light", {"state": state}, self.call_id)

        if camera is not None:
            @self.server.tool()
            async def look_at_scene(question: str) -> dict:
                """Take a fresh camera snapshot and answer a question about visible objects or people.
                Use only on request. Does not identify people. Question is at most 500 characters.
                """
                return await camera.look(question, self.call_id)

            @self.server.tool()
            async def move_camera(yaw: int, pitch: int) -> dict:
                """Turn the built-in head to a bounded pose: yaw -30..30, pitch 5..35 degrees.
                This moves the camera using the robot body servos, not the external lamp servo.
                """
                if camera.busy.locked():
                    return {"ok": False, "error": "Camera search or capture is busy"}
                return await camera.move(yaw, pitch, self.call_id)

            @self.server.tool()
            async def find_person() -> dict:
                """Only when asked, scan three nearby views for a generic visible person.
                Stop if one or multiple people are visible. Never identify who someone is.
                This is a bounded search, not continuous tracking or a full-room search.
                """
                return await camera.find_person(self.call_id)

        self.client = Client(self.server, read_timeout_seconds=130)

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
        if any(tool["name"] == "set_desk_light" for tool in self.definitions):
            allowed["set_desk_light"] = {"state"}
            allowed["get_motion_status"] = set()
        if any(tool["name"] == "look_at_scene" for tool in self.definitions):
            allowed.update({"look_at_scene": {"question"}, "move_camera": {"yaw", "pitch"}, "find_person": set()})
        if name not in allowed or not isinstance(arguments, dict) or set(arguments) != allowed[name]:
            return {"ok": False, "error": "Unknown tool or invalid arguments"}
        if name == "set_timer" and (type(arguments["duration_seconds"]) is not int or
                                    not 1 <= arguments["duration_seconds"] <= 86400):
            return {"ok": False, "error": "Timer duration must be 1 to 86400 whole seconds"}
        if name == "set_desk_light" and arguments["state"] not in ("on", "off"):
            return {"ok": False, "error": "Light state must be on or off"}
        if name == "look_at_scene" and (not isinstance(arguments["question"], str) or not 1 <= len(arguments["question"]) <= 500):
            return {"ok": False, "error": "Question must be 1 to 500 characters"}
        if name == "move_camera" and (any(type(v) is not int for v in arguments.values()) or not (
                -30 <= arguments["yaw"] <= 30 and 5 <= arguments["pitch"] <= 35)):
            return {"ok": False, "error": "Head pose is outside allowed bounds"}
        self.call_id = call_id
        result = await self.client.call_tool(name, arguments)
        if result.is_error:
            return {"ok": False, "error": "Device tool failed; no success confirmed"}
        for block in result.content:
            if block.type == "text":
                output = json.loads(block.text)
                logger.info("MCP TOOL: %s ok=%s", name, output.get("ok"))
                return output
        return {"ok": False, "error": "Device tool returned no result"}
