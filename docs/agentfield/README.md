# Check a Windows desktop with AgentField

An agent can see a ready desktop twice and still miss a reconnect between the two checks. This [AgentField](https://github.com/Agent-Field/agentfield) skill compares the disconnect counter and the identities of the daemon, Windows session and desktop host.

## Run on Windows

Use Python 3.13 from this directory. Set `$exe` to your installed copy of AstraDesk.

```powershell
py -3.13 -m venv .venv
$python = '.\.venv\Scripts\python.exe'
& $python -m pip install agentfield==0.1.147
$exe = Join-Path $env:LOCALAPPDATA 'Programs\AstraDesk\app\AstraDesk.exe'
& $python .\desktop_check.py $exe
```

For an existing isolated profile, pass both `--channel NAME` and `--state-dir PATH`. The script only runs `AstraDesk.exe --json status`. It never starts a desktop, takes control or sends input.

## Interpret the result

| Decision | Exit | Next step |
| --- | --- | --- |
| `wait` | 1 | Check the desktop again later. The daemon may be offline, the desktop unavailable or the response incomplete. |
| `inspect` | 1 | Discard old coordinates and window handles. Check which desktop and application are active before resuming. |
| `stable` | 0 | Both observations match. Recheck the target window and obtain any required lease before acting. |

The first unavailable sample ends the check immediately. Otherwise the skill waits one second and reads again. A locked parent alone does not tell you whether the child desktop is interactive. Two matching samples cannot guarantee a connection will stay up.

[The example](desktop_check.py) registers one `@app.skill` and calls it with `app.call_local`. It needs no model, control plane or listening server. The skill returns only a decision and a reason, for example `{"decision":"inspect","reason":"disconnect_count_changed"}`.

## Verify

Run `py -3.13 -B -m unittest discover` here for the decision tests. They use fixtures and require no SDK or desktop. The local SDK path was also checked on Windows against isolated AstraDesk 0.5.1 and 0.5.2 processes with the desktop stopped and the daemon offline. Reconnect and lock transitions were simulated.
