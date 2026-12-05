#include "io/logs/px4/px4_presets.hpp"

#include "io/logs/px4/px4_instances.hpp"

#include <algorithm>
#include <iterator>

namespace spectra::px4
{

namespace
{

// One raw literal per preset (MSVC limits the size of a string literal piece).
constexpr const char* kPreset0 = R"json({
 "version": 1,
 "groups": [
  {
   "title": "Attitude setpoint (deg)",
   "ylabel": "deg",
   "fields": [
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "roll_body",
     "label": "roll sp",
     "scale": 57.29577951308232
    },
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "pitch_body",
     "label": "pitch sp",
     "scale": 57.29577951308232
    },
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "yaw_body",
     "label": "yaw sp",
     "scale": 57.29577951308232
    }
   ]
  },
  {
   "title": "Angular Velocity (rad/s)",
   "ylabel": "rad/s",
   "fields": [
    {
     "topic": "vehicle_angular_velocity",
     "field": "xyz[0]",
     "label": "roll rate"
    },
    {
     "topic": "vehicle_angular_velocity",
     "field": "xyz[1]",
     "label": "pitch rate"
    },
    {
     "topic": "vehicle_angular_velocity",
     "field": "xyz[2]",
     "label": "yaw rate"
    },
    {
     "topic": "vehicle_rates_setpoint",
     "field": "roll",
     "label": "roll rate sp"
    },
    {
     "topic": "vehicle_rates_setpoint",
     "field": "pitch",
     "label": "pitch rate sp"
    },
    {
     "topic": "vehicle_rates_setpoint",
     "field": "yaw",
     "label": "yaw rate sp"
    }
   ]
  },
  {
   "title": "Altitude (m)",
   "ylabel": "m",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "z",
     "label": "altitude (\u2212z)",
     "scale": -1.0
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "z",
     "label": "altitude sp (\u2212z)",
     "scale": -1.0
    }
   ]
  },
  {
   "title": "Velocity (m/s)",
   "ylabel": "m/s",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "vx",
     "label": "vx"
    },
    {
     "topic": "vehicle_local_position",
     "field": "vy",
     "label": "vy"
    },
    {
     "topic": "vehicle_local_position",
     "field": "vz",
     "label": "vz"
    }
   ]
  },
  {
   "title": "Acceleration (m/s\u00b2)",
   "ylabel": "m/s\u00b2",
   "fields": [
    {
     "topic": "sensor_combined",
     "field": "accelerometer_m_s2[0]",
     "label": "ax"
    },
    {
     "topic": "sensor_combined",
     "field": "accelerometer_m_s2[1]",
     "label": "ay"
    },
    {
     "topic": "sensor_combined",
     "field": "accelerometer_m_s2[2]",
     "label": "az"
    }
   ]
  },
  {
   "title": "Battery voltage (V)",
   "ylabel": "V",
   "fields": [
    {
     "topic": "battery_status",
     "field": "voltage_v",
     "label": "voltage (V)"
    }
   ]
  },
  {
   "title": "Battery current (A)",
   "ylabel": "A",
   "fields": [
    {
     "topic": "battery_status",
     "field": "current_a",
     "label": "current (A)"
    }
   ]
  },
  {
   "title": "Actuator Outputs",
   "ylabel": "output",
   "fields": [
    {
     "topic": "actuator_outputs",
     "field": "output[0]",
     "label": "motor 1"
    },
    {
     "topic": "actuator_outputs",
     "field": "output[1]",
     "label": "motor 2"
    },
    {
     "topic": "actuator_outputs",
     "field": "output[2]",
     "label": "motor 3"
    },
    {
     "topic": "actuator_outputs",
     "field": "output[3]",
     "label": "motor 4"
    }
   ]
  },
  {
   "title": "Airspeed (m/s)",
   "ylabel": "m/s",
   "fields": [
    {
     "topic": "airspeed",
     "field": "indicated_airspeed_m_s",
     "label": "IAS"
    },
    {
     "topic": "airspeed",
     "field": "true_airspeed_m_s",
     "label": "TAS"
    }
   ]
  }
 ]
}
)json";

constexpr const char* kPreset1 = R"json({
 "version": 1,
 "groups": [
  {
   "title": "Roll (deg)",
   "ylabel": "deg",
   "fields": [
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "roll_deg",
     "label": "roll sp"
    },
    {
     "topic": "vehicle_attitude",
     "field": "roll_deg",
     "label": "roll"
    }
   ]
  },
  {
   "title": "Pitch (deg)",
   "ylabel": "deg",
   "fields": [
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "pitch_deg",
     "label": "pitch sp"
    },
    {
     "topic": "vehicle_attitude",
     "field": "pitch_deg",
     "label": "pitch"
    }
   ]
  },
  {
   "title": "Yaw (deg)",
   "ylabel": "deg",
   "fields": [
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "yaw_deg",
     "label": "yaw sp"
    },
    {
     "topic": "vehicle_attitude",
     "field": "yaw_deg",
     "label": "yaw"
    }
   ]
  },
  {
   "title": "Attitude error (deg)",
   "ylabel": "deg",
   "fields": [
    {
     "topic": "vehicle_attitude",
     "field": "roll_error_deg",
     "label": "roll error"
    },
    {
     "topic": "vehicle_attitude",
     "field": "pitch_error_deg",
     "label": "pitch error"
    },
    {
     "topic": "vehicle_attitude",
     "field": "yaw_error_deg",
     "label": "yaw error"
    }
   ]
  },
  {
   "title": "Attitude quaternion",
   "ylabel": "",
   "fields": [
    {
     "topic": "vehicle_attitude",
     "field": "q[0]",
     "label": "q0"
    },
    {
     "topic": "vehicle_attitude",
     "field": "q[1]",
     "label": "q1"
    },
    {
     "topic": "vehicle_attitude",
     "field": "q[2]",
     "label": "q2"
    },
    {
     "topic": "vehicle_attitude",
     "field": "q[3]",
     "label": "q3"
    },
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "q_d[0]",
     "label": "q0 sp"
    },
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "q_d[1]",
     "label": "q1 sp"
    },
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "q_d[2]",
     "label": "q2 sp"
    },
    {
     "topic": "vehicle_attitude_setpoint",
     "field": "q_d[3]",
     "label": "q3 sp"
    }
   ]
  }
 ]
}
)json";

constexpr const char* kPreset2 = R"json({
 "version": 1,
 "groups": [
  {
   "title": "Roll rate (rad/s)",
   "ylabel": "rad/s",
   "fields": [
    {
     "topic": "vehicle_angular_velocity",
     "field": "xyz[0]",
     "label": "roll rate"
    },
    {
     "topic": "vehicle_rates_setpoint",
     "field": "roll",
     "label": "roll rate sp"
    }
   ]
  },
  {
   "title": "Pitch rate (rad/s)",
   "ylabel": "rad/s",
   "fields": [
    {
     "topic": "vehicle_angular_velocity",
     "field": "xyz[1]",
     "label": "pitch rate"
    },
    {
     "topic": "vehicle_rates_setpoint",
     "field": "pitch",
     "label": "pitch rate sp"
    }
   ]
  },
  {
   "title": "Yaw rate (rad/s)",
   "ylabel": "rad/s",
   "fields": [
    {
     "topic": "vehicle_angular_velocity",
     "field": "xyz[2]",
     "label": "yaw rate"
    },
    {
     "topic": "vehicle_rates_setpoint",
     "field": "yaw",
     "label": "yaw rate sp"
    }
   ]
  }
 ]
}
)json";

constexpr const char* kPreset3 = R"json({
 "version": 1,
 "groups": [
  {
   "title": "North position (m)",
   "ylabel": "m",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "x",
     "label": "x"
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "x",
     "label": "x sp"
    }
   ]
  },
  {
   "title": "East position (m)",
   "ylabel": "m",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "y",
     "label": "y"
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "y",
     "label": "y sp"
    }
   ]
  },
  {
   "title": "Altitude (m)",
   "ylabel": "m",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "z",
     "label": "altitude (\u2212z)",
     "scale": -1.0
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "z",
     "label": "altitude sp (\u2212z)",
     "scale": -1.0
    }
   ]
  },
  {
   "title": "Horizontal velocity (m/s)",
   "ylabel": "m/s",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "vx",
     "label": "vx"
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "vx",
     "label": "vx sp"
    },
    {
     "topic": "vehicle_local_position",
     "field": "vy",
     "label": "vy"
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "vy",
     "label": "vy sp"
    }
   ]
  },
  {
   "title": "Vertical velocity (m/s)",
   "ylabel": "m/s",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "vz",
     "label": "vz"
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "vz",
     "label": "vz sp"
    }
   ]
  },
  {
   "title": "Trajectory (North / East)",
   "kind": "trajectory",
   "xlabel": "East [m]",
   "ylabel": "North [m]",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "y",
     "label": "east"
    },
    {
     "topic": "vehicle_local_position",
     "field": "x",
     "label": "position"
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "y",
     "label": "east setpoint"
    },
    {
     "topic": "vehicle_local_position_setpoint",
     "field": "x",
     "label": "setpoint"
    }
   ]
  }
 ]
}
)json";

constexpr const char* kPreset4 = R"json({
 "version": 1,
 "groups": [
  {
   "title": "Acceleration (m/s\u00b2)",
   "ylabel": "m/s\u00b2",
   "fields": [
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_acceleration",
       "field": "xyz[0]"
      }
     ],
     "field": "accelerometer_m_s2[0]",
     "label": "ax"
    },
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_acceleration",
       "field": "xyz[1]"
      }
     ],
     "field": "accelerometer_m_s2[1]",
     "label": "ay"
    },
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_acceleration",
       "field": "xyz[2]"
      }
     ],
     "field": "accelerometer_m_s2[2]",
     "label": "az"
    }
   ]
  },
  {
   "title": "Gyro (rad/s)",
   "ylabel": "rad/s",
   "fields": [
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_angular_velocity",
       "field": "xyz[0]"
      }
     ],
     "field": "gyro_rad[0]",
     "label": "gx"
    },
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_angular_velocity",
       "field": "xyz[1]"
      }
     ],
     "field": "gyro_rad[1]",
     "label": "gy"
    },
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_angular_velocity",
       "field": "xyz[2]"
      }
     ],
     "field": "gyro_rad[2]",
     "label": "gz"
    }
   ]
  },
  {
   "title": "IMU vibration metric",
   "ylabel": "",
   "fields": [
    {
     "topic": "vehicle_imu_status",
     "field": "accel_vibration_metric",
     "label": "accel vibration"
    },
    {
     "topic": "vehicle_imu_status",
     "field": "gyro_vibration_metric",
     "label": "gyro vibration"
    }
   ]
  },
  {
   "title": "Gyro spectrum",
   "kind": "spectrum",
   "ylabel": "",
   "fields": [
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_angular_velocity",
       "field": "xyz[0]"
      }
     ],
     "field": "gyro_rad[0]",
     "label": "gx"
    },
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_angular_velocity",
       "field": "xyz[1]"
      }
     ],
     "field": "gyro_rad[1]",
     "label": "gy"
    },
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_angular_velocity",
       "field": "xyz[2]"
      }
     ],
     "field": "gyro_rad[2]",
     "label": "gz"
    }
   ]
  },
  {
   "title": "Accel spectrum",
   "kind": "spectrum",
   "ylabel": "",
   "fields": [
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_acceleration",
       "field": "xyz[0]"
      }
     ],
     "field": "accelerometer_m_s2[0]",
     "label": "ax"
    },
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_acceleration",
       "field": "xyz[1]"
      }
     ],
     "field": "accelerometer_m_s2[1]",
     "label": "ay"
    },
    {
     "any_of": [
      {
       "topic": "sensor_combined"
      },
      {
       "topic": "vehicle_acceleration",
       "field": "xyz[2]"
      }
     ],
     "field": "accelerometer_m_s2[2]",
     "label": "az"
    }
   ]
  }
 ]
}
)json";

constexpr const char* kPreset5 = R"json({
 "version": 1,
 "groups": [
  {
   "title": "Battery voltage and current",
   "ylabel": "V",
   "ylabel_right": "A",
   "fields": [
    {
     "topic": "battery_status",
     "field": "voltage_v",
     "label": "voltage (V)"
    },
    {
     "topic": "battery_status",
     "field": "current_a",
     "label": "current (A)",
     "right_axis": true
    }
   ]
  },
  {
   "title": "Battery charge",
   "ylabel": "mAh",
   "ylabel_right": "%",
   "fields": [
    {
     "topic": "battery_status",
     "field": "discharged_mah",
     "label": "discharged (mAh)"
    },
    {
     "topic": "battery_status",
     "field": "remaining",
     "label": "remaining (%)",
     "scale": 100.0,
     "right_axis": true
    }
   ]
  }
 ]
}
)json";

constexpr const char* kPreset6 = R"json({
 "version": 1,
 "groups": [
  {
   "title": "GPS fix and satellites",
   "ylabel": "fix type",
   "ylabel_right": "satellites",
   "fields": [
    {
     "any_of": [
      {
       "topic": "sensor_gps"
      },
      {
       "topic": "vehicle_gps_position"
      }
     ],
     "field": "fix_type",
     "label": "fix type"
    },
    {
     "any_of": [
      {
       "topic": "sensor_gps"
      },
      {
       "topic": "vehicle_gps_position"
      }
     ],
     "field": "satellites_used",
     "label": "satellites",
     "right_axis": true
    }
   ]
  },
  {
   "title": "GPS accuracy (m)",
   "ylabel": "m",
   "fields": [
    {
     "any_of": [
      {
       "topic": "sensor_gps"
      },
      {
       "topic": "vehicle_gps_position"
      }
     ],
     "field": "eph",
     "label": "eph"
    },
    {
     "any_of": [
      {
       "topic": "sensor_gps"
      },
      {
       "topic": "vehicle_gps_position"
      }
     ],
     "field": "epv",
     "label": "epv"
    }
   ]
  },
  {
   "title": "EKF position accuracy (m)",
   "ylabel": "m",
   "fields": [
    {
     "topic": "vehicle_local_position",
     "field": "eph",
     "label": "eph (horizontal)"
    },
    {
     "topic": "vehicle_local_position",
     "field": "epv",
     "label": "epv (vertical)"
    }
   ]
  },
  {
   "title": "EKF test ratios",
   "ylabel": "ratio",
   "fields": [
    {
     "topic": "estimator_status",
     "field": "vel_test_ratio",
     "label": "vel"
    },
    {
     "topic": "estimator_status",
     "field": "pos_test_ratio",
     "label": "pos"
    },
    {
     "topic": "estimator_status",
     "field": "hgt_test_ratio",
     "label": "hgt"
    },
    {
     "topic": "estimator_status",
     "field": "mag_test_ratio",
     "label": "mag"
    }
   ]
  }
 ]
}
)json";

const BuiltinPreset kBuiltins[] = {
    {"Flight Overview",
     "The default Auto Plot: attitude, rates, altitude, velocity, acceleration, battery, motors, "
     "airspeed.",
     kPreset0},
    {"Attitude Tracking",
     "Roll, pitch and yaw setpoints against the estimated attitude (Euler angles derived from the "
     "logged quaternions), their tracking error, and the quaternion against its setpoint.",
     kPreset1},
    {"Rate Tracking", "Angular rate against its setpoint, one subplot per axis.", kPreset2},
    {"Position Tracking", "Local position and velocity against their setpoints.", kPreset3},
    {"Vibration", "Accelerometer and gyro signals, and the IMU vibration metrics.", kPreset4},
    {"Power",
     "Battery voltage and current on one plot with a second Y axis, and the charge used.",
     kPreset5},
    {"GPS / EKF Health",
     "GPS fix, satellites and accuracy, the EKF position accuracy and its innovation test ratios.",
     kPreset6},
};

}   // namespace

std::span<const BuiltinPreset> builtin_presets()
{
    return std::span<const BuiltinPreset>(std::begin(kBuiltins), std::end(kBuiltins));
}

const BuiltinPreset* find_builtin_preset(std::string_view name)
{
    for (const auto& p : kBuiltins)
        if (name == p.name)
            return &p;
    return nullptr;
}

const char* default_preset_name()
{
    return kBuiltins[0].name;
}

size_t resolve_preset_fields(std::vector<SubplotGroup>& groups,
                             const HasFieldFn&          has_field,
                             bool                       drop_missing,
                             const HasFieldFn&          has_field_comparison,
                             const BestInstanceFn&      best_instance,
                             const BestInstanceFn&      best_instance_comparison)
{
    size_t settled = 0;
    for (auto& group : groups)
    {
        std::vector<AutoPlotField> kept;
        std::vector<size_t>        orig;   // position of each kept field in the group
        size_t                     index = 0;
        for (auto& f : group.fields)
        {
            const size_t at = index++;
            if (f.live)
            {
                kept.push_back(std::move(f));
                orig.push_back(at);
                continue;
            }
            const HasFieldFn& lookup =
                (f.log_id == 1 && has_field_comparison) ? has_field_comparison : has_field;
            const BestInstanceFn& best = (f.log_id == 1 && best_instance_comparison)
                                             ? best_instance_comparison
                                             : best_instance;
            // Instance a source is read from: the best one for a source that named
            // none (when it holds the field), else the instance it names.
            auto instance_for = [&](const std::string& topic,
                                    const std::string& path,
                                    uint8_t            multi_id,
                                    bool               automatic)
            {
                if (automatic && best)
                {
                    const uint8_t id = best(topic);
                    if (id != multi_id && lookup(topic, id, path))
                        return id;
                }
                return multi_id;
            };

            const std::string first_default =
                px4_default_field_label(f.topic, f.key().path(), f.multi_id);
            const uint8_t first_id =
                instance_for(f.topic, f.key().path(), f.multi_id, f.auto_instance);
            bool found = lookup(f.topic, first_id, f.key().path());
            if (found)
            {
                f.multi_id = first_id;
                if (f.label == first_default)
                    f.label = px4_default_field_label(f.topic, f.key().path(), f.multi_id);
            }
            else
            {
                for (const auto& alt : f.alternatives)
                {
                    const uint8_t id =
                        instance_for(alt.topic, alt.field, alt.multi_id, alt.auto_instance);
                    if (!lookup(alt.topic, id, alt.field))
                        continue;
                    if (f.label == first_default)
                        f.label = px4_default_field_label(alt.topic, alt.field, id);
                    f.topic     = alt.topic;
                    f.field     = alt.field;
                    f.array_idx = -1;
                    f.multi_id  = id;
                    found       = true;
                    break;
                }
            }
            f.auto_instance = false;
            f.alternatives.clear();
            if (found)
                ++settled;
            else if (drop_missing)
                continue;
            kept.push_back(std::move(f));
            orig.push_back(at);
        }
        // A trajectory track needs both of its fields.
        if (group.kind == SubplotKind::Trajectory)
            keep_complete_pairs(kept, orig);
        group.fields = std::move(kept);
    }
    std::erase_if(groups, [](const SubplotGroup& g) { return g.fields.empty(); });
    return settled;
}

}   // namespace spectra::px4
