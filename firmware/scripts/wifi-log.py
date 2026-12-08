#!/usr/bin/env python3
"""Print timestamped ESP32 diagnostics received on the audio server's UDP port."""
import argparse
from datetime import datetime
import socket


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', help='Only accept datagrams from this IPv4 address')
    args = parser.parse_args()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver:
        receiver.bind(('', 33002))
        print('Listening for Friday diagnostics on UDP 33002', flush=True)
        while True:
            data, (host, _) = receiver.recvfrom(1024)
            if args.device and host != args.device:
                continue
            line = data.decode('ascii', errors='replace').strip()
            if line.startswith('event=') and line.isascii() and line.isprintable():
                print(datetime.now().astimezone().isoformat(timespec='milliseconds'), host, line, flush=True)


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        pass
