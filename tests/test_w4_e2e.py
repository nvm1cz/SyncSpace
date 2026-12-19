"""Week 4 membership, CLI framing and storage integration across restarts."""

import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from test_connection import ROOT, launch_server, line
from test_e2e import request, upload
from test_w3_e2e import logs


def client(port, directory, commands):
    result = subprocess.run(
        [str(ROOT / "build/client"), "127.0.0.1", str(port)], cwd=directory,
        input=commands + "PING\nQUIT\n", text=True, capture_output=True,
        check=True, timeout=10)
    replies = result.stdout.splitlines()
    assert replies[0] == "OK|CONNECTED|SyncSpace", replies
    assert replies[-2:] == ["OK|PONG", "OK|BYE"], replies
    return replies[1:-2]


def check_paths(port, directory):
    # Valid remote paths reach authentication. Invalid paths stay on the client.
    local = directory / "input+.part"
    local.write_bytes(b"data")
    invalid = ["/a", "a/", "a//b", ".", "..", "a/./b", "a/../b", "x.part/y",
               "a/b.part", "a/b+", "a/" + "b" * 63]
    commands = "".join(f"put 1 {local} {path}\nget 1 {path} ./output+\n" for path in invalid)
    assert client(port, directory, commands) == []
    valid = "a/" + "b" * 62
    assert client(port, directory, f"put 1 {local} {valid}\nget 1 {valid} ./output+\n") == [
        "ERR|AUTH_REQUIRED", "ERR|AUTH_REQUIRED"]
    assert not (directory / "output+").exists()


def check_dispatch(sock):
    for command in ("INVITE|1|2", "LIST_INVITES", "ACCEPT_INVITE|1", "REJECT_INVITE|1",
                    "LEAVE_GROUP|1", "KICK|1|2", "COPY|1|a|b", "MOVE|1|a|b"):
        request(sock, command, "ERR|AUTH_REQUIRED")
        request(sock, command + "|extra", "ERR|BAD_REQUEST")
        if "|" in command:
            request(sock, command.rsplit("|", 1)[0], "ERR|BAD_REQUEST")


def check_storage(port, directory, owner, member):
    payload = bytes(range(256)) * 257
    (directory / "local+.bin").write_bytes(payload)
    request(member, "MKDIR|1|docs", "OK|MKDIR")
    assert client(port, directory, "LOGIN|member|two\nput 1 ./local+.bin docs/a.txt\n") == [
        "OK|LOGIN|2", "READY", "OK|UPLOAD"]
    for command in ("DELETE|1|docs/a.txt", "COPY|1|docs|backup", "MOVE|1|docs|backup"):
        request(member, command, "ERR|FORBIDDEN")
    request(owner, "COPY|1|docs|backup", "OK|COPY")
    request(owner, "COPY|1|docs|backup", "ERR|EXISTS")
    request(owner, "MOVE|1|backup/a.txt|b.txt", "OK|MOVE")
    request(owner, "DOWNLOAD|1|backup/a.txt", "ERR|NOT_FOUND")
    client(port, directory, "LOGIN|owner|one\nget 1 docs/a.txt original\nget 1 b.txt received\n")
    for name in ("original", "received"):
        assert (directory / name).read_bytes() == payload
    return [(1, "MOVE", "backup/a.txt:b.txt"), (1, "COPY", "docs:backup"),
            (2, "UPLOAD", "docs/a.txt")]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--storage", action="store_true", help="exercise Week 4 storage handlers")
    storage = parser.parse_args().storage
    with TemporaryDirectory() as tmp:
        directory = Path(tmp)
        with launch_server(directory) as (port, connect), connect() as owner, connect() as member:
            check_dispatch(owner)
            check_paths(port, directory)
            for uid, sock, account in [(1, owner, "owner|one"), (2, member, "member|two")]:
                request(sock, "REGISTER|" + account, f"OK|REGISTER|{uid}")
                request(sock, "LOGIN|" + account, f"OK|LOGIN|{uid}")
            for command in ("INVITE|1|0", "KICK|1|+2", "LEAVE_GROUP|0",
                            "ACCEPT_INVITE|x", "REJECT_INVITE|-1", "COPY|0|a|b", "MOVE|x|a|b"):
                request(owner, command, "ERR|BAD_REQUEST")
            request(owner, "CREATE_GROUP|team", "OK|GROUP|1")
            request(owner, "CREATE_GROUP|other", "OK|GROUP|2")
            request(owner, "INVITE|1|2", "OK|INVITE")
            request(owner, "INVITE|1|2", "ERR|EXISTS")
            request(member, "REQUEST_JOIN|1", "ERR|EXISTS")
            request(owner, "ACCEPT_INVITE|1", "ERR|NOT_FOUND")
            owner.sendall(b"LIST_INVITES\nPING\n")
            assert [line(owner) for _ in range(3)] == [b"OK|INVITES|0\n", b"END\n", b"OK|PONG\n"]
            assert client(port, directory, "LOGIN|member|two\nLIST_INVITES\n") == [
                "OK|LOGIN|2", "OK|INVITES|1", "INVITE|1", "END"]
            request(member, "REJECT_INVITE|1", "OK|REJECT_INVITE")
            request(member, "ACCEPT_INVITE|1", "ERR|NOT_FOUND")
            assert client(port, directory, "LOGIN|member|two\nLIST_INVITES\n") == [
                "OK|LOGIN|2", "OK|INVITES|0", "END"]
            for attempt in range(2):
                request(owner, "INVITE|1|2", "OK|INVITE")
                request(member, "ACCEPT_INVITE|1", "OK|ACCEPT_INVITE")
                if attempt == 0:
                    request(member, "LEAVE_GROUP|1", "OK|LEAVE_GROUP")
                    request(member, "LIST_FILES|1|.", "ERR|FORBIDDEN")
            request(owner, "LEAVE_GROUP|1", "ERR|FORBIDDEN")
            request(member, "KICK|1|1", "ERR|FORBIDDEN")
            upload(member, "shared", b"week four")
            events = [(2, "UPLOAD", "shared")]
            if storage:
                events = check_storage(port, directory, owner, member) + events
            rows = logs(member, events)
            request(owner, "KICK|1|2", "OK|KICK")
            request(member, "LIST_FILES|1|.", "ERR|FORBIDDEN")
            request(member, "DOWNLOAD|1|shared", "ERR|FORBIDDEN")
            request(member, "LIST_LOGS|1", "ERR|FORBIDDEN")
            request(owner, "INVITE|2|2", "OK|INVITE")

        with launch_server(directory) as (port, connect), connect() as owner, connect() as member:
            request(owner, "LOGIN|owner|one", "OK|LOGIN|1")
            request(member, "LOGIN|member|two", "OK|LOGIN|2")
            request(member, "LIST_FILES|1|.", "ERR|FORBIDDEN")
            request(member, "DOWNLOAD|1|shared", "ERR|FORBIDDEN")
            request(member, "LIST_INVITES", "OK|INVITES|1")
            assert line(member) == b"INVITE|2\n"
            assert line(member) == b"END\n"
            request(member, "ACCEPT_INVITE|2", "OK|ACCEPT_INVITE")
            assert logs(owner, events) == rows
            client(port, directory, "LOGIN|owner|one\nget 1 shared owner-copy\n")
            assert (directory / "owner-copy").read_bytes() == b"week four"
            if storage:
                client(port, directory, "LOGIN|owner|one\nget 1 b.txt restarted\n")
                assert (directory / "restarted").read_bytes() == (directory / "received").read_bytes()
    print("WEEK 4 TCP + CLI + RESTART TEST PASS")
    if not storage:
        print("Week 4 storage integration pending cmd_copy and cmd_move.")


if __name__ == "__main__":
    main()
