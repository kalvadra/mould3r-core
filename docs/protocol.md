# Server protocol, version 1

HTTP/1.1 with JSON messages. The code that builds and reads every message is `m3net/Protocol.cpp`.

## Rules for every request

- The server listens on `127.0.0.1` only, port 42710 unless changed. There is no encryption yet, so it must not be exposed beyond this PC.
- `Host` must be `127.0.0.1` or `localhost`, with the port.
- Every request except `GET /v1/info` carries `X-Mould3r-Protocol: 1`.
- Requests from web pages (with an `Origin` header) are refused.
- A message with a missing, unknown or out-of-range field is refused.

Errors come back as `{"error": "a sentence for the user"}` with a 4xx or 5xx status.

## Requests

| Request | What it does | Answer |
|---|---|---|
| `GET /v1/info` | Who is this server? | 200, server info |
| `POST /v1/jobs` | Announce a job | 201, job status |
| `PUT /v1/jobs/{id}/input` | Send its input file | 200, job status |
| `GET /v1/jobs/{id}` | How is it going? | 200, job status |
| `GET /v1/jobs/{id}/result` | Fetch the output file | 200, the file |
| `DELETE /v1/jobs/{id}` | Cancel it if it isn't over, and forget it | 204 |

A client asks for the status a few times a second while it waits.

### Server info

```json
{ "protocol": 1, "name": "Workshop PC", "version": "0.1.0", "jobs": ["mesh.tet", "flow.fill3d"] }
```

`jobs` lists what this server runs. `mesh.tet` is absent when it was built without the mesher.

### Announcing a job

```json
{ "protocol": 1, "type": "flow.fill3d", "inputBytes": 1437840, "inputSha256": "64 hex digits" }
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
