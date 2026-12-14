"""Summarize Android Auto startup events from adb logcat -v epoch."""

import argparse
import re
import sys


EVENTS = {
    'projection-role': r'SYSTEM_AUTOMOTIVE_PROJECTION',
    'vehicle-registration-failed': r'failed to register vehicle with CDM',
    'security-exception': r'SecurityException|permission denial',
    'discovery': r'service[ _-]*discovery|\bSDP\b',
    'protobuf': r'InvalidProtocolBuffer|uninitializedmessage|protobuf',
    'display': r'display[ _-]*(?:id|type|config)|video[ _-]*config',
    'channel-open': r'channel[ _-]*open|open[ _-]*channel',
    'audio-focus': r'audio[ _-]*focus',
    'setup': r'first.run|onboarding|user consent|CAR\.STARTUP',
    'disconnect': r'disconnect|connection closed|transport error|communication error',
    'failure': r'exception|invalid|reject|fail|timed? ?out|error|denied|missing',
}
PATTERNS = [(name, re.compile(pattern, re.I)) for name, pattern in EVENTS.items()]
SOURCE = re.compile(r'\b(?:CAR\.|GH\.|gearhead\b|AndroidAuto\b|Android Auto\b)', re.I)


def window(lines):
    start = None
    for line in lines:
        if 'AA Idle -> AAP Version' in line:
            start = None
        stamp = re.search(r'epoch_ms=(\d+)', line)
        if not stamp:
            continue
        if 'AA AAP IN ' in line and 'id=0x0005 DiscoveryRequest' in line:
            start = int(stamp[1])
        if start is not None and 'session failed before first successful ChannelOpen' in line:
            end = int(stamp[1])
            if start <= end and start > 0:
                yield start, end
            start = None


def summarize(lines, bounds):
    for number, line in enumerate(lines, 1):
        stamp = re.match(r'\s*(\d+)\.(\d{3})\d*\s+', line)
        if not stamp:
            continue
        millis = int(stamp[1]) * 1000 + int(stamp[2])
        if bounds and not bounds[0] - 1000 <= millis <= bounds[1] + 1000:
            continue
        events = [name for name, pattern in PATTERNS if pattern.search(line)]
        if not events or not (SOURCE.search(line) or 'projection-role' in events or
                              'vehicle-registration-failed' in events):
            continue
        yield f'epoch_ms={millis} line={number} events={",".join(events)}'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--board', type=argparse.FileType('r', encoding='utf-8', errors='replace'),
                        help='one failed USB startup log with synchronized board clock')
    args = parser.parse_args()
    bounds = None
    if args.board:
        sessions = list(window(args.board))
        if len(sessions) != 1:
            parser.error('expected one timestamped discovery to first ChannelOpen timeout')
        bounds = sessions[0]
    found = False
    for event in summarize(sys.stdin, bounds):
        print(event, flush=True)
        found = True
    if not found:
        sys.exit('No matching events. Check clock alignment, log visibility and epoch format.')
