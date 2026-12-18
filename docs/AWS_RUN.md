# SyncSpace on Ubuntu EC2

Use an existing Ubuntu instance with an EBS-backed home directory. Allow inbound
TCP 22 only from the presenters' approved IP addresses. Leave TCP 9090 closed
in every attached security group. Use disposable demo accounts.

## Build and start

From the local repository on macOS or Linux (Windows users can use WSL),
replace the host and key path. Verify the host fingerprint before connecting.
Send the committed source only, so the demo works before the branch is pushed.

```sh
host=ubuntu@YOUR_EC2_DNS
key="$HOME/.ssh/demo.pem"
chmod 600 "$key"
git archive HEAD | ssh -i "$key" "$host" 'mkdir -p ~/syncspace-src && tar -xf - -C ~/syncspace-src'
ssh -i "$key" "$host"
```

On Ubuntu, run as the regular login user. Confirm the data path is on the
intended EBS volume with findmnt. Keep the same working directory across runs.
The server creates storage/syncspace.db and storage/groups/ relative to it.

```sh
sudo apt-get update
sudo apt-get install -y gcc make libc6-dev libsqlite3-dev python3
cd ~/syncspace-src
make clean && make CC=gcc && make CC=gcc test
umask 077
mkdir -p ~/syncspace-data
cd ~/syncspace-data
findmnt -T .
~/syncspace-src/build/server
```

Expect `SyncSpace server listening on 127.0.0.1:9090`. Leave this session open.
Stop with Ctrl+C after transfers finish. To restart, run
`cd ~/syncspace-data && ~/syncspace-src/build/server` again. Keep the volume
when stopping the demo. Terminating the instance may delete its root volume.

## Two-client demo through SSH

In a second local terminal set host and key as above and leave this running.
Each presenter on a separate computer needs their own tunnel.

```sh
ssh -i "$key" -N -o ExitOnForwardFailure=yes -L 127.0.0.1:19090:127.0.0.1:9090 "$host"
```

In the local repository run `make client` and `printf 'demo\n' > sample.txt`
using a fresh filename. Open two terminals there and run
`./build/client 127.0.0.1 19090` in each. Expect `OK|CONNECTED|SyncSpace`.
Use fresh demo data or substitute the returned IDs below. Replace OWNER_PASS
and MEMBER_PASS with temporary values and exclude login lines from recordings.

1. In A enter the following lines.

   ```text
   REGISTER|owner|OWNER_PASS
   LOGIN|owner|OWNER_PASS
   CREATE_GROUP|team
   ```

2. In B request membership.

   ```text
   REGISTER|member|MEMBER_PASS
   LOGIN|member|MEMBER_PASS
   REQUEST_JOIN|1
   ```

3. In A approve B, upload and rename.

   ```text
   APPROVE_JOIN|1|2
   put 1 sample.txt draft.txt
   RENAME|1|draft.txt|final.txt
   ```

4. In B expect a successful download, then `ERR|FORBIDDEN` and two log
   rows in order RENAME, UPLOAD. Capture the terminal output.

   ```text
   get 1 final.txt copy.txt
   DELETE|1|final.txt
   LIST_LOGS|1
   LOGOUT
   QUIT
   ```

5. Run `cmp sample.txt copy.txt` locally. Quit A with `QUIT`, restart the
   server as above and keep the tunnel running. Reconnect both clients and
   repeat LOGIN only. In B run `LIST_GROUPS`, `get 1 final.txt after.txt`
   and `LIST_LOGS|1`. Verify role 1 and the same two rows. In A run
   `DELETE|1|final.txt` and check that B sees DELETE first on `LIST_LOGS|1`.
   Capture this output, quit both clients and run `cmp sample.txt after.txt`.
   Stop the server and tunnel with Ctrl+C in their respective terminals.
