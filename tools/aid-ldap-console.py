#!/usr/bin/env python3
"""Local LDAP administrative test console (UNIX stream, newline terminators)."""
import argparse
import getpass
import select
import socket
import sys
import warnings


def exchange(sock, message):
    if any(character in message for character in ("\n", "\r", "\0")):
        raise ValueError("Newlines and NUL are not permitted")
    sock.sendall(message.encode() + b"\n")
    response = sock.recv(65536)
    if not response:
        raise ConnectionError("Daemon closed the connection")
    # The existing UNIX protocol has no length prefix; collect multiline
    # administrative responses until the socket is quiet.
    while select.select([sock], [], [], .25)[0]:
        part = sock.recv(65536)
        if not part:
            break
        response += part
        if len(response) > 1024 * 1024:
            raise ValueError("Response exceeds client limit")
    return response.decode(errors="replace").strip()


def enable(sock):
    reply = exchange(sock, "/enable")
    if reply != "Username:":
        print(reply)
        return "AID#" if reply.endswith("AID#") else "AID>"
    username = input("Username: ")
    if not username:
        print(exchange(sock, "/auth cancel"))
        return "AID>"
    reply = exchange(sock, "/auth username " + username)
    if reply != "Password:":
        print(reply)
        print(exchange(sock, "/auth cancel"))
        return "AID>"
    with warnings.catch_warnings():
        warnings.simplefilter("error", getpass.GetPassWarning)
        password = getpass.getpass("Password: ")
    if not password:
        print(exchange(sock, "/auth cancel"))
        return "AID>"
    try:
        reply = exchange(sock, "/auth password " + password)
    finally:
        del password
    print(reply)
    return "AID#" if reply.endswith("AID#") else "AID>"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket", default="/run/aid/aid.sock", help="local UNIX socket")
    parser.add_argument("--timeout", type=float, default=120)
    arguments = parser.parse_args()
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
            sock.settimeout(arguments.timeout)
            sock.connect(arguments.socket)
            prompt = "AID>"
            print("AID local administration console. /enable, /help, /quit.")
            while True:
                command = input(prompt + " ").strip()
                if not command:
                    continue
                if command == "/quit":
                    break
                if command == "/enable":
                    prompt = enable(sock)
                elif command.startswith("/enable ") or command.startswith("/auth"):
                    print("Use /enable to enter credentials without terminal echo.")
                elif command.startswith("/"):
                    reply = exchange(sock, command)
                    print(reply)
                    if reply.endswith("AID#"):
                        prompt = "AID#"
                    elif reply.endswith("AID>"):
                        prompt = "AID>"
                else:
                    print("This console accepts administrative slash commands only.")
            if prompt == "AID#":
                exchange(sock, "/disable")
    except (KeyboardInterrupt, EOFError):
        print("\nDisconnected.")
    except (OSError, ValueError, getpass.GetPassWarning) as error:
        print("Console disconnected: {}".format(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
