"""
imu_monitor.launch.py
=====================
Spectra ROS2 Adapter — IMU live monitoring example.

Launches spectra-ros subscribing four fields from a sensor_msgs/Imu topic:
  - linear_acceleration.x / .y / .z
  - angular_velocity.z

The live plot auto-scrolls over a configurable time window.

Usage
-----
    ros2 launch spectra imu_monitor.launch.py
    ros2 launch spectra imu_monitor.launch.py imu_topic:=/sensors/imu/data

Arguments
---------
    imu_topic  : str  = /imu/data       ROS2 topic publishing sensor_msgs/Imu
    node_name  : str  = spectra_imu     ROS2 node name for the adapter
"""

from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, ExecuteProcess
from launch.substitutions import LaunchConfiguration


def generate_launch_description():
    imu_topic = LaunchConfiguration("imu_topic")
    node_name = LaunchConfiguration("node_name")

    return LaunchDescription([
        DeclareLaunchArgument(
            "imu_topic",
            default_value="/imu/data",
            description="ROS2 topic publishing sensor_msgs/Imu",
        ),
        DeclareLaunchArgument(
            "node_name",
            default_value="spectra_imu",
            description="ROS2 node name for the spectra-ros adapter",
        ),

        ExecuteProcess(
            cmd=[
                "spectra-ros",
                "--topics",
                # Four fields of the same Imu message, one TOPIC:FIELD argument
                # each.  A list is one argument, joined at launch time.
                [imu_topic, ":linear_acceleration.x"],
                [imu_topic, ":linear_acceleration.y"],
                [imu_topic, ":linear_acceleration.z"],
                [imu_topic, ":angular_velocity.z"],
                "--node-name", node_name,
                "--layout",    "default",
            ],
            output="screen",
            name="spectra_ros_imu",
        ),
    ])
