#!/usr/bin/env python3
"""End-to-end QA of Spectra for ROS 2: the real spectra-ros program with live topics.

A ROS node in this script publishes test topics.  Each scenario starts spectra-ros
with other options and looks at it through Spectra's automation server: what the
plots received, which commands work, screenshots of the window for a person to
look at, and whether the program ends cleanly.

    source /opt/ros/<distro>/setup.bash
    python3 scripts/generate_ros_reference_bags.py          # for the bag scenario
    xvfb-run -a -s "-screen 0 1600x1000x24" python3 tests/qa/ros_qa.py \\
        --spectra-ros build/spectra-ros --output-dir /tmp/ros_qa

Exit code 0 when every scenario passes.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import secrets
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import traceback
import urllib.request
from pathlib import Path

import rclpy
from diagnostic_msgs.msg import DiagnosticArray, DiagnosticStatus
from geometry_msgs.msg import TransformStamped, Twist
from rclpy.executors import ExternalShutdownException
from rclpy.qos import DurabilityPolicy, QoSProfile
from sensor_msgs.msg import LaserScan
from std_msgs.msg import Float64
from tf2_msgs.msg import TFMessage

ROOT = Path(__file__).resolve().parents[2]


class Fixture:
    """The node that publishes everything the scenarios look at, at 25 Hz."""

    def __init__(self) -> None:
        self.node = rclpy.create_node("spectra_ros_qa")
        self.node.declare_parameter("qa_gain", 1.5)
        pub = self.node.create_publisher
        self.value = pub(Float64, "/qa/float", 10)
        self.twist = pub(Twist, "/qa/cmd_vel", 10)
        self.scan = pub(LaserScan, "/qa/scan", 10)
        self.diagnostics = pub(DiagnosticArray, "/diagnostics", 10)
        self.tf = pub(TFMessage, "/tf", 10)
        latched = QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL)
        self.tf_static = pub(TFMessage, "/tf_static", latched)
        self.tf_static.publish(TFMessage(transforms=[self.transform("base_link", "laser", 0.2)]))
        self.later = None
        self.ticks = 0
        self.timer = self.node.create_timer(0.04, self.tick)
        self.thread = threading.Thread(target=self.spin, daemon=True)
        self.thread.start()

    def spin(self) -> None:
        try:
            rclpy.spin(self.node)
        except ExternalShutdownException:
            pass

    def transform(self, parent: str, child: str, x: float) -> TransformStamped:
        t = TransformStamped()
        t.header.stamp = self.node.get_clock().now().to_msg()
        t.header.frame_id = parent
        t.child_frame_id = child
        t.transform.translation.x = x
        t.transform.rotation.w = 1.0
        return t

    def publish_later(self) -> None:
        self.later = self.node.create_publisher(Float64, "/qa/later", 10)

    def tick(self) -> None:
        self.ticks += 1
        t = self.ticks * 0.04
        self.value.publish(Float64(data=math.sin(t)))
        if self.later is not None:
            self.later.publish(Float64(data=math.cos(t)))
        twist = Twist()
        twist.linear.x = math.sin(0.5 * t)
        twist.angular.z = math.cos(0.5 * t)
        self.twist.publish(twist)
        self.tf.publish(TFMessage(transforms=[self.transform("map", "base_link", math.sin(0.2 * t))]))
        if self.ticks % 5 == 0:
            scan = LaserScan(angle_min=-1.5, angle_max=1.5, angle_increment=0.03, range_max=10.0)
            scan.header.stamp = self.node.get_clock().now().to_msg()
            scan.header.frame_id = "laser"
            scan.ranges = [3.0 + 0.5 * math.sin(0.1 * i) for i in range(101)]
            self.scan.publish(scan)
        if self.ticks % 25 == 0:
            msg = DiagnosticArray()
            msg.header.stamp = self.node.get_clock().now().to_msg()
            for level, name in ((b"\x00", "motor"), (b"\x01", "battery"), (b"\x02", "lidar")):
                msg.status.append(DiagnosticStatus(level=level, name=f"qa/{name}", message="qa"))
            self.diagnostics.publish(msg)
            self.node.get_logger().warning(f"qa log {self.ticks}")


class App:
    """One run of spectra-ros, driven through its automation server."""

    def __init__(self, qa: "Qa", name: str, *args: str) -> None:
        self.qa = qa
        self.name = name
        self.log = qa.output / f"{name}.log"
        self.token = secrets.token_hex(16)
        self.port = 18765
        env = dict(
            os.environ,
            SPECTRA_AUTOMATION="1",
            SPECTRA_NO_NATIVE_DIALOGS="1",
            SPECTRA_NO_DAEMON_DISCOVERY="1",
            SPECTRA_CONFIG_DIR=qa.config,
            HOME=qa.config,
            SPECTRA_CAPTURE_DIR=str(qa.output),
            SPECTRA_MCP_TOKEN=self.token,
            SPECTRA_MCP_PORT=str(self.port),
        )
        with self.log.open("w", encoding="utf-8") as out:
            self.process = subprocess.Popen(
                [qa.program, *args], stdout=out, stderr=subprocess.STDOUT, env=env
            )

    def __enter__(self) -> "App":
        try:
            wait_for("the window", 60, lambda: self.running() and self.ping())
        except BaseException:
            self.process.kill()
            raise
        return self

    def __exit__(self, kind, *_: object) -> None:
        self.process.send_signal(signal.SIGTERM)
        try:
            code = self.process.wait(20)
        except subprocess.TimeoutExpired:
            self.process.kill()
            code = "none: it had to be killed"
        if code != 0:
            raise AssertionError(f"{self.name}: exit code {code}, see {self.log}")

    def running(self) -> bool:
        if self.process.poll() is not None:
            raise AssertionError(f"spectra-ros ended with {self.process.returncode}, see {self.log}")
        return True

    def ping(self) -> bool:
        try:
            self.call("ping")
            return True
        except OSError:
            return False

    def call(self, tool: str, **arguments: object) -> dict:
        body = {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "tools/call",
            "params": {"name": tool, "arguments": arguments},
        }
        request = urllib.request.Request(
            f"http://127.0.0.1:{self.port}/mcp",
            json.dumps(body).encode(),
            {"Content-Type": "application/json", "Authorization": f"Bearer {self.token}"},
        )
        with urllib.request.urlopen(request, timeout=30) as reply:
            result = json.loads(reply.read()).get("result", {})
        content = result.get("structuredContent", {})
        if result.get("isError") or content.get("error"):
            raise AssertionError(f"{tool} {arguments}: {content or result}")
        return content

    def command(self, command_id: str) -> None:
        self.running()
        self.call("execute_command", command_id=command_id)
        self.call("wait_frames", count=5)

    def capture(self, state: str) -> None:
        """Saves a picture of the whole window."""
        self.call("wait_frames", count=10)
        file = f"{self.name}_{state}.png"
        self.call("capture_window", path=file)
        assert (self.qa.output / file).stat().st_size > 0, f"{file} is empty"

    def lines(self) -> dict[str, int]:
        """Samples per line of every figure, by label."""
        self.running()
        out = {}
        for figure in self.call("get_state").get("figures", []):
            for axes in self.call("get_figure_info", figure_id=figure["id"])["axes"]:
                for line in (axes or {}).get("series", []):
                    if line:
                        out[line["label"]] = line["point_count"]
        return out


def wait_for(what: str, seconds: float, condition) -> None:
    end = time.monotonic() + seconds
    while not condition():
        if time.monotonic() > end:
            raise AssertionError(f"timed out after {seconds:.0f} s waiting for {what}")
        time.sleep(0.2)


class Qa:
    def __init__(self, program: str, output: Path, config: str, fixture: Fixture) -> None:
        self.program = program
        self.output = output
        self.config = config
        self.fixture = fixture

    def start_topics(self) -> None:
        """--topics plots at once, waits for a late topic, and the next start restores it all."""
        topics = ["/qa/float:data", "/qa/cmd_vel:linear.x", "/qa/later:data"]
        grid = ["--rows", "2", "--cols", "2", "--window-s", "10"]
        with App(self, "topics", "--topics", *topics, *grid) as app:
            wait_for("two live lines", 15, lambda: sum(n > 5 for n in app.lines().values()) == 2)
            self.fixture.publish_later()
            wait_for("the late topic", 15, lambda: sum(n > 5 for n in app.lines().values()) == 3)
            time.sleep(6)   # the last session is written every few seconds
            app.capture("live")
        with App(self, "restored") as app:
            wait_for("the last session", 15, lambda: sum(n > 5 for n in app.lines().values()) == 3)
            app.capture("live")

    def panels(self) -> None:
        """Every panel layout and every panel draws; nothing ends the program."""
        with App(self, "panels", "--topics", "/qa/float") as app:
            wait_for("a live line", 15, lambda: any(n > 5 for n in app.lines().values()))
            commands = [c["id"] for c in app.call("list_commands")["commands"]]
            layouts = [c for c in commands if c.startswith("ros.layout.")]
            assert len(layouts) == 7, layouts
            for layout in layouts:
                app.command(layout)
                time.sleep(1)
                app.capture(layout.removeprefix("ros.layout."))
            app.command("ros.layout.plot-only")
            for panel in (c for c in commands if c.startswith("ros.panel.")):
                app.command(panel)
                app.capture(panel.removeprefix("ros."))
                app.command(panel)

    def bag(self) -> None:
        """A session over a bag: its plots are filled, playback, seek and close work."""
        bag = ROOT / "tests/data/ros_bags/nav2_debug"
        session = ROOT / "sessions/presets/nav2_debug.spectra-ros-session"
        with App(self, "bag", "--bag", str(bag), "--session", str(session)) as app:
            wait_for("the bag's lines", 20, lambda: sum(n > 5 for n in app.lines().values()) >= 4)
            before = app.lines()
            app.command("ros.bag.play_pause")
            time.sleep(2)
            app.command("ros.bag.play_pause")
            app.capture("played")
            assert app.lines() == before, "playback changed the plots"
            app.command("ros.toggle_video_recording")   # into the home folder
            time.sleep(1)
            app.command("ros.toggle_video_recording")
            videos = list(Path(self.config).glob("spectra_*"))
            assert videos and videos[0].stat().st_size > 1000, f"video: {videos}"
            shutil.copy(videos[0], self.output)
            app.command("ros.bag.step_back")
            app.command("ros.bag.end")
            app.capture("end")
            app.command("ros.close_bag")
            app.capture("closed")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--spectra-ros", default=str(ROOT / "build/spectra-ros"))
    parser.add_argument("--output-dir", type=Path, default=Path("/tmp/spectra_ros_qa"))
    parser.add_argument("--scenario", help="run only this one")
    options = parser.parse_args()
    options.output_dir.mkdir(parents=True, exist_ok=True)

    rclpy.init()
    failed = 0
    fixture = Fixture()
    with tempfile.TemporaryDirectory(prefix="spectra-ros-qa-") as config:
        qa = Qa(str(Path(options.spectra_ros).resolve()), options.output_dir.resolve(), config,
                fixture)
        scenarios = {"topics": qa.start_topics, "panels": qa.panels, "bag": qa.bag}
        if options.scenario and options.scenario not in scenarios:
            parser.error(f"scenarios: {', '.join(scenarios)}")
        for name, run in scenarios.items():
            if options.scenario in (None, name):
                qa.config = str(Path(config) / name)   # each starts as on a new computer
                Path(qa.config).mkdir()
                try:
                    run()
                    print(f"PASS {name}", flush=True)
                except Exception:
                    failed += 1
                    print(f"FAIL {name}\n{traceback.format_exc()}", flush=True)
    rclpy.try_shutdown()
    fixture.thread.join(timeout=5)
    print(f"screenshots and logs: {options.output_dir}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
