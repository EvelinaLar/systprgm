# P2P Chat (C, POSIX Sockets, UDP Discovery, ncurses)

Peer-to-peer (P2P) terminal chat application written in C for Linux and macOS. It combines TCP peer connections, `pthreads` for concurrent receiving and UI updates, UDP broadcast discovery, and an `ncurses` terminal interface with color-coded states, a scanning animation, and `TX`/`RX` activity pulses.

## Features

* **TCP Peer-to-Peer Messaging:** Connect directly to a peer (`listen` / `/connect <ip> <port>`) and exchange framed chat messages (`MSG_CHAT`).
* **UDP Broadcast Discovery:** Send `/scan` to broadcast `DISCOVER <tcp_port>` and receive `HERE <tcp_port>` responses from peers on the local network.
* **Multithreading (`pthreads`):** Separate network/discovery loop and TCP receive handling so incoming messages and status updates do not block typing.
* **Terminal UI & Animations (`ncurses`):** Split log, status bar, and input box with color pairs, spinner/scan bar animation, and `TX`/`RX` pulse indicators (`TX-SCAN`, `RX-HERE`, `TX-MSG`, `RX-MSG`).
* **Clean Exit:** Exit cleanly with `/quit`, closing sockets and joining threads.

## Project Structure

* `Makefile` - builds the `p2p_chat` binary with `cc` and `-lncurses`.
* `protocol.h` / `protocol.c` - length-prefixed framing (`send_frame`, `recv_frame`) and reliable stream read/write helpers (`recv_all`, `send_all`).
* `main.c` - UDP discovery, TCP connection handling, `pthreads`, and `ncurses` UI with animations.
* `.gitignore` - ignores compiled binaries and temporary/system files.
* `README.md` - project documentation and usage instructions.

## Build Requirements

* **macOS:** Apple Command Line Tools (`cc`, `make`) and built-in `ncurses` library.
* **Linux / Kali:** `build-essential` (`cc`, `make`) and `libncurses-dev` (`sudo apt-get install -y build-essential libncurses-dev`).

Compile with: `make clean && make`

## Usage

Run on each machine: `./p2p_chat <udp_port> <my_tcp_port> <broadcast_ip>`

* `<udp_port>` - shared UDP port for `/scan` discovery (same on both peers, e.g. `5002`).
* `<my_tcp_port>` - local TCP port this peer listens on for chat connections (e.g. `5001`).
* `<broadcast_ip>` - IPv4 broadcast address for `/scan` (e.g. `172.20.10.15` or `255.255.255.255`).

Example: `./p2p_chat 5002 5001 172.20.10.15`

### Interactive Commands

* `/scan` - send UDP `DISCOVER <my_tcp_port>` to `<broadcast_ip>`; peers reply with `HERE <their_tcp_port>`.
* `/connect <peer_ip> <peer_tcp_port>` - connect over TCP to the target peer IP and TCP port (e.g. `/connect 172.20.10.8 5001`).
* `<any text>` - send a chat message over the active TCP connection.
* `/quit` - close sockets, stop threads, and exit cleanly.
