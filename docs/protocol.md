# Server protocol, version 2

HTTP/1.1 with JSON messages, over TLS 1.3. The code that builds and reads every message is `m3net/Protocol.cpp`.

## Rules for every request

- The server listens on port 42710 unless changed: on `127.0.0.1` alone, or on all networks of its PC if its owner allows other PCs.
- Both sides show a certificate they made themselves (P-256). No certificate authority is involved: each side goes by the SHA-256 fingerprint of the other's certificate. An app sends nothing until the server has shown the certificate it was paired with.
- A program that isn't paired can use only `GET /info` and `POST /pair`. Anything else is answered with 401.
- Every request except `GET /info` carries `X-Mould3r-Protocol: 2`.
- Requests from web pages (with an `Origin` header) are refused.
- A message with a missing, unknown or out-of-range field is refused.

Errors come back as `{"error": "a sentence for the user"}` with a 4xx or 5xx status.

## Requests

| Request | What it does | Answer |
|---|---|---|
| `GET /info` | Who is this server? | 200, server info |
| `POST /pair` | Pair with a code | 200, the server's proof |
| `POST /jobs` | Announce a job | 201, job status |
| `PUT /jobs/{id}/input` | Send its input file | 200, job status |
| `GET /jobs/{id}` | How is it going? | 200, job status |
| `GET /jobs/{id}/result` | Fetch the output file | 200, the file |
| `DELETE /jobs/{id}` | Cancel it if it isn't over, and forget it | 204 |

A job can only be seen by the program that sent it. For any other, it isn't there (404).

A client asks for the status a few times a second while it waits.

### Server info

```json
{ "protocol": 2, "name": "Workshop PC", "version": "0.1.0", "jobs": ["mesh.tet", "flow.fill3d"], "paired": false }
```

`jobs` lists what this server runs. `mesh.tet` is absent when it was built without the mesher. `paired` is about whoever is asking. Until the app has checked the certificate's fingerprint, nothing here is more than a claim.

### Pairing

The server's owner asks for a code, and types it into the app. The code has 16 characters from `0123456789ABCDEFGHJKMNPQRSTVWXYZ`, which is 80 random bits, written `7K3M-Q9TD-X2VB-84HN`. It works once, for five minutes, and five wrong attempts end it.

The code is never sent. The app sends a proof that it knows it, and the server answers with its own, in the same form:

```json
{ "protocol": 2, "name": "Drawing PC", "proof": "64 hex digits" }
```

A proof is the HMAC-SHA-256, keyed with the code as written above, of these lines joined by line feeds:

1. `mould3r pairing 1`
2. `app` or `server`: who made this proof
3. The fingerprint of the server's certificate
4. The fingerprint of the app's certificate
5. The name in the message

Each side uses the certificates of the connection it is on. Someone in between would have to show certificates of their own, so the proofs they pass on would not match. Each side then keeps the other's fingerprint. A wrong or missing code is answered with 403.

### Announcing a job

```json
{ "protocol": 2, "type": "flow.fill3d", "inputBytes": 1437840, "inputSha256": "64 hex digits" }
```

| Type | Input file | Output file |
|---|---|---|
| `mesh.tet` | A surface and the mesher's settings (`TetMeshJob`) | The tetrahedral mesh |
| `flow.fill3d` | A marked mesh and the fill's settings (`Fill3DJob`) | The fill result |

These are the only types. Nothing in a request names a program, a command or a path.

### Job status

```json
{ "id": "32 hex digits", "type": "flow.fill3d", "stage": "running", "ahead": 0,
  "fraction": 0.42, "simTimeS": 0.31, "exitCode": 0, "detail": "",
  "resultBytes": 0, "resultSha256": "" }
```

`stage` is `awaiting-input`, `queued`, `running`, `finished`, `cancelled` or `failed`. `ahead` counts the jobs that run first. `fraction` is below 0 when the job can't tell how far it is (meshing). `detail` says why a job failed. The result's size and hash are filled in once it has finished.

`finished` means there is an output file. The file itself says whether the solve worked.

## Limits

| | Default |
|---|---|
| Input file | 2 GB |
| Jobs waiting | 16 |
| Jobs running | 1 |
| Time for one job | 24 hours |
| Memory for one job (Windows) | 90% of the PC's |
| Waiting for an input to start arriving | 2 minutes |
| Keeping a result nobody fetched | 1 hour |

Stopping the server cancels its jobs and deletes their files.

## Finding servers

An app sends a UDP packet to port 42710 of each network's broadcast address, and of `127.0.0.1`:

```json
{ "mould3r": "find", "id": "16 hex digits" }
```

It is padded with spaces to exactly 512 bytes. A server that allows other PCs answers the sender with one packet, never longer than the question:

```json
{ "mould3r": "server", "id": "the same", "name": "Workshop PC", "port": 42710, "fingerprint": "64 hex digits" }
```

An answer is only a hint, as anyone on the network can send one. Who the server is shows in the certificate it connects with. Networks don't pass broadcasts on to other networks or VPNs, so servers there are reached by typing their address.
