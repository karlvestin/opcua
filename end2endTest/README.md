<!-- markdownlint-disable MD013 -->
<!-- markdownlint-disable MD043 -->

# End-to-End Test Setup - opcua

This directory contains the end-to-end test suite for the EPICS OPCUA module.

## Prerequisites

The OPC UA module must be built and the EPICS environment configured:

```shell
export EPICS_BASE=/path/to/epics/base
export EPICS_HOST_ARCH=$($EPICS_BASE/startup/EpicsHostArch)
```

Required Python version >= 3.11.

Required Python packages:

```shell
python3 -m pip install pytest asyncua pyepics run-iocsh p4p
```

Build the standalone test IOC:

```shell
make -C end2endTest/ioc
```

## Test Setup

The suite consists of:

* A Python OPC UA test server implemented with `asyncua`
* A standalone EPICS IOC linked directly against the OPC UA module
* Pytest-based end-to-end tests

The OPC UA server is started and stopped automatically by the tests and listens on:

```text
opc.tcp://localhost:4840
```

The server provides variables covering the supported scalar OPC UA types, arrays, timestamps, monitoring, BINI behaviour, writable and read-only nodes, and negative test cases.

## Tests

The tests cover:

* Connection, disconnection and reconnection
* Reading and writing supported OPC UA datatypes
* Arrays
* OPC UA timestamps
* BINI read, write and ignore behaviour
* Event delivery, server-side burst overflow, EPICS event posting and monitoring after reconnect
* Invalid NodeIds and datatype mismatches
* Performance and repeated access

`run-iocsh` is used to start and stop the standalone IOC.
`asyncua` is used both for the test server and for direct inspection of server-side values.

## Running the Tests

From the repository root:

```shell
make
make -C end2endTest/ioc
pytest -v end2endTest
```

## Event Records

An EPICS `event` record with `DTYP="OPCUA"` monitors OPC UA events from an
event-notifier node on an existing subscription:

```epics
record(event, "DeviceEvent") {
	field(DTYP, "OPCUA")
	field(SCAN, "I/O Intr")
	field(INP, "@SUB1 ns=2;s=Device")
	field(VAL, "DeviceChanged")
	field(FLNK, "HandleDeviceEvent")
}
```

Each notification schedules processing, which posts the configured EPICS event
name in `VAL` and processes `FLNK`. No OPC UA event fields are exposed unless
PVXS event payload fields are configured, no value read is performed, and the
record timestamp is the local processing time.
The target must support event subscriptions via its EventNotifier attribute;
an EventType node is not a suitable target. Monitoring is recreated after
reconnect. Connection-status changes do not process the event record.

Event-record device support is shared by both SDK builds. Event monitoring is
implemented in both backends. The UaSdk implementation has not yet been
compiled or tested and needs validation with the upstream owner's supported
SDK versions. open62541 must be built with event subscriptions enabled.
`SCAN="I/O Intr"` and a direct node link
to a named subscription are required. Structured-element links, deadbands and
data timestamps are unsupported. Notifications are best-effort: server queue
overflow, disconnections and EPICS callback-queue saturation can lose events.
`qsize` configures the server-side event queue; its requested default is one.
Event records do not use `cqsize`: EPICS buffers processing requests in its
shared callback queues, preserving separate requests until queue saturation.
Manual processing also posts the configured EPICS event, as for other event
records. Subscription failures are logged rather than posted as events.

## PVXS Event Payloads

When PVXS is configured for the module, an event record may declare selected
scalar fields as `info()` tags. The PVA channel name is the EPICS record name
with `:PVA` appended; it publishes an `epics:nt/NTUnion:1.0` whose `value`
union contains the mapped fields.
The info-tag suffix names the PVA member. Its value is
`ns=<BrowseName namespace index>;<BrowseName>;<EPICS record type equivalent>`:

```epics
record(event, "$(P)DepthEvent") {
	field(DTYP, "OPCUA")
	field(SCAN, "I/O Intr")
	field(INP, "@SUB1 ns=2;s=Device")
	field(VAL, "DeviceChanged")

	info("opcua:eventField:Depth", "ns=2;Depth;ai")
	info("opcua:eventField:Duration", "ns=2;Duration;ai")
	info("opcua:eventField:Message", "ns=0;Message;stringin")
}
```

The record type equivalent selects the PVA scalar type (`ai` maps to double,
`longin` to Int32, `int64in` to Int64 when supported, `bi` to boolean, and
`stringin` to string). OPC UA scalar Variants are converted to those target
types; unsupported values or failed conversions are logged and that payload is
not published. Arrays and structured OPC UA values are not supported by this
initial draft. Build with the PVXS module available as `PVXS`; builds without
PVXS retain the CA event-record support, log a warning for configured payload
fields, and do not publish their PVA channel.

For the example above, inspect the payload with:

```shell
pvget "$(P)DepthEvent:PVA"
```

Run the focused event test after rebuilding the module and test IOC:

```shell
pytest -v end2endTest/test_opcua.py::TestEvent
```

The same tests apply to a UaSdk build. Upstream validation should cover
single-event delivery, reconnect without spurious events, full burst delivery
with `qsize=1024`, and partial burst delivery with `qsize=7`. The small-queue
case depends on the test server overflowing its event queue during the burst;
it does not assert an exact retained-event count.

## References

* [asyncua](https://github.com/FreeOpcUa/opcua-asyncio)
* [p4p](https://epics-base.github.io/p4p/)
* [pytest](https://docs.pytest.org/en/stable/)
* [run-iocsh](https://e3.pages.ess.eu/run-iocsh/)


