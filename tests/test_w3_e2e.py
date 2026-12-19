"""Week 3 TCP, CLI and restart tests with isolated persistent storage."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from test_connection import ROOT, launch_server, line
from test_e2e import request, upload


def logs(sock, expected, gid=1):
    request(sock, f"LIST_LOGS|{gid}", f"OK|LOGS|{len(expected)}")
    rows = [line(sock) for _ in expected]
    for row, (uid, action, target) in zip(rows, expected):
        tag, actor, timestamp, verb, name = row.decode("ascii").rstrip("\n").split("|")
        assert (tag, actor, verb, name) == ("LOG", str(uid), action, target), row
        assert timestamp.isdecimal() and int(timestamp) > 0, row
    assert line(sock) == b"END\n"
    return rows


def compete(connect, owner, group):
    def rename(sock, source):
        sock.sendall(f"RENAME|1|{source}|winner\n".encode("ascii"))
        return line(sock)

    upload(owner, "left", b"L")
    upload(owner, "right", b"R")
    with connect() as other, ThreadPoolExecutor(max_workers=2) as pool:
        request(other, "LOGIN|owner|one", "OK|LOGIN|1")
        left = pool.submit(rename, owner, "left")
        right = pool.submit(rename, other, "right")
        assert sorted([left.result(), right.result()]) == [b"ERR|EXISTS\n", b"OK|RENAME\n"]
    loser = "right" if left.result() == b"OK|RENAME\n" else "left"
    assert {(group / name).read_bytes() for name in (loser, "winner")} == {b"L", b"R"}


def main():
    payload = b"abc\x00\n\xff"
    events = [(1, "DELETE", "final"), (1, "RENAME", "draft:final"),
              (2, "UPLOAD", "draft"), (1, "UPLOAD", "keep")]
    with TemporaryDirectory() as tmp:
        directory = Path(tmp)
        group = directory / "storage/groups/1"
        with launch_server(directory) as (_, connect), connect() as owner, connect() as member, connect() as guest:
            for command in ("RENAME|1|a|b", "DELETE|1|a", "LIST_LOGS|1"):
                request(guest, command, "ERR|AUTH_REQUIRED")
            for uid, (sock, account) in enumerate(
                    [(owner, "owner|one"), (member, "member|two"), (guest, "guest|three")], 1):
                request(sock, "REGISTER|" + account, f"OK|REGISTER|{uid}")
                request(sock, "LOGIN|" + account, f"OK|LOGIN|{uid}")
            request(owner, "CREATE_GROUP|team", "OK|GROUP|1")
            request(member, "REQUEST_JOIN|1", "OK|REQUESTED")
            request(owner, "APPROVE_JOIN|1|2", "OK|APPROVED")
            logs(member, [])
            request(guest, "LIST_LOGS|1", "ERR|FORBIDDEN")
            request(owner, "LIST_LOGS|99", "ERR|NOT_FOUND")
            upload(owner, "keep", payload)
            upload(member, "draft", b"work")
            for command in ("RENAME|1|draft|final", "DELETE|1|draft"):
                request(member, command, "ERR|FORBIDDEN")
            request(owner, "MKDIR|1|docs", "OK|MKDIR")
            (group / "docs/child").touch()
            (group / "alias").symlink_to("keep")
            for command in ("RENAME|1|draft", "DELETE|1|draft|x", "LIST_LOGS|0",
                            "LIST_LOGS|1|x", "DELETE|1|../keep", "RENAME|1|draft|a/b",
                            "DELETE|1|alias", "RENAME|1|alias|x", "RENAME|1|draft|alias",
                            "RENAME|1|draft|file.part"):
                request(owner, command, "ERR|BAD_REQUEST")
            request(owner, "DELETE|1|docs", "ERR|NOT_EMPTY")
            assert (group / "docs/child").exists()
            request(owner, "RENAME|1|draft|keep", "ERR|EXISTS")
            request(owner, "RENAME|1|draft|final", "OK|RENAME")
            request(owner, "DELETE|1|final", "OK|DELETE")
            request(owner, "DELETE|1|final", "ERR|NOT_FOUND")
            request(owner, "CREATE_GROUP|private", "OK|GROUP|2")
            request(owner, "MKDIR|2|empty", "OK|MKDIR")
            request(owner, "RENAME|2|empty|folder", "OK|RENAME")
            request(owner, "DELETE|2|folder", "OK|DELETE")
            logs(owner, [(1, "DELETE", "folder"), (1, "RENAME", "empty:folder")], 2)

            # A symlink in place of the group root must not expose another group.
            private = directory / "storage/groups/2"
            private.rmdir()
            private.symlink_to(group, target_is_directory=True)
            request(owner, "DELETE|2|keep", "ERR|BAD_REQUEST")
            request(owner, "RENAME|2|keep|other", "ERR|BAD_REQUEST")
            private.unlink()
            private.mkdir()
            rows = logs(owner, events)
            assert logs(member, events) == rows
            request(member, "LOGOUT", "OK|LOGOUT")
            request(member, "LIST_LOGS|1", "ERR|AUTH_REQUIRED")

        with launch_server(directory) as (port, connect), connect() as owner:
            request(owner, "LOGIN|owner|one", "OK|LOGIN|1")
            assert logs(owner, events) == rows
            result = subprocess.run(
                [str(ROOT / "build/client"), "127.0.0.1", str(port)], cwd=directory,
                input=b"LOGIN|member|two\nget 1 keep copy\nLIST_LOGS|1\nPING\nQUIT\n",
                capture_output=True, check=True, timeout=10)
            assert (directory / "copy").read_bytes() == payload
            assert result.stdout.endswith(b"OK|LOGS|4\n" + b"".join(rows) +
                                           b"END\nOK|PONG\nOK|BYE\n"), result.stdout
            compete(connect, owner, group)
            for i in range(21):
                upload(owner, f"file{i}", b"")
            logs(owner, [(1, "UPLOAD", f"file{i}") for i in range(20, 0, -1)])
    print("WEEK 3 TCP + CLI + RESTART TEST PASS")


if __name__ == "__main__":
    main()
