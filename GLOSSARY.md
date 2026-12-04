# ProxySOCKS5

A SOCKSv5 proxy that relays authenticated users' TCP traffic to destinations on the Internet, plus the management service and client that operate it at runtime.

## Proxying

**Proxy**:
The server program that accepts **SOCKS clients** and relays their traffic to **destinations**.
_Avoid_: server (ambiguous with destination), socks5d when speaking about behaviour

**SOCKS client**:
A program that connects to the **proxy** and speaks SOCKSv5 to it on behalf of a **user**.
_Avoid_: client (ambiguous with management client), browser

**Destination**:
The host and port a **SOCKS client** asks the **proxy** to reach, given as an IPv4 address, an IPv6 address or a domain name.
_Avoid_: target, remote, origin server, upstream

**Session**:
The life of one **SOCKS client** connection, from accept to close, together with the connection the **proxy** opens to its **destination**.
_Avoid_: connection (a session has two), tunnel

**Client side** / **Destination side**:
The two TCP connections of a **session**: the one from the **SOCKS client** and the one to the **destination**.
_Avoid_: downstream, upstream, origin connection

**Handshake**:
The opening phase of a **session**: **method negotiation**, then **authentication**, then the **request** and its **reply**.
_Avoid_: setup, negotiation (that is one step of it)

**Method negotiation**:
The step where the **SOCKS client** lists the authentication methods it supports and the **proxy** picks one or rejects them all.
_Avoid_: hello, greeting

**Request**:
The message in which the **SOCKS client** names a command and a **destination**.

**Reply**:
The **proxy**'s answer to a **request**, carrying a reply code that tells the **SOCKS client** whether and why the **destination** could not be reached.
_Avoid_: response, status

**Connection attempt**:
One try to open the **destination side** to a single resolved address; a **request** may make several before it succeeds or fails.
_Avoid_: retry

**Relay**:
The phase after a successful **reply** in which bytes flow both ways between **client side** and **destination side** until either closes.
_Avoid_: copy, forwarding, tunnel

## Identity and access

**User**:
A named identity with a password and a **role**, stored in the **user store**.
_Avoid_: account, client

**Role**:
What a **user** may do: `user` may open **sessions**; `admin` may also open **management sessions**.
_Avoid_: permission, privilege level

**User store**:
The set of **users** the **proxy** knows right now; it starts from the command line and changes through the **management protocol**.
_Avoid_: database, user list

**Authentication**:
Proving a **user**'s identity with username and password, either during the **handshake** or at the start of a **management session**.
_Avoid_: login (fine in prose about the client UI only)

## Operation

**Management protocol**:
The project's own text protocol for reading **metrics**, querying the **access log**, managing the **user store** and changing **settings** while the **proxy** runs.
_Avoid_: admin protocol, config protocol, monitoring protocol

**Management client**:
The command-line program that speaks the **management protocol** to the **proxy**.
_Avoid_: admin client, CLI (ambiguous)

**Management session**:
One connection from a **management client** to the **proxy**, from greeting to close.

**Setting**:
A named, runtime-changeable value that shapes the **proxy**'s behaviour, such as a timeout or a buffer size.
_Avoid_: option (reserved for command-line options), config value, parameter

**Metric**:
A counter or gauge describing the **proxy**'s activity since it started; volatile across restarts.
_Avoid_: stat, statistic

**Access log**:
The record of who reached which **destination**, when, and with what outcome, meant for an administrator answering an external complaint.
_Avoid_: audit log, connection log

**Access record**:
One entry of the **access log**, describing one **session** or one failed **authentication**.
_Avoid_: log line, log entry

**Dissector**:
A component that watches **relay** traffic of a known application protocol (POP3 first) and extracts credentials into **credential records**.
_Avoid_: sniffer, sniffing module

**Credential record**:
A username and password observed by a **dissector**, with the **user**, **destination** and time of the **session** where it appeared.

## Project

**Statement**:
The course-staff document that defines the assignment, `reference/course-material/20262-r0.txt`.
_Avoid_: enunciado, spec (a spec is ours)

**Course staff**:
The professors and assistants who set, approve and grade the assignment.
_Avoid_: cátedra, teachers

**Course material**:
Files handed out by the **course staff**, kept untouched in `reference/course-material/`.
_Avoid_: professor code, base code

**Delivery**:
One graded hand-in of the repository; the first excludes **dissectors**, the second adds them.
_Avoid_: entrega, release, submission

**Extension**:
A capability the team chose to defer, recorded for the report's "possible extensions" section.
_Avoid_: future work, nice-to-have

**Lab**:
The local multi-service environment that runs the **proxy** next to mock **destinations**, a load generator and a live monitor.
_Avoid_: sandbox, playground, test env
