#!/usr/bin/env python3
"""Run the end-to-end OPC UA test server standalone, optionally firing events."""

import argparse
import signal
import threading

from opcua_test_server import OpcuaTestServer


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--endpoint",
        default="opc.tcp://0.0.0.0:4840",
        help="server endpoint URL (default: %(default)s)",
    )
    parser.add_argument(
        "--event-period",
        type=float,
        default=1.0,
        metavar="SECONDS",
        help="period for payload events on Sim.ManualEvent, 0 to disable (default: %(default)s)",
    )
    args = parser.parse_args()

    stop = threading.Event()
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    signal.signal(signal.SIGTERM, lambda *_: stop.set())

    with OpcuaTestServer(endpoint=args.endpoint) as server:
        print(f"OPC UA test server running at {args.endpoint}, Ctrl-C to stop", flush=True)
        count = 0
        while args.event_period > 0:
            count += 1
            server.trigger_payload_event(severity=count, message=f"Event {count}")
            if stop.wait(args.event_period):
                break
        else:
            stop.wait()


if __name__ == "__main__":
    main()
