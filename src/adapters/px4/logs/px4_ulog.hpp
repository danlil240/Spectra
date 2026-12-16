#pragma once

// The ULog parser lives in src/io/logs/ (namespace spectra::logs).  The PX4
// log helpers in this folder (namespace spectra::px4) use its names unqualified.

#include "io/logs/ulog_reader.hpp"

namespace spectra::px4
{

using spectra::logs::parse_ulog_type;
using spectra::logs::ulog_field_size;
using spectra::logs::ULogDataRow;
using spectra::logs::ULogDropout;
using spectra::logs::ULogField;
using spectra::logs::ULogFieldType;
using spectra::logs::ULogInfoMessage;
using spectra::logs::ULogLogMessage;
using spectra::logs::ULogMessageFormat;
using spectra::logs::ULogMetadata;
using spectra::logs::ULogParameter;
using spectra::logs::ULogParameterDefault;
using spectra::logs::ULogReader;
using spectra::logs::ULogSubscription;
using spectra::logs::ULogTimeSeries;
using spectra::logs::ULogValue;

}   // namespace spectra::px4

// spectra-px4 (src/adapters/px4/) uses the names of this folder from its own namespace.
namespace spectra::adapters::px4
{
using namespace spectra::px4;
}
